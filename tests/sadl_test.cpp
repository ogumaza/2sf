// SPDX-License-Identifier: MIT

// Tests the streams of Procyon Studio's stream player (rip/sadl.h): the header and the files that it refuses, the
// samples and the loop, the samples that each build of the decoder writes at both rates, the IMA-ADPCM codings, and
// whether a stream has sound.

#include "rip/sadl.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "sadl_file.h"

namespace
{

using twosf::rip::SadlBuild;
using twosf::rip::SadlHeader;
using twosf::testing::kSadlDataStart;
using twosf::testing::SadlFile;
using twosf::testing::SadlImaFile;
using xsflib::testing::Check;

// A frame with the filter 1 (60/64 of the previous sample) and a shift of 0: the values 1, 0, -1, then zeros. Each
// byte is stored XOR 0x80: byte 0 contains 1 and 0, byte 1 contains -1 and 0, and byte 15 contains the filter and 12.
std::vector<uint8_t> TestFrame()
{
    std::vector<uint8_t> frame(16, 0x80);
    frame[0] = 0x80 ^ 0x01;
    frame[1] = 0x80 ^ 0x0F;
    frame[15] = 0x80 ^ 0x1C;

    return frame;
}

// The header and the files that the player can't play.
void TestHeader()
{
    const std::vector<uint8_t> stream = SadlFile(0xB4, 2, 4, TestFrame(), true);
    const std::optional<SadlHeader> header = twosf::rip::ReadSadlHeader(stream);
    Check(header && header->channels == 2 && header->coding == 0xB4 && header->loop &&
              header->data_start == kSadlDataStart && header->data_end == kSadlDataStart + 128 &&
              header->loop_start == kSadlDataStart + 32 && header->loop_end == kSadlDataStart + 128 &&
              header->cutoff == 0,
          "the header's fields");

    const auto refused = [&stream](std::size_t offset, uint8_t value)
    {
        std::vector<uint8_t> file = stream;
        file[offset] = value;
        return !twosf::rip::ReadSadlHeader(file);
    };
    Check(refused(0, 'S'), "another magic word");
    Check(refused(0x33, 0xE4), "a coding that 2sf doesn't read");
    Check(refused(0x32, 3), "three channels");
    Check(refused(0x3A, 32), "frames of 32 bytes");
    Check(refused(0x41, 0x10), "data past the file's end");
    Check(refused(0x55, 0x10), "a loop that starts past its end");
    std::vector<uint8_t> no_loop = stream;
    no_loop[0x31] = 0;
    xsflib::StoreLe32(&no_loop[0x58], 0);
    Check(twosf::rip::ReadSadlHeader(no_loop).has_value(), "a stream without a loop ignores the loop's range");
    Check(!twosf::rip::ReadSadlHeader(std::vector<uint8_t>(stream.begin(), stream.begin() + 0x60)),
          "a file shorter than the header");
}

// IMA-ADPCM: 0x74 and 0x72 with byte 0x65 at 0. Another value of that byte picks other decoders.
void TestImaHeader()
{
    for (const uint8_t coding : {uint8_t{0x74}, uint8_t{0x72}})
    {
        std::vector<uint8_t> stream = SadlImaFile(coding, 4, std::vector<uint8_t>(16, 0x80), true, 3000, {{0, 0}});
        const std::optional<SadlHeader> header = twosf::rip::ReadSadlHeader(stream);
        Check(header && header->coding == coding && header->channels == 1 && header->cutoff == 3000,
              "the header of coding " + std::to_string(coding));
        stream[0x65] = 1;
        Check(!twosf::rip::ReadSadlHeader(stream), "byte 0x65 at 1 in coding " + std::to_string(coding));
    }
}

// The samples and the loop's start at the rate that the player plays: 30 samples a frame, twice as many for 0xB2. A
// stream with a loop plays to the loop's end.
void TestSamples()
{
    const SadlHeader full = twosf::rip::ReadSadlHeader(SadlFile(0xB4, 2, 4, TestFrame(), true)).value();
    const SadlHeader half = twosf::rip::ReadSadlHeader(SadlFile(0xB2, 1, 5, TestFrame(), false)).value();
    Check(twosf::rip::SadlUpsampling(full) == 1 && twosf::rip::SadlUpsampling(half) == 2, "the upsampling");
    Check(twosf::rip::SadlSamples(full) == 120 && twosf::rip::SadlLoopStart(full) == 30,
          "a loop from the second of four frames");
    Check(twosf::rip::SadlSamples(half) == 300, "five frames at half the rate, to the end");

    // IMA-ADPCM: 32 samples a frame, twice as many for 0x72.
    const std::vector<uint8_t> silent(16, 0x80);
    const SadlHeader ima = twosf::rip::ReadSadlHeader(SadlImaFile(0x74, 4, silent, true, 0, {{0, 0}, {0, 0}})).value();
    const SadlHeader ima_half = twosf::rip::ReadSadlHeader(SadlImaFile(0x72, 5, silent, false, 0, {{0, 0}})).value();
    Check(twosf::rip::SadlUpsampling(ima) == 1 && twosf::rip::SadlUpsampling(ima_half) == 2, "IMA-ADPCM's upsampling");
    Check(twosf::rip::SadlSamples(ima) == 128 && twosf::rip::SadlLoopStart(ima) == 32, "IMA-ADPCM's loop");
    Check(twosf::rip::SadlSamples(ima_half) == 320, "five frames of 0x72");
}

// The samples that each build writes for TestFrame at the full rate. The earlier build rounds the prediction and the
// sample to the nearest and clears the low 6 bits; the later truncates and adds 32. With the history h1 and h2, in
// 64ths of a sample:
// 1. 1 << 12 << 6 = 262144: 4096 in both, and 4096 + 32 in the later build.
// 2. 60 * 262144 / 64 = 245760: 3840, and 3872 in the later build.
// 3. 60 * 245760 / 64 = 230400, less 262144: -31744. The earlier build: (-31744 + 32) / 64 = -495, cleared to -448.
//    The later build: -31744 / 64 = -496, and 32 more: -464.
// 4. The earlier build: (60 * -31744 + 32) / 64 = -29759, (-29759 + 32) / 64 = -464, cleared to -448. The later build:
//    60 * -31744 / 64 = -29760, -29760 / 64 = -465, and 32 more: -433.
void TestFullRate()
{
    const std::vector<uint8_t> stream = SadlFile(0xB4, 1, 2, TestFrame(), false);
    const SadlHeader header = twosf::rip::ReadSadlHeader(stream).value();
    const std::vector<std::vector<int16_t>> earlier = twosf::rip::DecodeSadl(stream, header, 1, SadlBuild::kEarlier);
    const std::vector<std::vector<int16_t>> later = twosf::rip::DecodeSadl(stream, header, 1, SadlBuild::kLater);
    Check(earlier.size() == 1 && earlier[0].size() == 30, "one frame of one channel gives 30 samples");
    Check(earlier[0][0] == 4096 && earlier[0][1] == 3840 && earlier[0][2] == -448 && earlier[0][3] == -448,
          "the earlier build's samples");
    Check(later[0][0] == 4128 && later[0][1] == 3872 && later[0][2] == -464 && later[0][3] == -433,
          "the later build's samples");
    Check(twosf::rip::DecodeSadl(stream, header, 10, SadlBuild::kEarlier)[0].size() == 60,
          "the decoder stops at the data's end");
}

// The samples at half the rate for TestFrame's first sample, 4096. The earlier build's filter at 3,000 Hz takes 147/256
// of the input and 108/256 of its last output: the sample between, 2048, gives 147 * 2048 / 256 = 1176, cleared to
// 1152, and 4096 then gives (147 * 4096 + 108 * 1176) / 256 = 2848, cleared to 2816. The later build writes the mean,
// 2048, then 4096 with no 32 added, then the mean of 4096 and 3840 and 3840.
void TestHalfRate()
{
    const std::vector<uint8_t> stream = SadlFile(0xB2, 1, 1, TestFrame(), false);
    const SadlHeader header = twosf::rip::ReadSadlHeader(stream).value();
    const std::vector<int16_t> earlier = twosf::rip::DecodeSadl(stream, header, 1, SadlBuild::kEarlier)[0];
    const std::vector<int16_t> later = twosf::rip::DecodeSadl(stream, header, 1, SadlBuild::kLater)[0];
    Check(earlier.size() == 60 && earlier[0] == 1152 && earlier[1] == 2816, "the earlier build's filter at 3,000 Hz");
    Check(later.size() == 60 && later[0] == 2048 && later[1] == 4096 && later[2] == 3968 && later[3] == 3840,
          "the later build's means");

    std::vector<uint8_t> cutoff = stream;
    xsflib::StoreLe32(&cutoff[0x68], 6000);
    const SadlHeader at_6000 = twosf::rip::ReadSadlHeader(cutoff).value();
    Check(twosf::rip::DecodeSadl(cutoff, at_6000, 1, SadlBuild::kEarlier)[0][0] != earlier[0],
          "the header's cutoff changes the earlier build's filter");
}

// A frame of IMA-ADPCM whose first two samples are 7 and 0xB, then zeros: from the sample 1000 at the step index 40
// (the step 337), 7 adds 42 + 337 + 168 + 84 = 631 for 1631 and moves the index to 48 (the step 724), and 0xB takes
// 90 + 362 + 181 = 633 away for 998. The decoders write the samples with the low 6 bits clear.
std::vector<uint8_t> ImaFrame()
{
    std::vector<uint8_t> frame(16, 0x80);
    frame[0] = 0xB7;

    return frame;
}

// 0x74 without a cutoff writes 1631 and 998 cleared: 1600 and 960. The second channel starts from the second channel's
// sample and step index in the header: -1000 gives -369, cleared toward zero to -320. With the cutoff 3,000 Hz (147/256
// of the input and 108/256 of the last output), 1631 gives 239757 / 256 = 936, cleared to 896, and 998 then (146706 +
// 101088) / 256 = 967, cleared to 960.
void TestImaFullRate()
{
    const std::vector<uint8_t> plain = SadlImaFile(0x74, 2, ImaFrame(), false, 0, {{1000, 40}, {-1000, 40}});
    const std::vector<std::vector<int16_t>> samples =
        twosf::rip::DecodeSadl(plain, twosf::rip::ReadSadlHeader(plain).value(), 1, SadlBuild::kEarlier);
    Check(samples.size() == 2 && samples[0].size() == 32 && samples[0][0] == 1600 && samples[0][1] == 960 &&
              samples[1][0] == -320,
          "0x74 without the filter");

    const std::vector<uint8_t> filtered = SadlImaFile(0x74, 2, ImaFrame(), false, 3000, {{1000, 40}});
    const std::vector<int16_t> output =
        twosf::rip::DecodeSadl(filtered, twosf::rip::ReadSadlHeader(filtered).value(), 1, SadlBuild::kLater)[0];
    Check(output.size() == 32 && output[0] == 896 && output[1] == 960, "0x74 through the filter at 3,000 Hz");
}

// 0x72 writes the earlier build's two samples of 0xB2 for each sample, with the cutoff of 0 at 3,000 Hz. 1631 after
// 1000: the mean 1315 gives 147 * 1315 / 256 = 755, cleared to 704, then (147 * 1631 + 108 * 755) / 256 = 1255,
// cleared to 1216. 998 after 1631: the mean 1314 gives (147 * 1314 + 108 * 1255) / 256 = 1283, cleared to 1280, then
// (147 * 998 + 108 * 1283) / 256 = 1114, cleared to 1088.
void TestImaHalfRate()
{
    const std::vector<uint8_t> stream = SadlImaFile(0x72, 1, ImaFrame(), false, 0, {{1000, 40}});
    const std::vector<int16_t> samples =
        twosf::rip::DecodeSadl(stream, twosf::rip::ReadSadlHeader(stream).value(), 1, SadlBuild::kEarlier)[0];
    Check(samples.size() == 64 && samples[0] == 704 && samples[1] == 1216 && samples[2] == 1280 && samples[3] == 1088,
          "0x72's samples through the filter");
}

// A stream has sound where a sample up to its end has. A silent frame decodes to silence in the earlier build and to
// 32 in the later. Neither is sound.
void TestAudible()
{
    const std::vector<uint8_t> loud = SadlFile(0xB4, 2, 3, TestFrame(), false);
    const std::vector<uint8_t> silent = SadlFile(0xB4, 2, 3, std::vector<uint8_t>(16, 0x80), false);
    for (const SadlBuild build : {SadlBuild::kEarlier, SadlBuild::kLater})
    {
        Check(twosf::rip::SadlAudible(loud, twosf::rip::ReadSadlHeader(loud).value(), build), "a stream with sound");
        Check(!twosf::rip::SadlAudible(silent, twosf::rip::ReadSadlHeader(silent).value(), build), "a silent stream");
    }

    // IMA-ADPCM's silence decodes to 0.
    const std::vector<uint8_t> ima_silent = SadlImaFile(0x72, 3, std::vector<uint8_t>(16, 0x80), false, 0, {{0, 0}});
    const std::vector<uint8_t> ima_loud = SadlImaFile(0x74, 3, ImaFrame(), false, 3000, {{1000, 40}});
    const SadlHeader silent_header = twosf::rip::ReadSadlHeader(ima_silent).value();
    Check(!twosf::rip::SadlAudible(ima_silent, silent_header, SadlBuild::kEarlier) &&
              twosf::rip::SadlSilence(silent_header, SadlBuild::kLater) == 0,
          "a silent stream of IMA-ADPCM");
    Check(twosf::rip::SadlAudible(ima_loud, twosf::rip::ReadSadlHeader(ima_loud).value(), SadlBuild::kEarlier),
          "a stream of IMA-ADPCM with sound");
}

// SadlSilence gives the sample that each build of the decoder writes for a silent stream, at both rates: 0 for the
// earlier build, and for the later build 32 at the full rate and 0 at half the rate.
void TestSilence()
{
    for (const uint8_t coding : {uint8_t{0xB4}, uint8_t{0xB2}})
    {
        const std::vector<uint8_t> silent = SadlFile(coding, 2, 3, std::vector<uint8_t>(16, 0x80), false);
        const SadlHeader header = twosf::rip::ReadSadlHeader(silent).value();
        for (const SadlBuild build : {SadlBuild::kEarlier, SadlBuild::kLater})
        {
            const int16_t silence = twosf::rip::SadlSilence(header, build);
            const std::vector<std::vector<int16_t>> channels = twosf::rip::DecodeSadl(silent, header, 3, build);
            const auto is_silence = [silence](int16_t sample)
            {
                return sample == silence;
            };
            const bool full_later = coding == 0xB4 && build == SadlBuild::kLater;
            Check(channels.size() == 2 && !channels[0].empty() && std::ranges::all_of(channels[0], is_silence) &&
                      std::ranges::all_of(channels[1], is_silence) && silence == (full_later ? 32 : 0),
                  "the decoder writes the silence of coding " + std::to_string(coding) + ", build " +
                      std::to_string(static_cast<int>(build)) + ": " + std::to_string(silence));
        }
    }
}

} // namespace

int main()
{
    TestHeader();
    TestImaHeader();
    TestSamples();
    TestFullRate();
    TestHalfRate();
    TestImaFullRate();
    TestImaHalfRate();
    TestAudible();
    TestSilence();

    return xsflib::testing::Summary("sadl");
}
