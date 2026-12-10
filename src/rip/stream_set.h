// SPDX-License-Identifier: MIT

// The streams (STRM) of a set for a game on the SDK's sound archive player. The game's code plays them, as it plays the
// sequences.
//
// The library's sound archive keeps the record and the FAT entry of each stream of the set, and the stream's file
// contains zeros there. Each stream file goes in a library of its own, at the file's offset in the library's image. A
// stream's mini names the set's library as `_lib` and the stream's library as `_lib2`. Its block is a stub that calls
// the SDK's NNS_SndArcStrmStart, or the routines of the game's stream manager where the table of games gives them
// (rip/sdat_set.h, SoundKind::kStream). The block is written over the library's stub. The library and the sequences'
// minis stay as they are without streams.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/snd/driver.h"
#include "ntdlib/ntr/sound.h"
#include "ntdlib/sdat/formats.h"
#include "xsflib/known_bugs.h"
#include "xsflib/rip/length.h"

#include "rip/boots.h"

namespace twosf::rip
{

// The routines of `arm9`, the ARM9 binary decompressed at its address, that have the shape of the SDK's
// NNS_SndArcStrmStart(handle, stream, offset). That routine makes two calls and returns. The first passes its three
// arguments to the stream's prepare, and the second passes the handle to the start of the prepared stream. The prepare
// calls the stream record's getter (NNS_SndArcGetStrmInfo) with the stream, reads the record's priority (a byte at 5)
// and player (a byte at 6), and calls the stream player's prepare with the handle. It loads nothing else. The rule
// reads ARM and Thumb code: Pokémon Black 2's sound code is Thumb. A Thumb start has bit 0 set.
std::vector<uint32_t> FindStreamStarts(const ntdlib::ntr::LoadedCode& arm9);

// A stream's label: its name in the archive, or "STRM_" and its number.
std::string StreamLabel(const ntdlib::sdat::Archive& archive, uint32_t stream);

// The archive's file of `stream`. Nothing when the stream has no record, or when its file isn't in the archive.
std::optional<uint32_t> StreamFile(const ntdlib::sdat::Archive& archive, uint32_t stream);

// Where the library's image `image` places the file `file_id` of the sound archive, the image's file `archive_file`:
// the offset in the image. Nothing when the image's archive doesn't parse or has no such file.
std::optional<uint32_t> ArchiveFileOffset(std::span<const uint8_t> image, uint32_t archive_file, uint32_t file_id);

// The level of a hardware channel as the driver's command sets it: the volume and the divider.
struct ChannelLevel
{
    // The bits that the hardware reads: 7 of the volume and 2 of the divider.
    static constexpr uint32_t kVolumeBits = 0x7F;
    static constexpr uint32_t kDividerBits = 3;

    uint32_t volume = 0;
    uint32_t divider = 0;

    bool operator==(const ChannelLevel&) const = default;
};

// The level that the SDK's stream player sets on a stream's channels for the stream volume `volume`, with no fade
// (ntdlib::ntr::snd::StreamChannelVolume).
ChannelLevel StreamLevel(uint8_t volume);

// The level of entry `entry` of a chain's order (StreamTarget::levels).
struct EntryLevel
{
    std::size_t entry = 0;
    ChannelLevel level;
};

// What a stream mini's run on ntdlib's DS gives: its boot, then the stream's start. `start_ms` is the time from the
// boot to the first output sample of the sound unit in which the stream's channels play. `rate` is the channels' rate
// in Hz, from the timer that the game gives them. `sounded` says whether the sound unit's output changed after the
// start. `level` is the level of the stream's channels (ChannelStart::level). `error` says why the run doesn't count.
struct StreamRun
{
    std::optional<std::string> error;
    double start_ms = 0;
    double rate = 0;
    bool sounded = false;
    std::optional<ChannelLevel> level;
};

// A hardware channel as a list of the driver's commands sets it up: the address of its data, the bytes that it plays
// (the start and the length of its loop), the ticks of its timer a sample, its format (0 for PCM8, 1 for PCM16, 2 for
// IMA-ADPCM), whether it repeats its loop, and the loop's start in words of 4 bytes.
struct ChannelSetup
{
    uint32_t data = 0;
    uint32_t bytes = 0;
    uint32_t timer = 0;
    uint32_t format = 0;
    bool loops = false;
    uint32_t loop_start = 0;
};

// The start of a stream's channels, from the lists of the driver's commands up to it. `setups` gives each hardware
// channel's setup, as the last list that set it up gave it. `hardware` gives the channels that play the stream once
// `started`, and `timer` the ticks of their timer a sample. `level` is the first level that a command after the start
// gives one of them, in the start list or a later one. Where the run finds the start by the heads that the channels
// play (StreamTarget::played_head), `level` is the channels' level at the start and `others` gives the other open
// channels. For a stream player that keeps its channels open (StreamTarget::channels_open), `silence_ends` is set, and
// `ended` says whether a level of 0 or a stop has ended the stream.
struct ChannelStart
{
    std::map<uint32_t, ChannelSetup> setups;
    bool started = false;
    std::set<uint32_t> hardware;
    uint32_t timer = 0;
    double rate = 0;
    std::optional<ChannelLevel> level;
    std::set<uint32_t> others;
    bool silence_ends = false;
    bool ended = false;
    bool rising = false; // whether the level may still rise, in a fade-in at the start (StreamTarget::rises_at_start)
    std::set<int> sequence_players; // the players on which the run starts or prepares a sequence, from the boot on
};

// Reads `list`, a list of the driver's commands, into `start`, up to the command that starts the timers of a hardware
// channel for each of the stream's `channels`. Each such hardware channel's data in `memory`, the DS's main memory,
// starts with a head of `heads`: the first block of each of the stream's channels as the file stores it, then decoded
// to 16-bit PCM, in the channels' order. Where a channel plays fewer bytes than its block has, as the stream player's
// buffer of a stream of PCM that stores each channel as one block, the data equals the block's start. A silent start
// matches several channels. Where `rate` is given, a setup counts only when its timer gives that rate within 1 %. With
// `heads_after_start`, for a stream player that fills the buffers only after the start, each buffer of the channels
// that the command starts counts as one of the stream's channels, in their order, and the heads aren't read. Two
// hardware channels can play one buffer, such as a stream of one channel in the middle. Calls `fail` when the channels'
// timers differ. Returns the number of commands read: up to and including the command that starts the channels, or the
// whole list.
std::size_t ReadCommands(const ntdlib::ntr::snd::CommandList& list, std::span<const uint8_t> memory,
                         const std::vector<std::vector<uint8_t>>& heads, uint32_t channels, ChannelStart& start,
                         const std::function<void(std::string)>& fail, std::optional<double> rate = std::nullopt,
                         bool heads_after_start = false);

// Reads `list`, commands of the driver after the command that starts the stream's channels of `start`: the rest of the
// start list, or a later list. The length tag assumes that the game leaves the stream alone in the run. Calls `fail`
// when a command changes what the stream plays:
// 1. a command that starts the timer of one of the stream's channels, or sets one up (PCM, PSG or noise): another sound
//    takes the channel, or the stream restarts;
// 2. a command that stops the timer of one of them, unless `ends_in_run`: the stream has no loop and its samples end
//    within the run, where the stream player stops its channels;
// 3. a command that sets another timer for one of them than the start's: the length tag uses the start's rate;
// 4. a command that sets the volume of one of them to 0, or sets a level that differs from the first level after the
//    start command: a fade sends several levels. The stream player sends the first level in the start list, after
//    the start command, or sends none. Where `start` sets `rising`, a volume of 0 passes until the first level, and
//    each level that is louder than the one before, with the same divider, passes until a level repeats: a fade-in at
//    the start. With `levels`, the levels of the entries that fit the command's time (EntryLevels::At), a volume
//    command for them passes when its level is one of those, a volume of 0 included, and fails otherwise;
// 5. a command of Interference (rip/sdat_set.h) other than a channel's volume. The stream player sends none of them. A
//    player's parameter passes for a player on which the run plays no sequence (ChannelStart::sequence_players): it
//    changes nothing that sounds.
// Where `start` sets `silence_ends`, a volume of 0 passes like a stop under `ends_in_run`, and either ends the stream.
// A level above 0 for one of the stream's channels after that end fails, and so does a level above 0 for one of the
// `others`. Every other command passes: the pans, the alarms and the timers of other channels, and every command for
// other channels. The alarms refill the buffers. Records the first level after the start command in `start`.
void ReadCommandsAfterStart(std::span<const ntdlib::ntr::snd::Command> list, ChannelStart& start, bool ends_in_run,
                            const std::function<void(std::string)>& fail, std::span<const EntryLevel> levels = {});

// Why the setup of a stream's channel that plays the whole stream from memory differs from the stream's `samples`
// samples, with a loop from `loop_start` where `loop` is set. The samples count from the data's first word: 4 a word in
// PCM8, 2 in PCM16 and 8 in IMA-ADPCM, the header's word included. The setup must repeat its loop exactly when `loop`
// is set, its data must end at `samples`, and a loop must start at `loop_start`. Nothing when they agree.
std::optional<std::string> SetupLoopError(const ChannelSetup& setup, uint32_t samples, uint32_t loop_start, bool loop);

// The card reads of a stream's file in the run of its mini. The stream player fills its buffers from the file before
// the stream's channels start, and refills them from it after the start.
class StreamFileReads
{
public:
    // The file's bytes in the image: from `start` up to `end`.
    StreamFileReads(uint32_t start, uint32_t end);

    // Records a card read of `bytes` bytes at `address`, before or after the start.
    void Add(uint32_t address, uint32_t bytes, bool after_start);

    // Whether a read after the start reached a byte of the file that no read before the start reached, or the reads
    // before the start reached every byte of the file.
    bool Refilled() const;

private:
    uint32_t start_ = 0;
    uint32_t end_ = 0;
    std::map<uint32_t, uint32_t> before_; // the bytes read before the start: the first of each run, and its end
    bool refilled_ = false;
};

// A stream file that a stream mini plays: the file of a stream, or a segment of a chain.
struct StreamSegment
{
    uint32_t file_start = 0; // the file's bytes in the image: from file_start up to file_end
    uint32_t file_end = 0;
    std::vector<std::vector<uint8_t>> heads; // the heads of the file's channels (ReadCommands)
    std::vector<uint32_t> head_offsets;      // the samples before each head of `heads`, from the file's start; empty: 0
    uint32_t samples = 0;

    // The samples of the buffer for each sample of a head: a head's samples are every `head_step`-th sample of the
    // buffer from the head's place (StreamFill). The offsets, the samples and the rate count the buffer's samples.
    uint32_t head_step = 1;

    std::optional<double> rate; // the rate that a record of the game gives the file (ReadCommands)

    // Whether every sample of every channel is silence (ArchiveStreamSegment), or every entry of the order plays it
    // at a volume of 0 (StreamTarget::levels). Its heads can't be placed: a chain checks no join into it, and the
    // stream's start is the first entry that isn't silent.
    bool silent = false;
};

// The offset of head `head` in `offsets`, as in StreamSegment::head_offsets: 0 for a head with no offset.
inline uint32_t HeadOffset(std::span<const uint32_t> offsets, std::size_t head)
{
    return head < offsets.size() ? offsets[head] : 0;
}

// The samples of a chain's order: the samples of the entries before each entry, and of the whole order. `first` is the
// first entry whose segment isn't silent, or 0 where every one is, and `lead` the samples before it.
struct OrderSamples
{
    std::vector<uint64_t> before;
    uint64_t total = 0;
    std::size_t first = 0;
    uint64_t lead = 0;
};

// The samples of `order`, indices of `segments`, from each segment's samples.
OrderSamples SamplesOf(std::span<const StreamSegment> segments, std::span<const uint32_t> order);

// The words at `address` of main memory that a run checks (StreamTarget::list).
struct ListWords
{
    uint32_t address = 0;
    std::vector<uint32_t> words;
};

// The stream that a mini's run waits for, and what its run checks (RunStreamMini). A stream of one file has one segment
// and no order. A chain plays its segments in `order`, where a segment may come more than once, and goes back to the
// entry `loop_entry` of the order after the last entry. `samples`, `loop_start` and `loop` give the stream as it plays:
// a chain's come from its order (SetChain).
struct StreamTarget
{
    std::set<uint32_t> left_out; // the archive's files that a card read after the hook must not reach
    std::vector<StreamSegment> segments;
    std::vector<uint32_t> order; // the indices of `segments` in the order of play; empty for a stream of one file
    std::optional<std::size_t> loop_entry;
    uint32_t channels = 0;
    uint32_t samples = 0;
    uint32_t loop_start = 0;
    bool loop = false;
    bool commands_after_hook = false; // whether the lists of the driver's commands count only after the hook
    bool loop_in_setup = false;       // whether the channel's setup must give the samples and the loop (SetupLoopError)
    bool heads_after_start = false;   // whether the stream player fills the channels' buffers after their start
    bool played_head = false;         // whether the run finds the start and a chain's joins by the heads (PlayedHeads)
    bool channels_open = false;       // whether the stream player keeps its channels open from the hook on
    bool rises_at_start = false;      // whether the game fades the stream's channels in after the start (ChannelStart)

    // For a game that plays lists: the words that the game's list must hold once the stream sounds.
    std::optional<ListWords> list;

    // The hook's address, where the stub replaces the game's code (SdatCode::hook): the run fails when the ARM9 enters
    // it again after the boot's entry.
    std::optional<uint32_t> hook;

    // For a stream player that sets the level of each entry of a chain: the level of the stream's channels while each
    // entry of the order plays, or the one level of a stream of one file. Empty for every target that checks no level
    // by entry (EntryLevels).
    std::vector<ChannelLevel> levels;
};

// The segment that `target` plays first: the first of its order that isn't silent (OrderSamples::first), or its only
// segment. `target` has a segment.
const StreamSegment& FirstSegment(const StreamTarget& target);

// Makes `target` a chain of its segments: `order` gives them in the order of play, and play goes back to the entry
// `loop_entry` of `order` after the last. Sets the stream's samples, loop start and loop from the segments' samples,
// from the first entry that isn't silent (OrderSamples::lead): the stream's start is there.
void SetChain(StreamTarget& target, std::vector<uint32_t> order, std::optional<std::size_t> loop_entry);

// Why a run can't check `target`, or nothing. A target has at least one segment, and a target of several segments has
// an order. The order and its loop name existing entries, and the target's samples, loop start and loop are those that
// SetChain sets. A chain requires the played head. Each segment of a chain has the heads of the stream's channels, and
// every segment that gives a rate gives the same rate: no game is known to chain streams at several rates, and the
// stream player keeps the first stream's timer across a join. Levels (StreamTarget::levels) give one level for each
// entry of the order, or one for a stream of one file, and require the played head. A stream that loops has one level:
// the looping lists of the games known play one stream.
std::optional<std::string> TargetError(const StreamTarget& target);

// The samples of a head (SetHeadsFromSamples).
constexpr std::size_t kStreamHeadSamples = 256;

// The heads of a stream file's channels for StreamSegment, from `channels`, the samples of each channel as the stream
// player writes them to its buffer, in 16-bit PCM. A head is the kStreamHeadSamples samples from the channel's first
// sample that isn't `silence`, the sample that the player writes for silence. It goes in `segment.heads` twice, as the
// file stores it and decoded (the same for a player that writes PCM16), with the samples before it in
// `segment.head_offsets`. A head of the stream's first samples would match the empty buffers that some players start
// with, and a head of silence would match anywhere in a stretch of it. A channel that is silence throughout keeps the
// head of its first samples at offset 0.
void SetHeadsFromSamples(StreamSegment& segment, std::span<const std::vector<int16_t>> channels, int16_t silence);

// The stream's channels whose heads `setup`'s data contains in `memory`, the DS's main memory: the channel of each
// head of `heads`, two for each channel, as in StreamSegment. A head with an offset in `offsets`, of 16-bit samples
// (StreamSegment::head_offsets), must be at that place in the data's loop, which wraps around to the data's start;
// without one, at the data's start. Where a head is longer than the data, the data must equal the head's start. A
// silent start matches several channels.
std::set<uint32_t> HeadChannelsAt(std::span<const uint8_t> memory, const ChannelSetup& setup,
                                  const std::vector<std::vector<uint8_t>>& heads,
                                  std::span<const uint32_t> offsets = {});

// Whether a stream of `target` that started at `start_clock`, in the system's clock, on channels with a timer of
// `timer` ticks a sample, may have ended by `clock`: it has no loop, and its samples have played.
bool StreamMayEnd(const StreamTarget& target, uint64_t start_clock, uint32_t timer, uint64_t clock);

// The heads of a stream that the channels play (StreamTarget::played_head): a player that keeps its channels open
// between streams, such as a player that starts its channels at the boot and raises their level to play a stream, or a
// player whose start command opens them. The stream starts at the first output sample in which a channel plays the
// first sample of a head at a level above 0. No driver command is the start. `heads` and `offsets` are as
// SetHeadsFromSamples gives them. Every channel of the stream must have its head played, and every open channel at a
// level above 0 must play one. The mode doesn't support a stream with a channel that is silence throughout: that
// channel's head of silence can match at any stretch of silence, and the start then fails unless the match falls at the
// stream's start. No stream of Ni no Kuni has such a channel. A channel with no samples has an empty head, which needs
// no play.
class PlayedHeads
{
public:
    // An open hardware channel, as the sound unit plays it in one output sample: its setup, the sample that it plays,
    // and its level in SOUNDxCNT. A candidate is a channel that loops PCM16 from the start of its data at the stream's
    // rate, with its timer running. A channel that waits for its first sample after its start isn't `started`, and its
    // position is 0 meanwhile (ntdlib::ntr::SoundUnit::ChannelPlace).
    struct Open
    {
        uint32_t channel = 0;
        ChannelSetup setup;
        uint32_t position = 0;
        bool started = true;
        ChannelLevel level;
    };

    // `step` is StreamSegment::head_step: a head's samples are every `step`-th sample of a channel's data.
    PlayedHeads(std::vector<std::vector<uint8_t>> heads, std::vector<uint32_t> offsets, uint32_t step = 1);

    // Reads the open channels of one output sample, `open`, at `clock` in the system's clock, with `memory`, the DS's
    // main memory. A channel plays a head when it has started, its level is above 0, its data contains the head (the
    // search wraps around the loop), and it plays the head's first sample: the sample at its position, or one that it
    // passed since the last call. A channel that waits for its first sample counts from the call after the wait: a head
    // found at its position 0 during the wait would place the stream's start up to 3 samples early. Returns whether
    // every channel of the stream with a head has been played.
    bool Add(std::span<const uint8_t> memory, std::span<const Open> open, uint64_t clock);

    // Whether any head has been played.
    bool Any() const;

    // Keeps `commands`, the driver's commands of a list, once a head has been played: they count after the start
    // (ReadCommandsAfterStart). Before that, it ignores them.
    void Hold(std::span<const ntdlib::ntr::snd::Command> commands);

    // The commands that Hold has kept.
    std::span<const ntdlib::ntr::snd::Command> Held() const;

    // The start, once Add has returned true, with `open` the channels of that output sample. The stream's channels are
    // the open channels that have played a head. They must still be open, play at least as many buffers as the stream
    // has channels with heads (a mono stream may play on two), at one timer and one level, and every head must give the
    // same start, within one sample, after its offset. Every other open channel must be at volume 0. Fills `start`
    // (started, hardware, the timer, the rate, the level and the others) and returns the start's clock, or the reason
    // that the start fails.
    std::variant<uint64_t, std::string> Start(std::span<const Open> open, ChannelStart& start) const;

private:
    // A head that a channel has played: the stream's channel of the head, and the stream's start that it gives.
    struct Play
    {
        uint32_t stream_channel = 0;
        uint64_t start_clock = 0;
    };

    std::vector<std::vector<uint8_t>> heads_;
    std::vector<uint32_t> offsets_;
    uint32_t step_ = 1;
    std::map<uint32_t, uint32_t> positions_;                 // each open channel's position at the last call
    uint64_t last_clock_ = 0;                                // the clock of the last call
    std::map<std::pair<uint32_t, std::size_t>, Play> plays_; // by hardware channel and head
    std::vector<ntdlib::ntr::snd::Command> held_;
};

// The system clocks of an output sample of the sound unit (ntdlib/ntr/sound.h): the step of a run from the hook until
// the stream's channels sound, and in the window around a join, and the tolerance of a join's place (ChainJoins).
constexpr uint64_t kSampleStep = 1024;

// The window around a join of a chain in which a run steps by output sample: from this long before the join's place to
// this long after it. A run of a whole chain then steps by output sample only near its joins.
constexpr double kJoinWindowMs = 50.0;

// The joins of a chain (StreamTarget::order) after the stream's start. Each entry of the order after the first, and the
// loop's entry after the last, must play its segment's heads on the stream's channels where the samples of the entries
// before it place them, within one output sample of the sound unit. A join is looked for only from kJoinWindowMs before
// its place to kJoinWindowMs after it: a join outside the window fails as not played, with no measured offset. A step
// of the run (kRunStep) that goes past a window's start still lands well before the place: the window is longer.
class ChainJoins
{
public:
    // The joins of `target`, a chain, for a stream that `start` started at `start_clock` in the system's clock.
    ChainJoins(const StreamTarget& target, const ChannelStart& start, uint64_t start_clock);

    // The clock up to which a run must go to see every join: past the window of the last.
    uint64_t End() const;

    // The clock at which the window of the next join opens, or nothing once every join has played.
    std::optional<uint64_t> WindowStart() const;

    // Reads the open channels of one output sample, `open`, at `clock`, with `memory`, the DS's main memory, for the
    // next join (PlayedHeads). Returns why the join fails: its heads play elsewhere or on other channels, its start
    // fails (PlayedHeads::Start), or its window closes before every head has played.
    std::optional<std::string> Add(std::span<const uint8_t> memory, std::span<const PlayedHeads::Open> open,
                                   uint64_t clock);

private:
    // A join: the entry of the order, its segment, the samples of the stream before it, and its window.
    struct Join
    {
        std::size_t entry = 0;
        uint32_t segment = 0;
        uint64_t before = 0;
        uint64_t window_start = 0;
        uint64_t window_end = 0;
    };

    std::vector<StreamSegment> segments_;
    std::set<uint32_t> hardware_;
    uint64_t sample_clocks_ = 0;
    uint64_t start_clock_ = 0;
    std::vector<Join> joins_;
    std::size_t next_ = 0;
    std::optional<PlayedHeads> played_;
};

// The time after the end of an entry's samples in which the stream's channels may still have the entry's level: the
// stream player's update sends the level that the fill stored in the frame after the fill, and the driver applies the
// command list in the frame after that. Two frames of the screen.
constexpr uint64_t kLevelLateClocks = 2 * ntdlib::ntr::kFrameCycles;

// The levels that a stream's channels may have at a clock, from the levels of its entries (StreamTarget::levels). The
// stream player sets the level of an entry when it fills the entry's first sample into the channel's buffer, and a
// fill writes a sample at most one loop of the buffer before the sample plays. An entry's level therefore fits from
// one loop of the buffer before its first sample plays (the setup's bytes at its timer) to kLevelLateClocks after its
// last. The entries' places come from the stream's start and the samples before each, as ChainJoins places them, the
// silent entries before the start included. After the last entry of a chain without a loop, its level holds until the
// stream player stops the channels. A stream that loops has one level (TargetError).
class EntryLevels
{
public:
    // The levels of `target` for a stream that `start` started at `start_clock` in the system's clock. The buffer's
    // loop comes from the setup of the first of the stream's channels.
    EntryLevels(const StreamTarget& target, const ChannelStart& start, uint64_t start_clock);

    // The entries whose level fits at `clock`, each with its level, in the order of play. Empty for a target without
    // levels.
    std::vector<EntryLevel> At(uint64_t clock) const;

private:
    // An entry, its level and the clocks of its samples: from its first sample's play up to its last's end.
    struct Span
    {
        std::size_t entry = 0;
        ChannelLevel level;
        int64_t begin = 0;
        int64_t end = 0;
    };

    std::vector<Span> spans_;
    int64_t early_ = 0;
};

// Why `level`, a level of the stream's channels, is none of `levels` (EntryLevels::At), or nothing. Only the volume's 7
// bits and the divider's 2 bits count.
std::optional<std::string> LevelError(std::span<const EntryLevel> levels, ChannelLevel level);

// How a game's stream player writes a stream to its buffers, where it differs from the SDK's player: the samples of the
// buffer for each sample of the stream (StreamSegment::head_step). A step above 1 writes other samples before each of
// the stream's, and the channels play at the timer of ntdlib's inis::ChannelTimer with `bugs`, the known bugs that the
// set plays: about `step` times the stream's rate, and exactly that with the fix of inis::kStreamTimerRemainder.
struct StreamFill
{
    uint32_t step = 1;
    xsflib::KnownBugs bugs;
};

// The segment of the stream file `file` of `archive`, the sound archive of `rom` in its file `archive_file`, parsed as
// `stream`: the file's bytes in the image, the stream's samples and the heads of its channels. The heads come from the
// channels as the SDK's stream player writes them to its buffer, in 16-bit PCM. With `played_head`
// (StreamTarget::played_head), they are those of SetHeadsFromSamples, and the segment gives the stream's rate.
// Otherwise they are each channel's first block, as the file stores it and decoded, and the segment gives no rate. A
// `fill` with a step above 1 writes `step` samples to the buffer for each sample of the stream, the stream's sample
// last: the samples, the rate and the heads' offsets then count the buffer's samples. Throws std::logic_error for such
// a fill without `played_head`.
StreamSegment ArchiveStreamSegment(const ntdlib::ntr::Rom& rom, uint32_t archive_file,
                                   const ntdlib::sdat::Archive& archive, uint32_t file,
                                   const ntdlib::sdat::Stream& stream, bool played_head, StreamFill fill = {});

// The target of `stream` of the sound archive in `rom`, the image's file `archive_file`: the heads of the stream's
// first blocks (ArchiveStreamSegment), the stream file's bytes in the image, and the stream's samples and loop. The
// files of `reserved` (CutArchive) other than the stream's are left out: the files of the set's other streams contain
// zeros in the image.
StreamTarget ArchiveStreamTarget(const ntdlib::ntr::Rom& rom, uint32_t archive_file, uint32_t stream,
                                 const std::set<uint32_t>& reserved);

// Boots `image`, a set's image with a stream's mini and library in place, with `backup` in its card, until the channels
// of `target` start, for at most `seconds`, and for a chain the time of the silent entries before its first sound
// (OrderSamples::lead) too. Then it plays on for kMiniPlaySeconds (rip/sdat_set.h). The run fails:
// - when no list of the driver's commands sets up a channel for each of the stream's channels and starts them, or when
//   the sound unit doesn't play them in time (ReadCommands);
// - when a channel that the list sets up doesn't play the stream: its data in main memory must start with a head of
//   its channel. Where the head is longer than the data that the channel plays, the data must equal the head's start.
//   Where the target sets `heads_after_start`, the data must contain a head at some step of the run after the
//   start, at the place of the head's offset in the loop (the stream's first sample at the data's start), and the
//   heads of every one of the stream's channels must appear;
// - when the target gives a rate, and the channel's timer gives another (ReadCommands);
// - when the channels' timers differ;
// - when the target sets `loop_in_setup`, and the setup of a channel gives other samples or another loop than the
//   target's (SetupLoopError);
// - when the target can't be checked (TargetError);
// - where the target sets `played_head`: when no open channel plays a head, or when the start fails (PlayedHeads). The
//   lists of the driver's commands from the boot give the setups, and those from the first played head on count after
//   the start. Where the target also sets `channels_open`, the run fails when fewer channels are open at the hook than
//   the stream has, and a volume of 0 or a stop of a stream without a loop passes from the end of its samples on;
// - for a chain, on the boot with no backup memory: when a join fails (ChainJoins). The run then goes on past the
//   last join. The boots with a backup memory check the start alone: they exist to catch a
//   start that depends on the save, and no known game's chain depends on it after the start;
// - when a command after the start changes what the stream plays (ReadCommandsAfterStart);
// - for a target with levels (StreamTarget::levels), on every boot: when a step of the run after the start, until the
//   stream may end, finds a level of the stream's channels in SOUNDxCNT that none of the entries that fit then gives
//   (EntryLevels). A command between two steps meets the same levels in ReadCommandsAfterStart;
// - when nothing refills the buffers from the stream's file by the run's end (StreamFileReads). For a chain, that is
//   the first segment's file. On the boot with no backup memory, each join shows that the later segments play;
// - for a game that plays lists (StreamTarget::list), when the game's list doesn't hold the song's streams once the
//   stream sounds (ListError), and when the ARM9 enters the hook (StreamTarget::hook) a second time;
// - when a card read after `hook_clock`, the clock of the hook (HookState) on the boot with `backup`, reaches none of
//   the image's files and none of the archive's, or a file of the target's `left_out`. The sound archive is the
//   image's file `archive_file`.
StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, uint32_t archive_file,
                        const StreamTarget& target, double seconds, const ntdlib::ntr::BackupMemory& backup = {});

// Why the words at `list.address` of `memory`, the DS's main memory, aren't `list.words`, or nothing.
std::optional<std::string> ListError(std::span<const uint8_t> memory, const ListWords& list);

// The check of the card's reads in a stream mini's run: it installs the machine's `on_card_read`, and calls `fail` with
// the reason when a read reaches what the set doesn't keep.
using CardReadCheck = std::function<void(ntdlib::ntr::Machine& machine, const std::function<void(std::string)>& fail)>;

// RunStreamMini for a set without a sound archive of the SDK, such as a set of a game on DSE: `check` installs the
// check of the card's reads in place of the archive's.
StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, const StreamTarget& target, double seconds,
                        const ntdlib::ntr::BackupMemory& backup, const CardReadCheck& check);

// The check of the card's reads of a set without a sound archive: from `hook_clock` on, each read must reach one of
// `kept`, the ranges that the set keeps (KeptRanges).
CardReadCheck KeptReadsCheck(std::vector<std::pair<uint32_t, uint32_t>> kept, uint64_t hook_clock);

// What the runs of a stream mini give (RunStreamMiniOnBoots): why the mini fails, the time of its start from the boot,
// the level of its channels and, for a mini that passes, the timing of its stream. The start and the level come from
// the boot with no backup memory.
struct StreamMiniResult
{
    std::optional<std::string> error;
    double start_ms = 0;
    std::optional<ChannelLevel> level;
    std::optional<xsflib::rip::Timing> timing;
};

// Runs the stream mini `image` of a set without a sound archive on each of `boots`, in their order: RunStreamMini with
// the check of KeptReadsCheck over `kept`. The mini fails the check over the boots (BootsError of StreamChecks), and a
// target that `rises_at_start` also fails when its channels end the run on the first boot without a level above 0.
// A mini that passes gets the timing of its stream (StreamTiming) at the rate of the first run, with the first sounds
// from the render of 2sf's player (TimeFromPlayer). Prints the render's report about the mini `label`.
StreamMiniResult RunStreamMiniOnBoots(std::vector<uint8_t> image, std::span<const SetBoot> boots,
                                      const StreamTarget& target,
                                      const std::vector<std::pair<uint32_t, uint32_t>>& kept,
                                      const std::string& label);

// RunStreamMini with the target of `stream` of the set's sound archive (ArchiveStreamTarget).
StreamRun RunStreamMini(std::span<const uint8_t> image, uint64_t hook_clock, uint32_t archive_file, uint32_t stream,
                        const std::set<uint32_t>& reserved, double seconds,
                        const ntdlib::ntr::BackupMemory& backup = {});

// The timing of a stream of `samples` samples that plays at `rate` Hz from its start: a stream with a loop from
// `loop_start` plays its intro and xsflib::rip::kLengthLoops passes of its loop, then fades. Any other stream gets the
// end of its samples.
xsflib::rip::Timing StreamTiming(uint32_t samples, uint32_t loop_start, bool loop, double rate);

// The checks of a stream mini's runs, `runs`, one on each boot in the order of BootBackups, for BootsError. A run with
// a backup memory also fails when the stream's channels play at another rate than on the boot with none. The length
// comes from the boot with none.
std::vector<BootRun> StreamChecks(std::span<const StreamRun> runs);

} // namespace twosf::rip
