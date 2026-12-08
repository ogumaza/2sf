// SPDX-License-Identifier: MIT

#include "rip/sadl.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "ntdlib/wave/adpcm.h"
#include "xsflib/binary.h"
#include "xsflib/silence_level.h"

namespace twosf::rip
{

namespace
{

constexpr uint32_t kFrameBytes = 16;
constexpr uint32_t kFrameSamples = 30;
constexpr uint8_t kCodingFull = 0xB4;
constexpr uint8_t kCodingHalf = 0xB2;
constexpr uint8_t kCodingImaFull = 0x74;
constexpr uint8_t kCodingImaHalf = 0x72;
constexpr uint32_t kImaFrameSamples = 32;
constexpr uint32_t kImaStates = 0x80;
constexpr std::size_t kImaVariant = 0x65;
constexpr uint32_t kDefaultCutoff = 3000;

bool IsIma(const SadlHeader& header)
{
    return header.coding == kCodingImaFull || header.coding == kCodingImaHalf;
}

bool IsHalf(const SadlHeader& header)
{
    return header.coding == kCodingHalf || header.coding == kCodingImaHalf;
}

// The samples that a frame of `header`'s coding stores.
uint32_t FrameSamples(const SadlHeader& header)
{
    return IsIma(header) ? kImaFrameSamples : kFrameSamples;
}

// The filters' coefficients for the previous sample and the one before it, in 64ths.
constexpr std::array<std::array<int32_t, 2>, 5> kCoefficients = {{{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}}};

// `value` / 2^`bits`, rounded toward zero. The decoder divides this way: it adds the sign's bits, then shifts
// arithmetically.
int32_t DivideTowardZero(int32_t value, int bits)
{
    const int32_t adjust = value < 0 ? (1 << bits) - 1 : 0;

    return (value + adjust) >> bits;
}

// The decoder's state of one channel: the last two samples, with 6 bits more than it writes, and for a stream at half
// the rate the last sample that it wrote and the filter's last output.
struct ChannelState
{
    int32_t history1 = 0;
    int32_t history2 = 0;
    int32_t previous = 0;
    int32_t filtered = 0;
};

// The filter's coefficients at `cutoff` Hz, in 256ths: the input's and the last output's (0x020069A8). The player works
// them out in single precision and drops the fractions.
std::array<int32_t, 2> FilterCoefficients(uint32_t cutoff)
{
    const float share = static_cast<float>(2.0 * 3.141592653589793 * cutoff / 32728.0);

    return {static_cast<int32_t>(256.0f * share), static_cast<int32_t>(256.0f * (1.0f - share))};
}

int16_t Clamp16(int32_t value)
{
    return static_cast<int16_t>(std::clamp(value, -0x8000, 0x7FFF));
}

// The sample that the earlier build writes: clamped, with its low 6 bits clear.
int16_t ClearLowBits(int32_t value)
{
    return static_cast<int16_t>(DivideTowardZero(value, 6) * 64);
}

// Decodes the frame at `frame` into `out` as `build` does: 30 samples, or 60 at half the rate (`half`). `filter` gives
// the earlier build's filter at half the rate.
void DecodeFrame(std::span<const uint8_t> frame, ChannelState& state, SadlBuild build, bool half,
                 const std::array<int32_t, 2>& filter, std::vector<int16_t>& out)
{
    const bool earlier = build == SadlBuild::kEarlier;
    const int32_t rounding = earlier ? 32 : 0;
    const uint32_t control = frame[15] ^ 0x80u;
    const uint32_t index = (control >> 4) > 4 ? 0 : control >> 4;
    const int shift = 12 - static_cast<int>(control & 0xF);
    const int32_t c1 = kCoefficients[index][0];
    const int32_t c2 = kCoefficients[index][1];
    for (uint32_t i = 0; i < kFrameSamples; i++)
    {
        const uint32_t byte = frame[i / 2] ^ 0x80u;
        const uint32_t nibble = (i % 2 == 0 ? byte : byte >> 4) & 0xF;
        const auto scaled = static_cast<int32_t>(static_cast<int16_t>(nibble << 12)) >> shift;
        const int32_t sample = DivideTowardZero(state.history1 * c1 + state.history2 * c2 + rounding, 6) + scaled * 64;
        state.history2 = state.history1;
        state.history1 = sample;
        const int32_t value = DivideTowardZero(sample + rounding, 6);
        if (!half)
        {
            out.push_back(earlier ? ClearLowBits(Clamp16(value)) : Clamp16(value + 32));
            continue;
        }

        if (!earlier)
        {
            // The later build: the mean of the last sample and this one, then this one, from the samples before the
            // clamp.
            out.push_back(Clamp16(DivideTowardZero(state.previous + value, 1)));
            out.push_back(Clamp16(value));
            state.previous = value;
            continue;
        }

        // The earlier build: the sample between the last one and this one, then this one, each through the filter.
        const int16_t written = Clamp16(value);
        const auto middle = static_cast<int16_t>(DivideTowardZero(written + state.previous, 1));
        const auto first = static_cast<int16_t>(DivideTowardZero(filter[0] * middle + filter[1] * state.filtered, 8));
        const auto second = static_cast<int16_t>(DivideTowardZero(filter[0] * written + filter[1] * first, 8));
        out.push_back(ClearLowBits(first));
        out.push_back(ClearLowBits(second));
        state.previous = written;
        state.filtered = second;
    }
}

// Decodes the IMA-ADPCM frame at `frame` into `out`: 32 samples, or 64 at half the rate (`half`). `filter` gives the
// filter's coefficients, or nothing for a stream at the full rate without the filter. The decoder's state of one
// channel is `ima`, and the filter's last output `filtered`.
void DecodeImaFrame(std::span<const uint8_t> frame, ntdlib::wave::ImaAdpcmState& ima, int32_t& filtered, bool half,
                    const std::optional<std::array<int32_t, 2>>& filter, std::vector<int16_t>& out)
{
    for (uint32_t i = 0; i < kImaFrameSamples; i++)
    {
        const auto nibble = static_cast<uint8_t>((i % 2 == 0 ? frame[i / 2] : frame[i / 2] >> 4) & 0xF);
        const int32_t previous = ima.sample;
        ima = ntdlib::wave::ImaAdpcmNext(ima, nibble);
        const int32_t sample = ima.sample;
        if (!filter)
        {
            out.push_back(ClearLowBits(sample));
            continue;
        }

        const int32_t c0 = (*filter)[0];
        const int32_t c1 = (*filter)[1];
        if (!half)
        {
            filtered = static_cast<int16_t>(DivideTowardZero(c0 * sample + c1 * filtered, 8));
            out.push_back(ClearLowBits(filtered));
            continue;
        }

        // The earlier build's samples of 0xB2: the sample between the last one and this one, then this one.
        const auto middle = static_cast<int16_t>(DivideTowardZero(sample + previous, 1));
        const auto first = static_cast<int16_t>(DivideTowardZero(c0 * middle + c1 * filtered, 8));
        const auto second = static_cast<int16_t>(DivideTowardZero(c0 * sample + c1 * first, 8));
        out.push_back(ClearLowBits(first));
        out.push_back(ClearLowBits(second));
        filtered = second;
    }
}

} // namespace

std::optional<SadlHeader> ReadSadlHeader(std::span<const uint8_t> file)
{
    constexpr std::size_t kHeaderBytes = 0x6C;
    if (file.size() < kHeaderBytes || file[0] != 's' || file[1] != 'a' || file[2] != 'd' || file[3] != 'l')
    {
        return std::nullopt;
    }

    SadlHeader header;
    header.loop = file[0x31] != 0;
    header.channels = file[0x32];
    header.coding = file[0x33];
    header.data_end = xsflib::LoadLe32(&file[0x40]);
    header.data_start = xsflib::LoadLe32(&file[0x48]);
    header.loop_start = xsflib::LoadLe32(&file[0x54]);
    header.loop_end = xsflib::LoadLe32(&file[0x58]);
    header.cutoff = xsflib::LoadLe32(&file[0x68]);
    const uint32_t frame_bytes = xsflib::LoadLe16(&file[0x3A]);
    const bool ima = IsIma(header);
    const bool coding = header.coding == kCodingFull || header.coding == kCodingHalf ||
                        (ima && file[kImaVariant] == 0 && kImaStates + 8 * std::size_t{file[0x32]} <= file.size());
    const bool channels = header.channels == 1 || header.channels == 2;
    const bool data = header.data_start < header.data_end && header.data_end <= file.size();
    const bool loop = !header.loop || (header.data_start <= header.loop_start && header.loop_start < header.loop_end &&
                                       header.loop_end <= header.data_end);
    if (!coding || !channels || frame_bytes != kFrameBytes || !data || !loop)
    {
        return std::nullopt;
    }

    return header;
}

uint32_t SadlUpsampling(const SadlHeader& header)
{
    return IsHalf(header) ? 2 : 1;
}

uint32_t SadlSamples(const SadlHeader& header)
{
    const uint32_t end = header.loop ? header.loop_end : header.data_end;
    const uint32_t frames = (end - header.data_start) / (kFrameBytes * header.channels);

    return frames * FrameSamples(header) * SadlUpsampling(header);
}

uint32_t SadlLoopStart(const SadlHeader& header)
{
    const uint32_t frames = (header.loop_start - header.data_start) / (kFrameBytes * header.channels);

    return frames * FrameSamples(header) * SadlUpsampling(header);
}

std::vector<std::vector<int16_t>> DecodeSadl(std::span<const uint8_t> file, const SadlHeader& header, uint32_t frames,
                                             SadlBuild build)
{
    const std::array<int32_t, 2> filter = FilterCoefficients(header.cutoff == 0 ? kDefaultCutoff : header.cutoff);
    const bool half = IsHalf(header);
    const bool ima = IsIma(header);
    const uint32_t available = (header.data_end - header.data_start) / (kFrameBytes * header.channels);
    std::vector<std::vector<int16_t>> channels(header.channels);
    std::vector<ChannelState> states(header.channels);
    std::vector<ntdlib::wave::ImaAdpcmState> ima_states(header.channels);
    for (uint32_t channel = 0; ima && channel < header.channels; channel++)
    {
        const std::size_t at = kImaStates + 4 * std::size_t{channel};
        ima_states[channel] = {.sample = static_cast<int16_t>(xsflib::LoadLe16(&file[at])), .index = file[at + 2]};
    }

    // 0x74 filters where the header gives a cutoff, and 0x72 at 3,000 Hz where it doesn't.
    std::optional<std::array<int32_t, 2>> ima_filter;
    if (half || header.cutoff != 0)
    {
        ima_filter = filter;
    }
    for (uint32_t frame = 0; frame < std::min(frames, available); frame++)
    {
        for (uint32_t channel = 0; channel < header.channels; channel++)
        {
            const std::size_t offset =
                header.data_start + (std::size_t{frame} * header.channels + channel) * kFrameBytes;
            if (ima)
            {
                DecodeImaFrame(file.subspan(offset, kFrameBytes), ima_states[channel], states[channel].filtered, half,
                               ima_filter, channels[channel]);
                continue;
            }

            DecodeFrame(file.subspan(offset, kFrameBytes), states[channel], build, half, filter, channels[channel]);
        }
    }

    return channels;
}

int16_t SadlSilence(const SadlHeader& header, SadlBuild build)
{
    constexpr int16_t kLaterSilence = 32;

    return build == SadlBuild::kLater && header.coding == kCodingFull ? kLaterSilence : 0;
}

bool SadlAudible(std::span<const uint8_t> file, const SadlHeader& header, SadlBuild build)
{
    const uint32_t frames = SadlSamples(header) / (FrameSamples(header) * SadlUpsampling(header));
    const std::vector<std::vector<int16_t>> channels = DecodeSadl(file, header, frames, build);

    const int32_t rest = SadlSilence(header, build);
    const auto sounds = [rest](int16_t sample)
    {
        return std::abs(sample - rest) > xsflib::kSilenceLevel;
    };

    return std::ranges::any_of(
        channels, [&](const std::vector<int16_t>& samples) { return std::ranges::any_of(samples, sounds); });
}

} // namespace twosf::rip
