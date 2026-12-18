// SPDX-License-Identifier: MIT

#include "rip/stream_set.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ntdlib/arm/routine.h"
#include "ntdlib/inis/game.h"
#include "ntdlib/ntr/arm7.h"
#include "ntdlib/ntr/length_model.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/main_memory.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/snd/driver.h"
#include "ntdlib/ntr/sound.h"
#include "ntdlib/sdat/decode.h"
#include "ntdlib/sdat/files.h"
#include "ntdlib/wave/adpcm.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/bytes.h"
#include "xsflib/rip/length.h"
#include "xsflib/text.h"

#include "rip/boots.h"
#include "rip/mini_render.h"
#include "rip/sdat_set.h"

namespace twosf::rip
{

namespace
{

namespace arm = ntdlib::arm;
namespace inis = ntdlib::inis;
namespace ntr = ntdlib::ntr;
namespace sdat = ntdlib::sdat;
using arm::IsDirectCall;
using arm::Value;
using ntr::snd::CommandId;

// The instructions that the search reads of each routine.
constexpr std::size_t kReadLimit = 64;

// A stream's record: the player's priority (a byte at 5) and the stream player (a byte at 6).
constexpr int32_t kPriorityField = 5;
constexpr int32_t kPlayerField = 6;

// The samples in a word of the format of `setup`: PCM8, PCM16 or IMA-ADPCM (sdat::SamplesPerWord). Nothing for the
// format of a PSG channel.
std::optional<uint64_t> SamplesPerWord(const ChannelSetup& setup)
{
    if (setup.format > static_cast<uint32_t>(sdat::WaveEncoding::kImaAdpcm))
    {
        return std::nullopt;
    }

    return sdat::SamplesPerWord(static_cast<sdat::WaveEncoding>(setup.format));
}

// Whether a channel's timer of `timer` ticks a sample plays at `rate` Hz, within 1 %.
bool AtRate(uint32_t timer, double rate)
{
    return timer > 0 && std::abs(static_cast<double>(sdat::kTimerClockHz) / timer - rate) <= rate / 100.0;
}

// The stream's prepare: two calls, the first with the routine's second argument and the second with its first, and
// between them the loads of the priority and the player from the record that the first returns. No other load.
bool MatchStreamPrepare(const arm::Routine& routine)
{
    const std::vector<const arm::Step*> calls = routine.Calls();
    if (!routine.returns || calls.size() != 2 || !IsDirectCall(*calls[0]) || !IsDirectCall(*calls[1]) ||
        calls[0]->arguments[0] != Value::Argument(1) || calls[1]->arguments[0] != Value::Argument(0))
    {
        return false;
    }

    std::set<std::pair<int32_t, uint32_t>> fields;
    for (const arm::Step& step : routine.steps)
    {
        if (step.kind != arm::StepKind::kLoad)
        {
            continue;
        }

        if (step.address < calls[0]->address || step.address > calls[1]->address || step.base != Value::Result(0) ||
            !step.offset)
        {
            return false;
        }
        fields.insert({*step.offset, step.size});
    }

    return fields == std::set<std::pair<int32_t, uint32_t>>{{kPriorityField, 1}, {kPlayerField, 1}};
}

// The start: two calls, the first of a prepare with the routine's three arguments and the second with its first.
bool MatchStreamStart(const arm::Routine& routine, const std::set<uint32_t>& prepares)
{
    const std::vector<const arm::Step*> calls = routine.Calls();

    return routine.returns && calls.size() == 2 && IsDirectCall(*calls[0]) && IsDirectCall(*calls[1]) &&
           prepares.contains(*calls[0]->target) && calls[0]->arguments[0] == Value::Argument(0) &&
           calls[0]->arguments[1] == Value::Argument(1) && calls[0]->arguments[2] == Value::Argument(2) &&
           calls[1]->arguments[0] == Value::Argument(0);
}

// Channel `channel` of `stream` as the SDK's stream player writes it to its buffer, in 16-bit PCM. The player decodes
// IMA-ADPCM on the ARM9 in software, with IMA's step: it clamps at -32768, where the DS's hardware clamps at -32767.
std::vector<int16_t> StreamPlayerSamples(const sdat::Stream& stream, uint32_t channel)
{
    return sdat::DecodeStream(stream, channel, ntdlib::wave::ImaAdpcmNext);
}

// Each channel's first block of `stream`, as the file stores it and as the SDK's stream player decodes it
// (StreamPlayerSamples): two for each channel, in the channels' order.
std::vector<std::vector<uint8_t>> StreamHeads(const sdat::Stream& stream)
{
    std::vector<std::vector<uint8_t>> heads;
    for (uint32_t channel = 0; channel < stream.channels; channel++)
    {
        const std::span<const uint8_t> block = stream.Block(channel, 0);
        heads.emplace_back(block.begin(), block.end());

        const std::vector<int16_t> samples = StreamPlayerSamples(stream, channel);
        std::vector<uint8_t> decoded;
        for (std::size_t i = 0; i < samples.size() && i < stream.block_samples; i++)
        {
            xsflib::AppendLe16(decoded, static_cast<uint16_t>(samples[i]));
        }
        heads.push_back(std::move(decoded));
    }

    return heads;
}

// The bytes of a 16-bit sample.
constexpr uint32_t kPcm16Bytes = 2;

// Whether the data of `setup` in `memory`, the DS's main memory, contains `head` from its byte `place`, wrapping around
// to the data's start at the end of its bytes. Where the head is longer than the data, the data must equal the head's
// start. With a `step` above 1, the head's 16-bit samples are every `step`-th sample of the data from `place`, as far
// as the data reaches.
bool RingContains(std::span<const uint8_t> memory, const ChannelSetup& setup, uint32_t place,
                  std::span<const uint8_t> head, uint32_t step = 1)
{
    if (step > 1)
    {
        const uint32_t data_samples = setup.bytes / kPcm16Bytes;
        if (data_samples == 0 || place >= setup.bytes)
        {
            return false;
        }

        const std::size_t samples = std::min<std::size_t>(head.size() / kPcm16Bytes, data_samples / step);
        for (std::size_t i = 0; i < samples; i++)
        {
            const uint32_t at = (place / kPcm16Bytes + static_cast<uint32_t>(i) * step) % data_samples;
            if (!ntr::MainMemoryContains(memory, setup.data + at * kPcm16Bytes, head.subspan(i * kPcm16Bytes, 2)))
            {
                return false;
            }
        }

        return samples != 0;
    }

    const std::size_t bytes = std::min<std::size_t>(head.size(), setup.bytes);
    if (bytes == 0 || place >= setup.bytes)
    {
        return false;
    }

    const std::size_t first = std::min<std::size_t>(bytes, setup.bytes - place);

    return ntr::MainMemoryContains(memory, setup.data + place, head.first(first)) &&
           ntr::MainMemoryContains(memory, setup.data, head.subspan(first, bytes - first));
}

// Records the setup of a PCM channel by `command`, a command of kSetUpPcmChannel. Where `rate` is given, a setup at
// another rate plays something else, and the channel has no setup.
void RecordSetup(const ntr::snd::Command& command, std::map<uint32_t, ChannelSetup>& setups, std::optional<double> rate)
{
    // The loop's start and its length count words of 4 bytes.
    const ntr::snd::PcmChannelSetup setup = ntr::snd::ReadPcmChannelSetup(command);
    const auto channel = static_cast<uint32_t>(setup.channel);
    if (rate && !AtRate(static_cast<uint32_t>(setup.timer), *rate))
    {
        setups.erase(channel);
        return;
    }

    setups[channel] = {
        .data = setup.data,
        .bytes = 4 * (static_cast<uint32_t>(setup.loop_start) + static_cast<uint32_t>(setup.loop_length)),
        .timer = static_cast<uint32_t>(setup.timer),
        .format = static_cast<uint32_t>(setup.format),
        .loops = setup.loop == 1,
        .loop_start = static_cast<uint32_t>(setup.loop_start)};
}

// How `command`, after the command that starts the stream's channels of `start`, changes what the stream plays, by the
// rule of ReadCommandsAfterStart. Records the first level after the start command in `start`.
std::optional<std::string> ChangeAfterStart(const ntr::snd::Command& command, ChannelStart& start, bool ends_in_run,
                                            std::span<const EntryLevel> levels)
{
    // The setups name one channel (ntr::snd::SetUpChannel). The other channel commands name a mask of them. The
    // hardware reads 7 bits of a volume (ChannelLevel::kVolumeBits).
    uint32_t stream_mask = 0;
    for (const uint32_t channel : start.hardware)
    {
        stream_mask |= 1u << channel;
    }
    uint32_t others_mask = 0;
    for (const uint32_t channel : start.others)
    {
        others_mask |= 1u << channel;
    }
    const bool masked = (command.args[0] & stream_mask) != 0;

    switch (command.id)
    {
    case CommandId::kSetUpPcmChannel:
    case CommandId::kSetUpPsgChannel:
    case CommandId::kSetUpNoiseChannel:
        if (start.hardware.contains(static_cast<uint32_t>(ntr::snd::SetUpChannel(command))))
        {
            return "sets up one of the stream's channels";
        }
        return std::nullopt;

    case CommandId::kStartTimer:
        if (masked)
        {
            return "starts one of the stream's channels";
        }
        return std::nullopt;

    case CommandId::kStopTimer:
        if (masked && !ends_in_run)
        {
            return "stops one of the stream's channels";
        }
        start.ended = start.ended || (masked && start.silence_ends);
        return std::nullopt;

    case CommandId::kChannelTimer:
        if (masked && command.args[1] != start.timer)
        {
            return "sets another timer for one of the stream's channels";
        }
        return std::nullopt;

    case CommandId::kChannelVolume:
        {
            const ChannelLevel level = {.volume = command.args[1], .divider = command.args[2]};
            const bool silent = (level.volume & ChannelLevel::kVolumeBits) == 0;
            if ((command.args[0] & others_mask) != 0 && !silent)
            {
                return "sounds another channel of the stream player";
            }
            if (!masked)
            {
                return std::nullopt;
            }

            if (silent && start.silence_ends && ends_in_run)
            {
                start.ended = true;
                return std::nullopt;
            }
            if (!levels.empty())
            {
                if (start.ended && !silent)
                {
                    return "sounds one of the stream's channels after the stream's end";
                }
                if (std::optional<std::string> error = LevelError(levels, level))
                {
                    return "sets the stream's channels to the level " + *error;
                }

                start.level = start.level.value_or(level);
                return std::nullopt;
            }
            if (silent && start.rising && !start.level)
            {
                return std::nullopt;
            }
            if (silent)
            {
                return "silences one of the stream's channels";
            }
            if (start.ended)
            {
                return "sounds one of the stream's channels after the stream's end";
            }
            if (start.level && start.rising && level.divider == start.level->divider &&
                (level.volume & ChannelLevel::kVolumeBits) > (start.level->volume & ChannelLevel::kVolumeBits))
            {
                start.level = level;
                return std::nullopt;
            }
            if (start.level && *start.level != level)
            {
                return "sets a second level for the stream's channels";
            }

            start.rising = start.rising && !start.level;
            start.level = level;
            return std::nullopt;
        }

    case CommandId::kPlayerParameter:
        if (!start.sequence_players.contains(ntr::snd::PlayerOf(command)))
        {
            return std::nullopt;
        }
        return Interference(command.id);

    default:
        return Interference(command.id);
    }
}

// Calls `fail` for each channel of `start` whose setup gives other samples or another loop than `target`
// (SetupLoopError).
void CheckSetupLoops(const ChannelStart& start, const StreamTarget& target,
                     const std::function<void(std::string)>& fail)
{
    for (const uint32_t channel : start.hardware)
    {
        if (const std::optional<std::string> error =
                SetupLoopError(start.setups.at(channel), target.samples, target.loop_start, target.loop))
        {
            fail(*error);
        }
    }
}

// The open channels of `setups` in `machine`'s sound unit, as candidates of PlayedHeads: the channels that a stream
// player keeps open, and the channels that a start command has opened. Each loops PCM16 from the data's start, with its
// timer running, by its SOUNDxCNT (ntdlib::ntr::SoundUnit::ControlOf) and its setup's loop. RecordSetup has already
// dropped the setups at another rate than the target's.
std::vector<PlayedHeads::Open> OpenChannels(ntr::Machine& machine, const std::map<uint32_t, ChannelSetup>& setups)
{
    const ntr::SoundUnit& sound = machine.Arm7().Sound();
    std::vector<PlayedHeads::Open> open;
    for (const auto& [channel, setup] : setups)
    {
        const auto index = static_cast<int>(channel);
        const ntr::ChannelControl control = sound.ControlOf(index);
        const ntr::SoundUnit::ChannelPlace place = sound.PlaceOf(index);
        if (control.format != ntr::ChannelFormat::kPcm16 || control.repeat != ntr::ChannelRepeat::kLoop ||
            setup.loop_start != 0 || !sound.Busy(index))
        {
            continue;
        }

        open.push_back({.channel = channel,
                        .setup = setup,
                        .position = place.position,
                        .started = place.started,
                        .level = {.volume = control.volume, .divider = control.divider}});
    }

    return open;
}

// A step of a stream mini's run on `machine` from the hook on, where the run finds the start by the heads that the
// channels play (StreamTarget::played_head): for a stream player that keeps its channels open, at the first step, the
// check that the player keeps at least as many channels open as the stream has (`hook_passed` records it), then the
// heads that the open channels play (`played`). Once every head is played, fills `start` and `start_clock`
// (PlayedHeads::Start) and returns true. Calls `fail` when a check fails.
bool StepPlayedHeads(ntr::Machine& machine, const StreamTarget& target, PlayedHeads& played, ChannelStart& start,
                     bool& hook_passed, uint64_t& start_clock, const std::function<void(std::string)>& fail)
{
    const std::vector<PlayedHeads::Open> open = OpenChannels(machine, start.setups);
    if (target.channels_open && !hook_passed)
    {
        hook_passed = true;
        if (open.size() < target.channels)
        {
            fail("the stream player keeps " + std::to_string(open.size()) + " of the stream's " +
                 std::to_string(target.channels) + " channels open at the hook");
            return false;
        }
    }
    if (!played.Add(machine.MainMemory(), open, machine.Clock()))
    {
        return false;
    }

    std::variant<uint64_t, std::string> result = played.Start(open, start);
    if (const std::string* error = std::get_if<std::string>(&result))
    {
        fail(*error);
        return false;
    }
    start_clock = std::get<uint64_t>(result);
    start.silence_ends = target.channels_open;

    return true;
}

} // namespace

void SetHeadsFromSamples(StreamSegment& segment, std::span<const std::vector<int16_t>> channels, int16_t silence)
{
    const auto sounds = [silence](int16_t sample)
    {
        return sample != silence;
    };

    segment.heads.clear();
    segment.head_offsets.clear();
    for (const std::vector<int16_t>& samples : channels)
    {
        const auto found = static_cast<std::size_t>(std::ranges::find_if(samples, sounds) - samples.begin());
        const std::size_t first = found < samples.size() ? found : 0;
        std::vector<uint8_t> head;
        for (std::size_t i = first; i < std::min(samples.size(), first + kStreamHeadSamples); i++)
        {
            xsflib::AppendLe16(head, static_cast<uint16_t>(samples[i]));
        }
        segment.heads.push_back(head);
        segment.heads.push_back(std::move(head));
        segment.head_offsets.insert(segment.head_offsets.end(), 2, static_cast<uint32_t>(first));
    }
}

std::set<uint32_t> HeadChannelsAt(std::span<const uint8_t> memory, const ChannelSetup& setup,
                                  const std::vector<std::vector<uint8_t>>& heads, std::span<const uint32_t> offsets)
{
    std::set<uint32_t> channels;
    for (std::size_t i = 0; i < heads.size(); i++)
    {
        const uint64_t offset = uint64_t{kPcm16Bytes} * HeadOffset(offsets, i);
        const auto place = setup.bytes == 0 ? 0 : static_cast<uint32_t>(offset % setup.bytes);
        if (RingContains(memory, setup, place, heads[i]))
        {
            channels.insert(static_cast<uint32_t>(i / 2));
        }
    }

    return channels;
}

bool StreamMayEnd(const StreamTarget& target, uint64_t start_clock, uint32_t timer, uint64_t clock)
{
    // A sample lasts two ticks of the system's clock for each tick of the channel's timer.
    const uint64_t samples_clocks = 2 * uint64_t{timer} * target.samples;

    return !target.loop && clock >= start_clock + samples_clocks;
}

const StreamSegment& FirstSegment(const StreamTarget& target)
{
    if (target.order.empty())
    {
        return target.segments.at(0);
    }

    return target.segments.at(target.order.at(SamplesOf(target.segments, target.order).first));
}

OrderSamples SamplesOf(std::span<const StreamSegment> segments, std::span<const uint32_t> order)
{
    OrderSamples samples;
    std::optional<std::size_t> first;
    for (std::size_t entry = 0; entry < order.size(); entry++)
    {
        const StreamSegment& segment = segments[order[entry]];
        if (!first && !segment.silent)
        {
            first = entry;
            samples.lead = samples.total;
        }
        samples.before.push_back(samples.total);
        samples.total += segment.samples;
    }
    samples.first = first.value_or(0);

    return samples;
}

void SetChain(StreamTarget& target, std::vector<uint32_t> order, std::optional<std::size_t> loop_entry)
{
    const OrderSamples samples = SamplesOf(target.segments, order);
    target.order = std::move(order);
    target.loop_entry = loop_entry;
    target.samples = static_cast<uint32_t>(samples.total - samples.lead);
    target.loop_start = loop_entry ? static_cast<uint32_t>(samples.before.at(*loop_entry) - samples.lead) : 0;
    target.loop = loop_entry.has_value();
}

std::optional<std::string> TargetError(const StreamTarget& target)
{
    if (target.segments.empty())
    {
        return "the stream has no file";
    }

    // The levels: one for each entry, with the played head, and one only for a stream that loops.
    const std::size_t entries = target.order.empty() ? 1 : target.order.size();
    if (!target.levels.empty() && target.levels.size() != entries)
    {
        return "the stream gives " + std::to_string(target.levels.size()) + " levels for its " +
               std::to_string(entries) + " entries";
    }
    if (!target.levels.empty() && !target.played_head)
    {
        return "the levels of a stream's entries are checked only by the heads that its channels play";
    }
    const auto other_level = [&target](const ChannelLevel& level)
    {
        return level != target.levels.front();
    };
    if (target.loop && std::ranges::any_of(target.levels, other_level))
    {
        return "a stream that loops plays its entries at several levels";
    }
    if (target.order.empty())
    {
        return target.segments.size() == 1 ? std::nullopt
                                           : std::optional<std::string>("the stream's files have no order of play");
    }

    if (std::ranges::any_of(target.order, [&target](uint32_t segment) { return segment >= target.segments.size(); }) ||
        (target.loop_entry && *target.loop_entry >= target.order.size()))
    {
        return "the chain's order names a segment or an entry that it doesn't have";
    }
    const OrderSamples samples = SamplesOf(target.segments, target.order);
    if (target.loop_entry && *target.loop_entry < samples.first)
    {
        return "the chain's loop starts in its silence before the first sound";
    }
    if (target.samples != samples.total - samples.lead || target.loop != target.loop_entry.has_value() ||
        target.loop_start != (target.loop_entry ? samples.before[*target.loop_entry] - samples.lead : 0))
    {
        return "the chain's samples and loop aren't those of its order (SetChain)";
    }
    if (!target.played_head)
    {
        return "a chain's joins are found only by the heads that its channels play";
    }

    std::set<double> rates;
    std::set<uint32_t> steps;
    for (const uint32_t segment : target.order)
    {
        const StreamSegment& file = target.segments[segment];
        steps.insert(file.head_step);
        if (file.heads.size() != 2 * std::size_t{target.channels})
        {
            return "segment " + std::to_string(segment) + " of the chain has " + std::to_string(file.heads.size() / 2) +
                   " channels, and the stream has " + std::to_string(target.channels);
        }
        if (file.rate)
        {
            rates.insert(*file.rate);
        }
    }
    if (rates.size() > 1)
    {
        return "the chain's segments play at " + std::to_string(rates.size()) +
               " rates: a chain at several rates isn't supported";
    }
    if (steps.size() > 1)
    {
        return "the chain's segments fill their buffers with several steps";
    }

    return std::nullopt;
}

ChainJoins::ChainJoins(const StreamTarget& target, const ChannelStart& start, uint64_t start_clock)
    : segments_(target.segments),
      hardware_(start.hardware),
      sample_clocks_(2 * uint64_t{start.timer}),
      start_clock_(start_clock)
{
    const auto window = static_cast<uint64_t>(kJoinWindowMs * ntr::kSystemClockHz / 1000.0);
    const auto add = [&](std::size_t entry, uint64_t before)
    {
        const StreamSegment& segment = segments_.at(target.order.at(entry));
        uint64_t first = UINT64_MAX;
        uint64_t last = 0;
        for (std::size_t head = 0; head < segment.heads.size(); head++)
        {
            const uint64_t offset = HeadOffset(segment.head_offsets, head);
            first = std::min(first, offset);
            last = std::max(last, offset);
        }
        first = first == UINT64_MAX ? 0 : first;

        // The place of each head's first sample: the stream's start, the samples before the entry and the head's
        // offset.
        const uint64_t earliest = start_clock_ + sample_clocks_ * (before + first);
        joins_.push_back({.entry = entry,
                          .segment = target.order[entry],
                          .before = before,
                          .window_start = earliest > window ? earliest - window : 0,
                          .window_end = start_clock_ + sample_clocks_ * (before + last) + window});
    };

    // The stream starts at the first entry that isn't silent. A silent entry's heads can't be placed: its join gets no
    // check, and the next entry's place counts its samples.
    const OrderSamples samples = SamplesOf(segments_, target.order);
    for (std::size_t entry = samples.first + 1; entry < target.order.size(); entry++)
    {
        if (!segments_[target.order[entry]].silent)
        {
            add(entry, samples.before[entry] - samples.lead);
        }
    }
    if (target.loop_entry && !segments_[target.order[*target.loop_entry]].silent)
    {
        add(*target.loop_entry, samples.total - samples.lead);
    }
}

uint64_t ChainJoins::End() const
{
    // Past the window of the last join, by more than a step of the run in the window.
    return joins_.empty() ? start_clock_ : joins_.back().window_end + 2 * kSampleStep;
}

std::optional<uint64_t> ChainJoins::WindowStart() const
{
    return next_ < joins_.size() ? std::optional<uint64_t>(joins_[next_].window_start) : std::nullopt;
}

std::optional<std::string> ChainJoins::Add(std::span<const uint8_t> memory, std::span<const PlayedHeads::Open> open,
                                           uint64_t clock)
{
    if (next_ >= joins_.size() || clock < joins_[next_].window_start)
    {
        return std::nullopt;
    }

    // The heads of the join's segment, placed after the samples of the stream before it: a head played at its place
    // gives the stream's start.
    const Join& join = joins_[next_];
    const std::string name =
        "the chain's entry " + std::to_string(join.entry) + " (segment " + std::to_string(join.segment) + ")";
    if (!played_)
    {
        const StreamSegment& segment = segments_[join.segment];
        std::vector<uint32_t> offsets;
        for (std::size_t head = 0; head < segment.heads.size(); head++)
        {
            offsets.push_back(static_cast<uint32_t>(join.before + HeadOffset(segment.head_offsets, head)));
        }
        played_.emplace(segment.heads, std::move(offsets), segment.head_step);
    }

    if (!played_->Add(memory, open, clock))
    {
        if (clock > join.window_end)
        {
            return name + " doesn't play within " + std::to_string(static_cast<int>(kJoinWindowMs)) +
                   " ms of its place, " + std::to_string(join.before) + " samples after the stream's start";
        }
        return std::nullopt;
    }

    ChannelStart joined;
    const std::variant<uint64_t, std::string> result = played_->Start(open, joined);
    played_.reset();
    if (const std::string* error = std::get_if<std::string>(&result))
    {
        return name + ": " + *error;
    }
    if (joined.hardware != hardware_)
    {
        return name + " plays on other channels than the stream's start";
    }

    // The join's place, within one output sample.
    const uint64_t joined_clock = std::get<uint64_t>(result);
    const uint64_t off = joined_clock > start_clock_ ? joined_clock - start_clock_ : start_clock_ - joined_clock;
    if (off > kSampleStep)
    {
        const double samples = static_cast<double>(off) / static_cast<double>(sample_clocks_);
        return name + " plays " + std::to_string(static_cast<long long>(std::lround(samples))) + " samples " +
               (joined_clock > start_clock_ ? "after" : "before") + " its place";
    }

    next_++;
    return std::nullopt;
}

ChannelLevel StreamLevel(uint8_t volume)
{
    const uint16_t control = ntr::snd::StreamChannelVolume(volume);

    return {.volume = control & 0xFFu, .divider = static_cast<uint32_t>(control >> 8)};
}

EntryLevels::EntryLevels(const StreamTarget& target, const ChannelStart& start, uint64_t start_clock)
{
    if (target.levels.empty())
    {
        return;
    }

    // A stream of one file or one that loops has one level.
    if (target.order.empty() || target.loop)
    {
        spans_.push_back({.level = target.levels.front(), .begin = INT64_MIN, .end = INT64_MAX});
        return;
    }

    // One loop of the buffer, from the setup's bytes at the timer: a sample lasts two ticks of the system's clock for
    // each tick of the timer.
    const auto sample_clocks = static_cast<int64_t>(2 * uint64_t{start.timer});
    const auto setup = start.hardware.empty() ? start.setups.end() : start.setups.find(*start.hardware.begin());
    const std::optional<uint64_t> per_word = setup == start.setups.end() ? std::nullopt : SamplesPerWord(setup->second);
    if (per_word)
    {
        early_ = static_cast<int64_t>(*per_word * (setup->second.bytes / 4)) * sample_clocks;
    }

    // The entries' places count from the first that sounds, where the stream starts. The last entry's level holds
    // after its end.
    const OrderSamples samples = SamplesOf(target.segments, target.order);
    for (std::size_t entry = 0; entry < target.order.size(); entry++)
    {
        const auto before = static_cast<int64_t>(samples.before[entry]) - static_cast<int64_t>(samples.lead);
        const auto length = static_cast<int64_t>(target.segments[target.order[entry]].samples);
        const int64_t begin = static_cast<int64_t>(start_clock) + sample_clocks * before;
        const bool last = entry + 1 == target.order.size();
        spans_.push_back({.entry = entry,
                          .level = target.levels[entry],
                          .begin = begin,
                          .end = last ? INT64_MAX : begin + sample_clocks * length});
    }
}

std::vector<EntryLevel> EntryLevels::At(uint64_t clock) const
{
    constexpr auto kLate = static_cast<int64_t>(kLevelLateClocks);
    const auto now = static_cast<int64_t>(clock);
    std::vector<EntryLevel> levels;
    for (const Span& span : spans_)
    {
        if ((span.begin == INT64_MIN || span.begin - early_ <= now) &&
            (span.end == INT64_MAX || now < span.end + kLate))
        {
            levels.push_back({.entry = span.entry, .level = span.level});
        }
    }

    return levels;
}

std::optional<std::string> LevelError(std::span<const EntryLevel> levels, ChannelLevel level)
{
    const auto same = [level](const EntryLevel& entry)
    {
        return (entry.level.volume & ChannelLevel::kVolumeBits) == (level.volume & ChannelLevel::kVolumeBits) &&
               (entry.level.divider & ChannelLevel::kDividerBits) == (level.divider & ChannelLevel::kDividerBits);
    };
    if (std::ranges::any_of(levels, same))
    {
        return std::nullopt;
    }

    const auto text = [](const ChannelLevel& of)
    {
        return "(volume " + std::to_string(of.volume & ChannelLevel::kVolumeBits) + ", divider " +
               std::to_string(of.divider & ChannelLevel::kDividerBits) + ")";
    };
    std::string error = text(level) + ", not the level of";
    for (const EntryLevel& entry : levels)
    {
        error += (&entry == levels.data() ? " entry " : " or entry ") + std::to_string(entry.entry) + " " +
                 text(entry.level);
    }

    return levels.empty() ? text(level) + ", and no entry plays" : error;
}

PlayedHeads::PlayedHeads(std::vector<std::vector<uint8_t>> heads, std::vector<uint32_t> offsets, uint32_t step)
    : heads_(std::move(heads)), offsets_(std::move(offsets)), step_(step)
{
}

bool PlayedHeads::Add(std::span<const uint8_t> memory, std::span<const Open> open, uint64_t clock)
{
    std::map<uint32_t, uint32_t> positions;
    for (const Open& channel : open)
    {
        if (!channel.started)
        {
            continue;
        }

        positions[channel.channel] = channel.position;
        const uint32_t samples = channel.setup.bytes / kPcm16Bytes;
        if (channel.level.volume == 0 || samples == 0)
        {
            continue;
        }

        // The samples that the channel has played since the last call, up to its position, wrapping around its loop. A
        // call can come several output samples after the last: a burst of the ARM9 runs the machine past the end of a
        // step (ntdlib::ntr::Machine::Run). The channel's timer plays at most one sample more than the clocks between
        // the calls hold.
        const auto last = positions_.find(channel.channel);
        const uint64_t sample_clocks = 2 * uint64_t{channel.setup.timer};
        uint32_t passed = 1;
        if (last != positions_.end() && last->second < samples && channel.position < samples && sample_clocks != 0 &&
            clock > last_clock_)
        {
            const uint64_t most = std::min<uint64_t>((clock - last_clock_) / sample_clocks + 1, samples);
            passed = std::clamp<uint32_t>((channel.position + samples - last->second) % samples, 1,
                                          static_cast<uint32_t>(most));
        }

        for (uint32_t back = 0; back < passed; back++)
        {
            const uint32_t sample = (channel.position + samples - back) % samples;
            for (std::size_t head = 0; head < heads_.size(); head++)
            {
                if (heads_[head].empty() || plays_.contains({channel.channel, head}) ||
                    !RingContains(memory, channel.setup, kPcm16Bytes * sample, heads_[head], step_))
                {
                    continue;
                }

                // The head's first sample played `back` samples ago, and the stream's first sample the head's offset
                // before that. A sample lasts two ticks of the system's clock for each tick of the channel's timer.
                const uint64_t before = sample_clocks * (back + HeadOffset(offsets_, head));
                plays_[{channel.channel, head}] = {.stream_channel = static_cast<uint32_t>(head / 2),
                                                   .start_clock = clock > before ? clock - before : 0};
            }
        }
    }
    positions_ = std::move(positions);
    last_clock_ = clock;

    // Every channel of the stream with a head must be played.
    std::set<uint32_t> played;
    for (const auto& [key, play] : plays_)
    {
        played.insert(play.stream_channel);
    }
    for (std::size_t head = 0; head < heads_.size(); head++)
    {
        if (!heads_[head].empty() && !played.contains(static_cast<uint32_t>(head / 2)))
        {
            return false;
        }
    }

    return !plays_.empty();
}

bool PlayedHeads::Any() const
{
    return !plays_.empty();
}

void PlayedHeads::Hold(std::span<const ntr::snd::Command> commands)
{
    if (Any())
    {
        held_.insert(held_.end(), commands.begin(), commands.end());
    }
}

std::span<const ntr::snd::Command> PlayedHeads::Held() const
{
    return held_;
}

std::variant<uint64_t, std::string> PlayedHeads::Start(std::span<const Open> open, ChannelStart& start) const
{
    // The stream's channels with heads, and the open channels that played them.
    std::set<uint32_t> head_channels;
    for (std::size_t head = 0; head < heads_.size(); head++)
    {
        if (!heads_[head].empty())
        {
            head_channels.insert(static_cast<uint32_t>(head / 2));
        }
    }
    std::set<uint32_t> hardware;
    uint64_t first = UINT64_MAX;
    uint64_t last = 0;
    for (const auto& [key, play] : plays_)
    {
        hardware.insert(key.first);
        first = std::min(first, play.start_clock);
        last = std::max(last, play.start_clock);
    }

    // The stream's channels must still be open, on at least as many buffers as the stream has channels with heads, at
    // one timer and one level. A game may play a mono stream on two channels with two buffers: each channel has
    // played a head. Every other open channel must be silent.
    std::set<uint32_t> buffers;
    std::set<uint32_t> timers;
    std::set<std::pair<uint32_t, uint32_t>> levels;
    std::set<uint32_t> others;
    for (const Open& channel : open)
    {
        if (!hardware.contains(channel.channel))
        {
            if (channel.level.volume != 0)
            {
                return "another channel of the stream player sounds at the stream's start";
            }
            others.insert(channel.channel);
            continue;
        }

        buffers.insert(channel.setup.data);
        timers.insert(channel.setup.timer);
        levels.insert({channel.level.volume, channel.level.divider});
    }
    const auto closed = [&open](uint32_t channel)
    {
        return std::ranges::none_of(open, [channel](const Open& o) { return o.channel == channel; });
    };
    if (std::ranges::any_of(hardware, closed))
    {
        return "one of the stream's channels closes before the stream's start";
    }
    if (buffers.size() < head_channels.size())
    {
        return "the stream's channels play " + std::to_string(buffers.size()) + " buffers, and the stream has " +
               std::to_string(head_channels.size()) + " channels";
    }
    if (timers.size() != 1 || *timers.begin() == 0)
    {
        return "the stream's channels play at different rates";
    }
    if (levels.size() != 1)
    {
        return "the stream's channels play at different levels";
    }
    if (last - first > 2 * uint64_t{*timers.begin()})
    {
        return "the stream's channels start more than a sample apart";
    }

    start.started = true;
    start.hardware = std::move(hardware);
    start.timer = *timers.begin();
    start.rate = static_cast<double>(sdat::kTimerClockHz) / start.timer;
    start.level = ChannelLevel{.volume = levels.begin()->first, .divider = levels.begin()->second};
    start.others = std::move(others);

    return first;
}

std::size_t ReadCommands(const ntr::snd::CommandList& list, std::span<const uint8_t> memory,
                         const std::vector<std::vector<uint8_t>>& heads, uint32_t channels, ChannelStart& start,
                         const std::function<void(std::string)>& fail, std::optional<double> rate,
                         bool heads_after_start)
{
    for (std::size_t i = 0; i < list.size(); i++)
    {
        const ntr::snd::Command& command = list[i];
        if (command.id == CommandId::kSetUpPcmChannel)
        {
            RecordSetup(command, start.setups, rate);
            continue;
        }

        if (command.id != CommandId::kStartTimer)
        {
            continue;
        }

        // The channels that the timer starts and the stream's channels that they play.
        std::set<uint32_t> played;
        std::set<uint32_t> timers;
        std::size_t playing = 0;
        std::map<uint32_t, uint32_t> buffers; // with `heads_after_start`: each buffer, and the stream's channel
        for (const auto& [channel, setup] : start.setups)
        {
            if (heads_after_start && (command.args[0] & (1u << channel)) != 0)
            {
                buffers.try_emplace(setup.data, static_cast<uint32_t>(buffers.size()));
            }
            const std::set<uint32_t> plays =
                heads_after_start ? std::set<uint32_t>{buffers[setup.data]} : HeadChannelsAt(memory, setup, heads);
            if ((command.args[0] & (1u << channel)) != 0 && !plays.empty())
            {
                played.insert(plays.begin(), plays.end());
                timers.insert(setup.timer);
                start.hardware.insert(channel);
                playing++;
            }
        }
        if (played.size() != channels || playing < channels)
        {
            start.hardware.clear();
            continue;
        }

        start.started = true;
        if (timers.size() != 1 || *timers.begin() == 0)
        {
            fail("the stream's channels play at different rates");
            return i + 1;
        }
        start.timer = *timers.begin();
        start.rate = static_cast<double>(sdat::kTimerClockHz) / start.timer;
        return i + 1;
    }

    return list.size();
}

void ReadCommandsAfterStart(std::span<const ntr::snd::Command> list, ChannelStart& start, bool ends_in_run,
                            const std::function<void(std::string)>& fail, std::span<const EntryLevel> levels)
{
    for (const ntr::snd::Command& command : list)
    {
        if (const std::optional<std::string> change = ChangeAfterStart(command, start, ends_in_run, levels))
        {
            fail("a driver command after the start " + *change);
            return;
        }
    }
}

std::optional<std::string> SetupLoopError(const ChannelSetup& setup, uint32_t samples, uint32_t loop_start, bool loop)
{
    const std::optional<uint64_t> per_word = SamplesPerWord(setup);
    if (!per_word)
    {
        return "the stream's channel plays neither PCM nor IMA-ADPCM";
    }
    if (setup.loops != loop)
    {
        return loop ? "the stream's record has a loop, and its channel doesn't repeat one"
                    : "the stream's channel repeats a loop, and its record has none";
    }

    const uint64_t setup_end = *per_word * (setup.bytes / 4);
    const uint64_t setup_loop = *per_word * setup.loop_start;
    if (setup_end != samples || (loop && setup_loop != loop_start))
    {
        return "the stream's channel plays " + std::to_string(setup_end) + " samples with a loop from " +
               std::to_string(setup_loop) + ", and its record gives " + std::to_string(samples) + " with a loop from " +
               std::to_string(loop_start);
    }

    return std::nullopt;
}

StreamFileReads::StreamFileReads(uint32_t start, uint32_t end) : start_(start), end_(end)
{
}

void StreamFileReads::Add(uint32_t address, uint32_t bytes, bool after_start)
{
    uint32_t first = std::max(address, start_);
    uint32_t last = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{address} + bytes, end_));
    if (first >= last)
    {
        return;
    }

    // After the start, a read counts when the reads before the start don't cover it.
    auto next = before_.upper_bound(first);
    if (after_start)
    {
        const bool covered = next != before_.begin() && std::prev(next)->second >= last;
        refilled_ = refilled_ || !covered;
        return;
    }

    // Before the start, the read joins the runs that it touches.
    if (next != before_.begin() && std::prev(next)->second >= first)
    {
        next = std::prev(next);
        first = next->first;
        last = std::max(last, next->second);
        next = before_.erase(next);
    }
    while (next != before_.end() && next->first <= last)
    {
        last = std::max(last, next->second);
        next = before_.erase(next);
    }
    before_[first] = last;
}

bool StreamFileReads::Refilled() const
{
    const bool whole =
        start_ < end_ && before_.size() == 1 && before_.begin()->first == start_ && before_.begin()->second == end_;

    return refilled_ || whole;
}

std::vector<uint32_t> FindStreamStarts(const ntr::LoadedCode& arm9)
{
    std::vector<arm::Routine> routines;
    std::set<uint32_t> prepares;
    std::vector<uint32_t> addresses = arm::RoutineStarts(arm9.bytes, arm9.address);
    const std::vector<uint32_t> thumb = arm::ThumbRoutineStarts(arm9.bytes, arm9.address);
    addresses.insert(addresses.end(), thumb.begin(), thumb.end());
    for (const uint32_t address : addresses)
    {
        arm::Routine routine = arm::ReadRoutine(arm9.bytes, arm9.address, address, kReadLimit);
        if (routine.steps.empty())
        {
            continue;
        }

        if (MatchStreamPrepare(routine))
        {
            prepares.insert(address);
        }
        routines.push_back(std::move(routine));
    }

    std::vector<uint32_t> starts;
    for (const arm::Routine& routine : routines)
    {
        if (MatchStreamStart(routine, prepares))
        {
            starts.push_back(routine.address);
        }
    }

    return starts;
}

std::string StreamLabel(const sdat::Archive& archive, uint32_t stream)
{
    const bool named =
        stream < archive.streams.size() && archive.streams[stream] && !archive.streams[stream]->name.empty();

    return named ? archive.streams[stream]->name : "STRM_" + std::to_string(stream);
}

std::optional<uint32_t> StreamFile(const sdat::Archive& archive, uint32_t stream)
{
    if (stream >= archive.streams.size() || !archive.streams[stream])
    {
        return std::nullopt;
    }

    const uint32_t id = archive.streams[stream]->file_id & sdat::kFileIdBits;
    if (id >= archive.files.size() || archive.files[id].size == 0)
    {
        return std::nullopt;
    }

    return id;
}

std::optional<uint32_t> ArchiveFileOffset(std::span<const uint8_t> image, uint32_t archive_file, uint32_t file_id)
{
    try
    {
        const ntr::Rom rom = ntr::Rom::Parse(image);
        const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(archive_file));
        if (file_id >= archive.files.size())
        {
            return std::nullopt;
        }

        return rom.Files().at(archive_file).start + archive.files[file_id].offset;
    }
    catch (const std::exception&)
    {
        return std::nullopt;
    }
}

StreamSegment ArchiveStreamSegment(const ntr::Rom& rom, uint32_t archive_file, const sdat::Archive& archive,
                                   uint32_t file, const sdat::Stream& stream, bool played_head, StreamFill fill)
{
    if (fill.step == 0 || (fill.step > 1 && !played_head))
    {
        throw std::logic_error("a fill's step above 1 is checked only by the heads that the channels play");
    }

    StreamSegment segment;
    segment.file_start = rom.Files().at(archive_file).start + archive.files[file].offset;
    segment.file_end = segment.file_start + archive.files[file].size;
    segment.samples = stream.samples;
    if (!played_head)
    {
        segment.heads = StreamHeads(stream);
        return segment;
    }

    // The stream player writes silence as 0.
    std::vector<std::vector<int16_t>> channels;
    for (uint32_t channel = 0; channel < stream.channels; channel++)
    {
        channels.push_back(StreamPlayerSamples(stream, channel));
    }
    SetHeadsFromSamples(segment, channels, 0);
    const auto silence = [](const std::vector<int16_t>& samples)
    {
        return std::ranges::all_of(samples, [](int16_t sample) { return sample == 0; });
    };
    segment.silent = std::ranges::all_of(channels, silence);
    segment.rate = stream.sample_rate;

    // A fill that writes `step` samples for each of the stream's writes the stream's sample last.
    if (fill.step > 1)
    {
        segment.head_step = fill.step;
        segment.samples *= fill.step;
        segment.rate =
            static_cast<double>(sdat::kTimerClockHz) / inis::ChannelTimer(fill.step, stream.timer, fill.bugs);
        for (uint32_t& offset : segment.head_offsets)
        {
            offset = offset * fill.step + fill.step - 1;
        }
    }

    return segment;
}

StreamTarget ArchiveStreamTarget(const ntr::Rom& rom, uint32_t archive_file, uint32_t stream,
                                 const std::set<uint32_t>& reserved)
{
    const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(archive_file));
    const uint32_t file = StreamFile(archive, stream).value();
    const sdat::Stream parsed = sdat::StreamOf(archive, stream);
    StreamTarget target;
    target.left_out = reserved;
    target.left_out.erase(file);
    target.segments.push_back(ArchiveStreamSegment(rom, archive_file, archive, file, parsed, false));
    target.channels = parsed.channels;
    target.samples = parsed.samples;
    target.loop_start = parsed.loop_start;
    target.loop = parsed.loop != 0;

    return target;
}

StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, uint32_t archive_file,
                        const StreamTarget& target, double seconds, const ntr::BackupMemory& backup)
{
    const auto check = [&](ntr::Machine& machine, const std::function<void(std::string)>& fail)
    {
        const ntr::Rom rom = ntr::Rom::Parse(image);
        const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(archive_file));
        GuardCardReads(machine, rom, archive_file, archive, target.left_out, hook_clock, fail);
    };

    return RunStreamMini(image, hook_clock, target, seconds, backup, check);
}

StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, const StreamTarget& target, double seconds,
                        const ntr::BackupMemory& backup, const CardReadCheck& check)
{
    StreamRun run;
    if (const std::optional<std::string> error = TargetError(target))
    {
        run.error = error;
        return run;
    }

    const StreamSegment& first = FirstSegment(target);
    const ntr::Rom rom = ntr::Rom::Parse(image);
    const auto machine = std::make_unique<ntr::Machine>(rom, backup);

    // The silent entries before a chain's first sound play before its heads: their time adds to the limit.
    double limit = seconds;
    if (!target.order.empty() && first.rate && *first.rate > 0)
    {
        limit += static_cast<double>(SamplesOf(target.segments, target.order).lead) / *first.rate;
    }
    const std::span<uint8_t> memory = machine->MainMemory();
    const std::function<void(std::string)> fail = [&run](std::string error)
    {
        if (!run.error)
        {
            run.error = std::move(error);
        }
    };

    // After the hook, each card read must reach a range that the set keeps. The reads of the stream's file show the
    // refills of the buffers.
    check(*machine, fail);
    StreamFileReads reads(first.file_start, first.file_end);
    ChannelStart start;
    start.rising = target.rises_at_start;
    machine->on_card_read = [guard = std::move(machine->on_card_read), &reads, &start](uint32_t address, uint32_t bytes)
    {
        guard(address, bytes);
        reads.Add(address, bytes, start.started);
    };

    // Where the run finds the start by the heads that the channels play: the heads, with the commands from the first
    // played head on, and the start's clock. A chain's joins are followed on the boot with no backup memory alone.
    PlayedHeads played(first.heads, first.head_offsets, first.head_step);
    uint64_t start_clock = 0;
    const bool follow_chain = !target.order.empty() && NoBackupMemory(backup);
    std::optional<ChainJoins> joins;
    const auto may_end = [&]
    {
        return StreamMayEnd(target, start_clock, start.timer, machine->Clock());
    };

    // For a target with levels, on every boot: the levels that fit at the machine's clock once the stream has started.
    std::optional<EntryLevels> entry_levels;
    const auto levels_now = [&]
    {
        return entry_levels ? entry_levels->At(machine->Clock()) : std::vector<EntryLevel>{};
    };

    // The lists of the driver's commands give the start of the stream's channels. The game must leave the stream alone
    // from the command after the start on, in the start list too. The stream player stops the channels of a stream
    // without a loop at its end.
    machine->on_fifo_word = [&](bool to_arm7, uint32_t word)
    {
        const std::optional<ntr::snd::CommandList> list =
            to_arm7 ? ntr::snd::SoundCommands(memory, word) : std::nullopt;
        if (!list)
        {
            return;
        }
        // A sequence counts from the boot on, before the hook too: it may still play after the stream's start.
        for (const ntr::snd::Command& command : *list)
        {
            if (command.id == CommandId::kStartSequence || command.id == CommandId::kPrepareSequence)
            {
                start.sequence_players.insert(ntr::snd::PlayerOf(command));
            }
        }
        const bool from_boot = target.played_head || !target.commands_after_hook;
        if (!from_boot && machine->Clock() < hook_clock)
        {
            return;
        }

        if (target.played_head && !start.started)
        {
            for (const ntr::snd::Command& command : *list)
            {
                if (command.id == CommandId::kSetUpPcmChannel)
                {
                    RecordSetup(command, start.setups, first.rate);
                }
            }
            played.Hold(*list);
            return;
        }
        if (target.played_head)
        {
            ReadCommandsAfterStart(*list, start, may_end(), fail, levels_now());
            return;
        }

        std::span<const ntr::snd::Command> after_start = *list;
        if (!start.started)
        {
            after_start = after_start.subspan(ReadCommands(*list, memory, first.heads, target.channels, start, fail,
                                                           first.rate, target.heads_after_start));
            if (start.started && target.loop_in_setup)
            {
                CheckSetupLoops(start, target, fail);
            }
        }
        if (start.started)
        {
            const bool ends_in_run = !target.loop && target.samples <= start.rate * kMiniPlaySeconds;
            ReadCommandsAfterStart(after_start, start, ends_in_run, fail);
        }
    };

    // From the hook until the channels sound, the run goes an output sample at a time. The start is the first sample in
    // which the sound unit plays one of them. The output counts from the first step that begins after the start.
    std::vector<ntr::SoundOutput> out;
    OutputWatch watch;
    uint64_t end = static_cast<uint64_t>(limit * ntr::kSystemClockHz);
    bool sounding = false;
    const auto sounds = [&machine](uint32_t channel)
    {
        return machine->Arm7().Sound().Busy(static_cast<int>(channel));
    };
    // Where the stream player fills the buffers after the start: the hardware channels whose buffers have started with
    // a head, and the stream's channels of those heads.
    std::set<uint32_t> filled;
    std::set<uint32_t> filled_channels;
    bool hook_passed = false;

    // The stub never returns to the hook. The run stops at the hook's address, and an entry after the boot's fails.
    // After a stop the run goes on without the stop address until the clock has passed the stop's.
    arm::Cpu& arm9 = machine->Arm9();
    std::size_t hook_entries = 0;
    std::optional<uint64_t> stopped_at;
    if (target.hook)
    {
        arm9.SetStopAddress(*target.hook & ~1u);
    }
    while (!run.error && machine->Clock() < end)
    {
        if (stopped_at && machine->Clock() > *stopped_at)
        {
            arm9.SetStopAddress(*target.hook & ~1u);
            stopped_at.reset();
        }
        const bool after_hook = machine->Clock() >= hook_clock;
        const std::optional<uint64_t> window = joins ? joins->WindowStart() : std::nullopt;
        const bool in_window = window && machine->Clock() >= *window;
        const uint64_t step = (after_hook && !sounding) || in_window ? kSampleStep : kRunStep;
        const bool playing = sounding;
        uint64_t until = std::min(end, machine->Clock() + step);
        if (target.played_head && !after_hook)
        {
            until = std::min(until, hook_clock);
        }
        if (machine->Run(until, out) && target.hook)
        {
            if (++hook_entries > 1)
            {
                fail("the game enters the hook again after the stub has started");
            }
            arm9.SetStopAddress(arm::kNoStopAddress);
            stopped_at = machine->Clock();
        }
        if (joins && joins->WindowStart() && machine->Clock() >= *joins->WindowStart())
        {
            if (const std::optional<std::string> error =
                    joins->Add(memory, OpenChannels(*machine, start.setups), machine->Clock()))
            {
                fail(*error);
            }
        }
        if (target.played_head && !sounding && machine->Clock() >= hook_clock)
        {
            sounding = StepPlayedHeads(*machine, target, played, start, hook_passed, start_clock, fail);
            if (sounding)
            {
                if (target.list)
                {
                    if (std::optional<std::string> error = ListError(memory, *target.list))
                    {
                        fail(std::move(*error));
                    }
                }
                run.start_ms = ClockMs(start_clock);
                end = machine->Clock() + static_cast<uint64_t>(kMiniPlaySeconds * ntr::kSystemClockHz);
                if (!target.levels.empty())
                {
                    entry_levels.emplace(target, start, start_clock);
                }
                ReadCommandsAfterStart(played.Held(), start, may_end(), fail, levels_now());
                if (follow_chain)
                {
                    joins.emplace(target, start, start_clock);
                    end = std::max(end, joins->End());
                }
            }
        }

        // Each step after the start, until the stream may end, each of the stream's channels must have a level that an
        // entry gives then: a change that never comes fails, and so does a wrong level at the start.
        if (entry_levels && !may_end())
        {
            const std::vector<EntryLevel> fit = levels_now();
            for (const uint32_t channel : start.hardware)
            {
                const ntr::ChannelControl control = machine->Arm7().Sound().ControlOf(static_cast<int>(channel));
                if (const std::optional<std::string> error =
                        LevelError(fit, {.volume = control.volume, .divider = control.divider}))
                {
                    fail("the stream's channel " + std::to_string(channel) + " has the level " + *error);
                }
            }
        }

        for (const uint32_t channel : target.heads_after_start ? start.hardware : std::set<uint32_t>{})
        {
            const std::set<uint32_t> plays =
                HeadChannelsAt(memory, start.setups.at(channel), first.heads, first.head_offsets);
            if (!plays.empty())
            {
                filled.insert(channel);
                filled_channels.insert(plays.begin(), plays.end());
            }
        }
        if (playing)
        {
            watch.Add(out);
        }
        out.clear();
        if (!target.played_head && start.started && !sounding && std::ranges::any_of(start.hardware, sounds))
        {
            sounding = true;
            run.start_ms = ClockMs(machine->Clock());
            end = machine->Clock() + static_cast<uint64_t>(kMiniPlaySeconds * ntr::kSystemClockHz);
        }
    }

    run.rate = start.rate;
    run.sounded = watch.Sounded();
    run.level = start.level;
    if (!sounding && target.played_head)
    {
        fail("no channel of the stream player plays the stream's samples within " +
             std::to_string(static_cast<int>(limit)) + " s of the boot");
    }
    else if (!sounding)
    {
        fail("the stream's channels don't sound within " + std::to_string(static_cast<int>(limit)) + " s of the boot");
    }
    else if (target.heads_after_start && (filled != start.hardware || filled_channels.size() != target.channels))
    {
        fail("the stream's channels don't play the stream: their buffers never start with the stream's samples");
    }
    else if (joins && joins->WindowStart())
    {
        fail("the run ends before the chain's last join");
    }
    else if (!reads.Refilled())
    {
        fail("the stream player reads nothing more of the stream's file after the start");
    }

    return run;
}

std::optional<std::string> ListError(std::span<const uint8_t> memory, const ListWords& list)
{
    for (std::size_t i = 0; i < list.words.size(); i++)
    {
        const auto address = static_cast<uint32_t>(list.address + 4 * i);
        if (!ntr::InMainMemory(memory, address, 4) ||
            xsflib::LoadLe32(&memory[address - ntr::kMainMemory]) != list.words[i])
        {
            return "the game's list doesn't hold the song's streams at entry " + std::to_string(i);
        }
    }

    return std::nullopt;
}

CardReadCheck KeptReadsCheck(std::vector<std::pair<uint32_t, uint32_t>> kept, uint64_t hook_clock)
{
    return [kept = std::move(kept), hook_clock](ntr::Machine& machine, const std::function<void(std::string)>& fail)
    {
        machine.on_card_read = [&machine, kept, hook_clock, fail](uint32_t address, uint32_t bytes)
        {
            if (machine.Clock() >= hook_clock && !xsflib::Reaches(kept, address, bytes))
            {
                fail(ReadOutsideSetError(address));
            }
        };
    };
}

StreamMiniResult RunStreamMiniOnBoots(std::vector<uint8_t> image, std::span<const SetBoot> boots,
                                      const StreamTarget& target,
                                      const std::vector<std::pair<uint32_t, uint32_t>>& kept,
                                      const std::string& label)
{
    std::vector<StreamRun> runs;
    for (const SetBoot& boot : boots)
    {
        const auto run_stream = [&]
        {
            return RunStreamMini(image, boot.hook_clock, target, boot.seconds, boot.backup,
                                 KeptReadsCheck(kept, boot.hook_clock));
        };
        runs.push_back(RunOnBoot(boot.backup, run_stream));
    }

    StreamMiniResult result;
    result.error = BootsError(BackupsOf(boots), StreamChecks(runs));
    result.start_ms = runs.front().start_ms;
    result.level = runs.front().level;
    if (result.error)
    {
        return result;
    }
    // A fade-in may start from silence (rule 4 of ReadCommandsAfterStart): the stream must sound by the run's end.
    if (target.rises_at_start && (!result.level || (result.level->volume & ChannelLevel::kVolumeBits) == 0))
    {
        result.error = "the game keeps the stream's channel silent";
        return result;
    }

    result.timing = StreamTiming(target.samples, target.loop_start, target.loop, runs.front().rate);
    PrintRenderReport(label, TimeFromPlayer(std::move(image), result.start_ms, label, *result.timing));

    return result;
}

StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, uint32_t archive_file, uint32_t stream,
                        const std::set<uint32_t>& reserved, double seconds, const ntr::BackupMemory& backup)
{
    const ntr::Rom rom = ntr::Rom::Parse(image);

    return RunStreamMini(image, hook_clock, archive_file, ArchiveStreamTarget(rom, archive_file, stream, reserved),
                         seconds, backup);
}

xsflib::rip::Timing StreamTiming(uint32_t samples, uint32_t loop_start, bool loop, double rate)
{
    const auto ms = [rate](double count)
    {
        return static_cast<long long>(1000.0 * count / rate + 0.5);
    };

    if (!loop || loop_start >= samples)
    {
        return {.length_ms = ms(samples)};
    }

    const xsflib::rip::LoopPass pass{.start_ms = ms(loop_start), .length_ms = ms(samples - loop_start)};

    return {.length_ms = pass.start_ms + xsflib::rip::kLengthLoops * pass.length_ms,
            .fade_ms = static_cast<long long>(ntr::LengthRules().fade_ms),
            .loop = pass};
}

std::vector<BootRun> StreamChecks(std::span<const StreamRun> runs)
{
    std::vector<BootRun> checks;
    for (const StreamRun& run : runs)
    {
        BootRun& check = checks.emplace_back(BootRun{run.error, run.sounded});
        if (!check.error && run.rate != runs.front().rate)
        {
            check.error = "the stream's channels play at another rate than with no backup memory";
        }
    }

    return checks;
}

} // namespace twosf::rip
