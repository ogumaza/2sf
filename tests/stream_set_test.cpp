// SPDX-License-Identifier: MIT

// Tests the streams' parts of a set (rip/stream_set.h): the search for the start of a stream on a binary that the ARM
// assembler writes, the labels, the files and the rule for sound of an archive's streams, the first stream of each
// record (rip/sdat_set.h), the start of a stream's channels with and without a rate and with buffers that the player
// fills after the start, the rule for the lists after a stream's start, the start of a stream whose player keeps its
// channels open (the played head), the run of a stream's mini with a backup memory, with a list after the start and
// with a played head, the checks of a stream mini's runs, and a stream's timing.

#include "rip/stream_set.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ntdlib/arm/assembler.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/length_model.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/main_memory.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/snd/driver.h"
#include "ntdlib/ntr/sound.h"
#include "ntdlib/sdat/decode.h"
#include "ntdlib/sdat/files.h"
#include "ntdlib/sdat/formats.h"
#include "ntdlib/sdat/layout.h"
#include "xsflib/bytes.h"
#include "xsflib/rip/length.h"
#include "xsflib/testing/check.h"

#include "backup_image.h"
#include "rip/boots.h"
#include "rip/sdat_set.h"

namespace
{

namespace arm = ntdlib::arm;
namespace sdat = ntdlib::sdat;

using xsflib::testing::Check;

constexpr uint32_t kBase = 0x02000000;

// Registers as the bits of a push or a pop.
constexpr uint16_t kR4 = 1u << 4;
constexpr uint16_t kR5 = 1u << 5;
constexpr uint16_t kR6 = 1u << 6;
constexpr uint16_t kLr = 1u << 14;
constexpr uint16_t kPc = 1u << 15;

// A binary of the shapes of the SDK's routines, and of routines that are almost the same. `starts` gets the starts of
// a stream in it.
ntdlib::ntr::LoadedCode StreamBinary(std::vector<uint32_t>& starts)
{
    arm::ArmAssembler a(kBase);
    const int get_info = a.NewLabel();
    const int player_prepare = a.NewLabel();
    const int start_prepared = a.NewLabel();
    const int prepare = a.NewLabel();
    const int wrong_prepare = a.NewLabel();

    // The callees: each returns at once.
    for (const int label : {get_info, player_prepare, start_prepared})
    {
        a.Bind(label);
        a.Push(kR4 | kLr);
        a.Pop(kR4 | kPc);
    }

    // The prepare: the record of the stream, its priority and player, then the player's prepare with the handle.
    // `field` is the offset of the priority.
    const auto write_prepare = [&](int label, int field)
    {
        a.Bind(label);
        a.Push(kR4 | kR5 | kR6 | kLr);
        a.MovRegister(5, 1);
        a.MovRegister(6, 0);
        a.MovRegister(0, 5);
        a.MovRegister(4, 2);
        a.Bl(get_info);
        a.MovRegister(1, 0);
        a.Ldrb(2, 1, 6);
        a.Ldrb(3, 1, field);
        a.MovRegister(0, 6);
        a.Bl(player_prepare);
        a.Pop(kR4 | kR5 | kR6 | kPc);
    };
    write_prepare(prepare, 5);
    write_prepare(wrong_prepare, 4);

    // A start: the prepare with the three arguments, then the start of the prepared stream with the handle.
    const auto write_start = [&](int callee, bool handle_again)
    {
        starts.push_back(a.Here());
        a.Push(kR4 | kLr);
        a.MovRegister(4, 0);
        a.Bl(callee);
        if (handle_again)
        {
            a.MovRegister(0, 4);
        }
        a.Bl(start_prepared);
        a.Mov(0, 1);
        a.Pop(kR4 | kPc);
    };
    write_start(prepare, true);
    write_start(wrong_prepare, true);
    write_start(get_info, true);
    write_start(prepare, false);

    return {.address = kBase, .bytes = a.Finish()};
}

// The start whose prepare reads the record's priority and player, and passes the handle on. Not a start whose prepare
// reads another field, whose first call isn't a prepare, or whose second call doesn't take the handle.
void TestStreamStarts()
{
    std::vector<uint32_t> starts;
    const ntdlib::ntr::LoadedCode binary = StreamBinary(starts);

    const std::vector<uint32_t> found = twosf::rip::FindStreamStarts(binary);

    Check(found == std::vector<uint32_t>{starts[0]}, "the one start of a stream");
}

// The same shapes in Thumb code, in the form of Pokémon Black 2's SDK: the callees, the prepare that reads the priority
// (a byte at 5) and the player (a byte at 6), and the start. `start` gets the start's address, with bit 0 set.
ntdlib::ntr::LoadedCode ThumbStreamBinary(uint32_t& start)
{
    constexpr uint32_t kGetInfo = 0x00;
    constexpr uint32_t kPlayerPrepare = 0x04;
    constexpr uint32_t kStartPrepared = 0x08;
    constexpr uint32_t kPrepare = 0x0C;
    constexpr uint32_t kStart = 0x30;
    std::vector<uint16_t> code(0x48 / 2, 0);
    const auto put = [&code](uint32_t at, std::initializer_list<uint16_t> halfwords)
    {
        for (const uint16_t halfword : halfwords)
        {
            code[at / 2] = halfword;
            at += 2;
        }
    };
    // bl from `at` to `to`: the high half of the offset, then the low.
    const auto bl = [&put](uint32_t at, uint32_t to)
    {
        const uint32_t offset = to - (at + 4);
        put(at, {static_cast<uint16_t>(0xF000 | ((offset >> 12) & 0x7FF)),
                 static_cast<uint16_t>(0xF800 | ((offset >> 1) & 0x7FF))});
    };
    for (const uint32_t callee : {kGetInfo, kPlayerPrepare, kStartPrepared})
    {
        put(callee, {0xB510, 0xBD10}); // push {r4, lr}, pop {r4, pc}
    }

    // push {r4, r5, r6, lr}, adds r5, r1, #0, adds r6, r0, #0, adds r0, r5, #0, adds r4, r2, #0
    put(kPrepare, {0xB570, 0x1C0D, 0x1C06, 0x1C28, 0x1C14});
    bl(kPrepare + 0x0A, kGetInfo);
    // adds r1, r0, #0, ldrb r2, [r1, #6], ldrb r3, [r1, #5], adds r0, r6, #0
    put(kPrepare + 0x0E, {0x1C01, 0x798A, 0x794B, 0x1C30});
    bl(kPrepare + 0x16, kPlayerPrepare);
    put(kPrepare + 0x1A, {0xBD70}); // pop {r4, r5, r6, pc}

    put(kStart, {0xB510, 0x1C04}); // push {r4, lr}, adds r4, r0, #0
    bl(kStart + 0x04, kPrepare);
    put(kStart + 0x08, {0x1C20}); // adds r0, r4, #0
    bl(kStart + 0x0A, kStartPrepared);
    put(kStart + 0x0E, {0x2001, 0xBD10}); // movs r0, #1, pop {r4, pc}

    start = (kBase + kStart) | 1;
    std::vector<uint8_t> bytes;
    for (const uint16_t halfword : code)
    {
        bytes.push_back(static_cast<uint8_t>(halfword));
        bytes.push_back(static_cast<uint8_t>(halfword >> 8));
    }

    return {.address = kBase, .bytes = std::move(bytes)};
}

// The search reads Thumb code too.
void TestThumbStreamStart()
{
    uint32_t start = 0;
    const ntdlib::ntr::LoadedCode binary = ThumbStreamBinary(start);

    Check(twosf::rip::FindStreamStarts(binary) == std::vector<uint32_t>{start}, "the start of a stream in Thumb code");
}

// A stream file of one channel at 32,728 Hz: a sine, or silence.
std::vector<uint8_t> StreamOf(bool audible)
{
    std::vector<int16_t> samples(4096, 0);
    for (std::size_t i = 0; i < samples.size() && audible; i++)
    {
        samples[i] = static_cast<int16_t>(8000.0 * std::sin(0.05 * static_cast<double>(i)));
    }

    return sdat::EncodeStream(std::vector<std::vector<int16_t>>{samples}, 32728, sdat::WaveEncoding::kImaAdpcm,
                              std::nullopt);
}

// Streams 0 and 1 play a sine, stream 2 silence, stream 3 the sine at volume 0, stream 4 a file past the FAT, and
// stream 5 has no record. Stream 1 has a name.
sdat::Archive StreamArchive(std::vector<uint8_t>& bytes)
{
    sdat::ArchiveModel model;
    model.file_alignment = 4;
    model.files = {StreamOf(true), StreamOf(false)};
    model.streams = {sdat::StreamInfo{.file_id = 0, .volume = 100}, sdat::StreamInfo{.file_id = 0, .volume = 100},
                     sdat::StreamInfo{.file_id = 1, .volume = 100}, sdat::StreamInfo{.file_id = 0, .volume = 0},
                     sdat::StreamInfo{.file_id = 7, .volume = 100}, std::nullopt};
    sdat::Symbols symbols;
    symbols.names[7] = {std::nullopt, "STRM_BGM_TITLE", std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    model.symbols = symbols;
    bytes = sdat::BuildArchive(model);

    return sdat::Archive::Parse(bytes);
}

void TestStreams()
{
    std::vector<uint8_t> bytes;
    const sdat::Archive archive = StreamArchive(bytes);

    Check(twosf::rip::StreamLabel(archive, 0) == "STRM_0" && twosf::rip::StreamLabel(archive, 1) == "STRM_BGM_TITLE",
          "a stream's name, or its number");
    Check(twosf::rip::StreamFile(archive, 1) == 0u && twosf::rip::StreamFile(archive, 2) == 1u, "the stream's file");
    Check(!twosf::rip::StreamFile(archive, 4) && !twosf::rip::StreamFile(archive, 5) &&
              !twosf::rip::StreamFile(archive, 6),
          "no file past the FAT, without a record, or past the table");
    Check(ntdlib::sdat::StreamAudible(archive, 0), "a sine makes a sound");
    Check(!ntdlib::sdat::StreamAudible(archive, 2), "silence makes none");
    Check(!ntdlib::sdat::StreamAudible(archive, 3), "nor does a volume of 0");
    Check(!ntdlib::sdat::StreamAudible(archive, 4), "nor does a stream without a file");
}

// Stream 1 has stream 0's record under another name, and stream 8 has stream 2's. Streams 2 to 6 each differ from
// stream 0 in one field: the volume, the player priority, the player, the flags and the reserved bytes. Stream 7 has no
// record, and stream 9 another file. A game in the table of games starts its streams with the SDK's start too. Its
// streams share records the same way. Where the table gives the calls of the game's stream manager, the game's routines
// start each stream, and every stream maps to itself.
void TestStreamRecords()
{
    const sdat::StreamInfo base{.file_id = 0, .volume = 90, .player_priority = 64, .player = 0, .flags = 0};
    sdat::ArchiveModel model;
    model.file_alignment = 4;
    model.files = {StreamOf(true), StreamOf(true)};
    model.streams = std::vector<std::optional<sdat::StreamInfo>>(10, base);
    model.streams[2]->volume = 127;
    model.streams[3]->player_priority = 32;
    model.streams[4]->player = 1;
    model.streams[5]->flags = 1;
    model.streams[6]->reserved = {1, 2, 3, 4};
    model.streams[7].reset();
    model.streams[8]->volume = 127;
    model.streams[9]->file_id = 1;
    sdat::Symbols symbols;
    symbols.names[7].resize(model.streams.size());
    symbols.names[7][1] = "STRM_A";
    model.symbols = symbols;
    const std::vector<uint8_t> bytes = sdat::BuildArchive(model);
    const sdat::Archive archive = sdat::Archive::Parse(bytes);
    const std::vector<uint32_t> all = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    const std::vector<uint32_t> reordered = {8, 1, 2, 0};
    const twosf::rip::SdatCode sdk_start;
    twosf::rip::SdatCode game_starts;
    game_starts.game_start = twosf::rip::GameStart{};
    twosf::rip::SdatCode manager_starts;
    manager_starts.game_start = twosf::rip::GameStart{.stream_calls = {{.routine = 0x02007055, .count = 1}}};

    const std::vector<uint32_t> firsts =
        twosf::rip::FirstOfRecord(sdk_start, archive, all, twosf::rip::SoundKind::kStream);
    const std::vector<uint32_t> reordered_firsts =
        twosf::rip::FirstOfRecord(sdk_start, archive, reordered, twosf::rip::SoundKind::kStream);
    const std::vector<uint32_t> game_firsts =
        twosf::rip::FirstOfRecord(game_starts, archive, all, twosf::rip::SoundKind::kStream);
    const std::vector<uint32_t> manager_firsts =
        twosf::rip::FirstOfRecord(manager_starts, archive, all, twosf::rip::SoundKind::kStream);

    Check(firsts == std::vector<uint32_t>{0, 0, 2, 3, 4, 5, 6, 7, 2, 9},
          "a stream with another name plays as the first of its record, and one with other reserved bytes doesn't");
    Check(reordered_firsts == std::vector<uint32_t>{8, 1, 8, 1}, "the first in the set's order");
    Check(game_firsts == firsts, "a game in the table of games shares the records of its streams");
    Check(manager_firsts == all, "each stream of a game whose stream manager starts them maps to itself");
}

// The stream player's refills: a read after the start counts when it reaches bytes of the file that the reads before
// the start didn't. Reads before the start that cover the whole file count too.
void TestStreamFileReads()
{
    constexpr uint32_t kStart = 0x1000;
    constexpr uint32_t kEnd = 0x5000;
    twosf::rip::StreamFileReads refill(kStart, kEnd);
    twosf::rip::StreamFileReads reread(kStart, kEnd);
    twosf::rip::StreamFileReads outside(kStart, kEnd);
    twosf::rip::StreamFileReads whole(kStart, kEnd);
    for (twosf::rip::StreamFileReads* reads : {&refill, &reread, &outside})
    {
        reads->Add(kStart, 0x800, false);
        reads->Add(kStart + 0x2000, 0x800, false);
    }
    whole.Add(kStart - 0x100, 0x2100, false);
    whole.Add(kStart + 0x2000, 0x2000, false);

    refill.Add(kStart + 0x800, 0x800, true);
    reread.Add(kStart + 0x200, 0x400, true);
    reread.Add(kStart + 0x2000, 0x800, true);
    outside.Add(kEnd, 0x800, true);
    outside.Add(kStart - 0x800, 0x800, true);
    whole.Add(kStart, 0x10, true);

    Check(refill.Refilled(), "a read of the block's next bytes after the start");
    Check(!reread.Refilled(), "reads of bytes that the first buffers contain");
    Check(!outside.Refilled(), "reads outside the file");
    Check(whole.Refilled(), "reads before the start that cover the file");
}

// A list that sets up hardware channels 6 and 7 to play `bytes` bytes at 0x02001000 and 0x02002000, with timers of
// 0x200 and `timer7`, then starts both.
ntdlib::ntr::snd::CommandList StartList(uint32_t bytes, uint32_t timer7)
{
    using ntdlib::ntr::snd::CommandId;
    const uint32_t words = bytes / 4;

    return {{.id = CommandId::kSetUpPcmChannel, .args = {6 | 0x200u << 16, 0x02001000, words, 0}},
            {.id = CommandId::kSetUpPcmChannel, .args = {7 | timer7 << 16, 0x02002000, words, 0}},
            {.id = CommandId::kStartTimer, .args = {0xC0, 0, 1, 0}}};
}

// The start of a stream's channels from the driver's commands. The stream is PCM8 with one block for each channel,
// longer than the buffer of 0x800 bytes that each hardware channel plays: the buffers that contain each block's start
// count. A wrong buffer doesn't, a silent start matches either channel, and timers that differ fail.
void TestReadCommands()
{
    constexpr uint32_t kBlock = 0x3000;
    constexpr uint32_t kBuffer = 0x800;
    std::vector<std::vector<uint8_t>> heads;
    for (uint8_t channel = 0; channel < 2; channel++)
    {
        std::vector<uint8_t> block(kBlock);
        for (uint32_t i = 0; i < kBlock; i++)
        {
            block[i] = static_cast<uint8_t>(i * 7 + channel * 50 + 1);
        }
        heads.push_back(block);
        heads.emplace_back(2 * kBlock, uint8_t{0xEE});
    }

    const std::vector<std::vector<uint8_t>> silent_heads = {std::vector<uint8_t>(kBlock), std::vector<uint8_t>(kBlock),
                                                            std::vector<uint8_t>(kBlock), std::vector<uint8_t>(kBlock)};

    std::vector<uint8_t> memory(0x4000);
    std::copy_n(heads[0].begin(), kBuffer, memory.begin() + 0x1000);
    std::copy_n(heads[2].begin(), kBuffer, memory.begin() + 0x2000);
    std::vector<uint8_t> wrong = memory;
    wrong[0x2000 + 0x100] ^= 0xFF;
    const std::vector<uint8_t> silent(0x4000);

    std::vector<std::string> errors;
    const auto fail = [&errors](std::string error)
    {
        errors.push_back(std::move(error));
    };
    twosf::rip::ChannelStart buffers;
    twosf::rip::ChannelStart wrong_buffer;
    twosf::rip::ChannelStart silent_start;
    twosf::rip::ChannelStart other_timer;
    ntdlib::ntr::snd::CommandList with_level = StartList(kBuffer, 0x200);
    with_level.push_back({.id = ntdlib::ntr::snd::CommandId::kChannelVolume, .args = {0xC0, 100, 0, 0}});

    const std::size_t read = twosf::rip::ReadCommands(with_level, memory, heads, 2, buffers, fail);
    const std::size_t read_wrong =
        twosf::rip::ReadCommands(StartList(kBuffer, 0x200), wrong, heads, 2, wrong_buffer, fail);
    twosf::rip::ReadCommands(StartList(kBuffer, 0x200), silent, silent_heads, 2, silent_start, fail);
    const std::size_t errors_before = errors.size();
    twosf::rip::ReadCommands(StartList(kBuffer, 0x100), memory, heads, 2, other_timer, fail);

    Check(buffers.started && buffers.hardware == std::set<uint32_t>{6, 7} && buffers.timer == 0x200 &&
              std::abs(buffers.rate - static_cast<double>(ntdlib::sdat::kTimerClockHz) / 0x200) < 1e-6,
          "buffers that contain the start of each channel's block");
    Check(read == 3, "the read stops after the command that starts the channels");
    Check(!wrong_buffer.started && wrong_buffer.hardware.empty() && read_wrong == 3,
          "a buffer that differs from its block's start, with the whole list read");
    Check(silent_start.started && silent_start.hardware == std::set<uint32_t>{6, 7},
          "a silent start matches either channel");
    Check(errors_before == 0 && errors.size() == 1, "channels with different timers fail");
}

// The start of a stream whose player fills the buffers after the start (ReadCommands with `heads_after_start`): each
// buffer that the start command's channels play counts as one of the stream's channels, and the heads aren't read. A
// stream of one channel that plays its buffer on channels 6 and 7 starts both. Two buffers make two channels, and one
// buffer can't be two.
void TestReadCommandsHeadsAfterStart()
{
    using ntdlib::ntr::snd::CommandId;
    const ntdlib::ntr::snd::CommandList one_buffer = {
        {.id = CommandId::kSetUpPcmChannel, .args = {6 | 0x200u << 16, 0x02001000, 0x100, 0}},
        {.id = CommandId::kSetUpPcmChannel, .args = {7 | 0x200u << 16, 0x02001000, 0x100, 0}},
        {.id = CommandId::kStartTimer, .args = {0xC0, 0, 1, 0}}};
    const std::vector<std::vector<uint8_t>> heads = {std::vector<uint8_t>(0x200, 0x11),
                                                     std::vector<uint8_t>(0x200, 0x11)};
    const std::vector<uint8_t> memory(0x4000);
    const auto fail = [](const std::string&) {};
    const double rate = static_cast<double>(ntdlib::sdat::kTimerClockHz) / 0x200;

    twosf::rip::ChannelStart mono;
    twosf::rip::ChannelStart stereo;
    twosf::rip::ChannelStart too_few;
    twosf::rip::ChannelStart read_heads;
    twosf::rip::ReadCommands(one_buffer, memory, heads, 1, mono, fail, rate, true);
    twosf::rip::ReadCommands(StartList(0x400, 0x200), memory, heads, 2, stereo, fail, rate, true);
    twosf::rip::ReadCommands(one_buffer, memory, heads, 2, too_few, fail, rate, true);
    twosf::rip::ReadCommands(one_buffer, memory, heads, 1, read_heads, fail, rate);
    Check(mono.started && mono.hardware == std::set<uint32_t>{6, 7}, "one buffer on two channels");
    Check(stereo.started && stereo.hardware == std::set<uint32_t>{6, 7}, "two buffers");
    Check(!too_few.started, "one buffer for a stream of two channels");
    Check(!read_heads.started, "without heads_after_start, the empty buffers don't match the heads");
}

// The start of a game stream's channel with a rate (ReadCommands): a setup counts only when its timer gives the rate
// within 1 %. Channel 6 plays the head with a timer of 0x200, 32,728.5 Hz. A rate 0.5 % off finds it. Rates 2 % off
// either way don't, and the whole list is read. A later setup at another rate drops the first.
void TestReadCommandsAtRate()
{
    using ntdlib::ntr::snd::CommandId;
    constexpr double kRate = static_cast<double>(ntdlib::sdat::kTimerClockHz) / 0x200;
    const std::vector<uint8_t> head(0x200, 0x5A);
    const std::vector<std::vector<uint8_t>> heads = {head, head};
    std::vector<uint8_t> memory(0x4000);
    std::copy(head.begin(), head.end(), memory.begin() + 0x1000);
    const ntdlib::ntr::snd::CommandList list = {
        {.id = CommandId::kSetUpPcmChannel, .args = {6 | 0x200u << 16, 0x02001000, 0x80, 0}},
        {.id = CommandId::kStartTimer, .args = {0x40, 0, 1, 0}}};
    const ntdlib::ntr::snd::CommandList reset = {
        {.id = CommandId::kSetUpPcmChannel, .args = {6 | 0x200u << 16, 0x02001000, 0x80, 0}},
        {.id = CommandId::kSetUpPcmChannel, .args = {6 | 0x400u << 16, 0x02001000, 0x80, 0}},
        {.id = CommandId::kStartTimer, .args = {0x40, 0, 1, 0}}};
    std::vector<std::string> errors;
    const auto fail = [&errors](std::string error)
    {
        errors.push_back(std::move(error));
    };
    twosf::rip::ChannelStart near;
    twosf::rip::ChannelStart low;
    twosf::rip::ChannelStart high;
    twosf::rip::ChannelStart later;

    twosf::rip::ReadCommands(list, memory, heads, 1, near, fail, kRate * 1.005);
    const std::size_t read_low = twosf::rip::ReadCommands(list, memory, heads, 1, low, fail, kRate * 0.98);
    twosf::rip::ReadCommands(list, memory, heads, 1, high, fail, kRate * 1.02);
    twosf::rip::ReadCommands(reset, memory, heads, 1, later, fail, kRate);

    Check(near.started && near.hardware == std::set<uint32_t>{6} && std::abs(near.rate - kRate) < 1e-6,
          "a setup within 1 % of the rate");
    Check(!low.started && read_low == 2, "a setup 2 % under the rate, with the whole list read");
    Check(!high.started, "a setup 2 % over the rate");
    Check(!later.started && later.setups.empty(), "a later setup at another rate drops the channel");
    Check(errors.empty(), "no error");
}

// The timing of a stream from its samples and its rate (StreamTiming). A stream with a loop plays its intro and
// kLengthLoops passes of its loop, then fades. A stream without one plays to its end, and so does one whose loop starts
// at its end.
void TestStreamTiming()
{
    const xsflib::rip::Timing looped = twosf::rip::StreamTiming(48000, 16000, true, 16000);
    const xsflib::rip::Timing ends = twosf::rip::StreamTiming(48000, 16000, false, 16000);
    const xsflib::rip::Timing loop_at_end = twosf::rip::StreamTiming(48000, 48000, true, 16000);
    const xsflib::rip::Timing rounded = twosf::rip::StreamTiming(48001, 0, false, 16000);

    Check(looped.loop.has_value() && looped.loop->start_ms == 1000 && looped.loop->length_ms == 2000,
          "the loop's pass");
    Check(looped.length_ms == 1000 + xsflib::rip::kLengthLoops * 2000, "the length of a loop");
    Check(looped.fade_ms == static_cast<long long>(ntdlib::ntr::LengthRules().fade_ms), "the fade of a loop");
    Check(!ends.loop && ends.length_ms == 3000 && ends.fade_ms == 0, "a stream that ends");
    Check(!loop_at_end.loop && loop_at_end.length_ms == 3000, "a loop that starts at the end");
    Check(rounded.length_ms == 3000, "the length rounds to the millisecond");
}

// The setup of a channel that plays a whole stream, as ReadCommands reads it, against the stream's record
// (SetupLoopError): the loop's start and the data's end in words, at 4 samples a word in PCM8, 2 in PCM16 and 8 in
// IMA-ADPCM, and whether the channel repeats its loop.
void TestSetupLoop()
{
    using ntdlib::ntr::snd::CommandId;
    using twosf::rip::SetupLoopError;
    // The setup of channel 6 in `format`: a loop from word 0x10, 0x30 words long, repeated when `repeat` is 1.
    const auto setup = [](uint32_t format, uint32_t repeat)
    {
        const ntdlib::ntr::snd::CommandList list = {
            {.id = CommandId::kSetUpPcmChannel,
             .args = {6 | 0x200u << 16, 0x02001000, 0x30, 0x10 | format << 24 | repeat << 26}}};
        twosf::rip::ChannelStart start;
        twosf::rip::ReadCommands(list, {}, {}, 1, start, [](const std::string&) {});
        return start.setups.at(6);
    };
    const twosf::rip::ChannelSetup pcm8 = setup(0, 1);
    const twosf::rip::ChannelSetup once = setup(0, 2);

    Check(pcm8.format == 0 && pcm8.loops && pcm8.loop_start == 0x10 && pcm8.bytes == 0x100, "the setup's loop");
    Check(!SetupLoopError(pcm8, 0x100, 0x40, true), "PCM8: 4 samples a word");
    Check(!SetupLoopError(setup(1, 1), 0x80, 0x20, true), "PCM16: 2 samples a word");
    Check(!SetupLoopError(setup(2, 1), 0x200, 0x80, true), "IMA-ADPCM: 8 samples a word, the header's word included");
    Check(
        SetupLoopError(pcm8, 0x100, 0x44, true) ==
            "the stream's channel plays 256 samples with a loop from 64, and its record gives 256 with a loop from 68",
        "another loop start");
    Check(SetupLoopError(pcm8, 0x104, 0x40, true).has_value(), "other samples");
    Check(SetupLoopError(pcm8, 0x100, 0x40, false) == "the stream's channel repeats a loop, and its record has none",
          "a record without a loop");
    Check(
        SetupLoopError(once, 0x100, 0x40, true) == "the stream's record has a loop, and its channel doesn't repeat one",
        "a channel that plays once");
    Check(!SetupLoopError(once, 0x100, 0x44, false), "without a loop, only the samples count");
    Check(SetupLoopError(once, 0xFC, 0, false).has_value(), "without a loop, other samples");
    Check(SetupLoopError(setup(3, 1), 0x100, 0x40, true) == "the stream's channel plays neither PCM nor IMA-ADPCM",
          "a PSG setup");
}

// The error of ReadCommandsAfterStart on `lists`, one after another, with the entries' `levels`, after the start of
// hardware channels 6 and 7 at a timer of 0x200, for a stream whose player keeps its channels open where
// `silence_ends`, and whose game fades the channels in where `rising`. Nothing when every list passes.
std::optional<std::string> AfterStartError(const std::vector<ntdlib::ntr::snd::CommandList>& lists,
                                           bool ends_in_run = false,
                                           const std::vector<twosf::rip::EntryLevel>& levels = {},
                                           bool silence_ends = false, bool rising = false)
{
    twosf::rip::ChannelStart start;
    start.started = true;
    start.hardware = {6, 7};
    start.timer = 0x200;
    start.silence_ends = silence_ends;
    start.rising = rising;
    std::optional<std::string> error;
    const auto fail = [&error](std::string message)
    {
        error = error.value_or(std::move(message));
    };

    for (const ntdlib::ntr::snd::CommandList& list : lists)
    {
        twosf::rip::ReadCommandsAfterStart(list, start, ends_in_run, fail, levels);
    }

    return error;
}

// A command of `id` with `args`.
ntdlib::ntr::snd::Command Command(ntdlib::ntr::snd::CommandId id, std::array<uint32_t, 4> args = {})
{
    return {.id = id, .args = args};
}

// The rule of a stream's run after the start, point by point: the starts and setups of the stream's channels (1), their
// stops, unless the stream ends in the run (2), another timer (3), a volume of 0 or a second level (4), the commands of
// a sequence, of a player that plays a sequence or of a track, and the master volume (5). The pans, the alarms, the
// timers of other channels and every command for other channels pass.
void TestReadCommandsAfterStart()
{
    using ntdlib::ntr::snd::CommandId;
    const std::string prefix = "a driver command after the start ";
    const std::string sets_up = prefix + "sets up one of the stream's channels";
    const std::string starts = prefix + "starts one of the stream's channels";
    const std::string stops = prefix + "stops one of the stream's channels";
    const std::string timer = prefix + "sets another timer for one of the stream's channels";
    const std::string silences = prefix + "silences one of the stream's channels";
    const std::string second_level = prefix + "sets a second level for the stream's channels";

    // 1: a start or a setup of one of the stream's channels.
    Check(AfterStartError({{Command(CommandId::kStartTimer, {0x80, 0, 0, 0})}}) == starts, "a start of channel 7");
    Check(
        AfterStartError({{Command(CommandId::kSetUpPcmChannel, {6 | 0x200u << 16, 0x02001000, 0x200, 0})}}) == sets_up,
        "a PCM setup of channel 6");
    Check(AfterStartError({{Command(CommandId::kSetUpPsgChannel, {7, 0, 0, 0})}}) == sets_up,
          "a PSG setup of channel 7");
    Check(AfterStartError({{Command(CommandId::kSetUpNoiseChannel, {6, 0, 0, 0})}}) == sets_up,
          "a noise setup of channel 6");
    Check(!AfterStartError({{Command(CommandId::kStartTimer, {0x01, 0, 0x01, 0}),
                             Command(CommandId::kSetUpPcmChannel, {5 | 0x200u << 16, 0x02001000, 0x200, 0}),
                             Command(CommandId::kSetUpPsgChannel, {8, 0, 0, 0})}}),
          "the alarms' timers and setups of other channels pass");

    // 2: a stop of one of the stream's channels, unless the stream ends in the run.
    Check(AfterStartError({{Command(CommandId::kStopTimer, {0x40, 0, 0, 0})}}) == stops, "a stop of channel 6");
    Check(!AfterStartError({{Command(CommandId::kStopTimer, {0xC0, 0, 0, 0})}}, true),
          "a stop of a stream that ends in the run");
    Check(!AfterStartError({{Command(CommandId::kStopTimer, {0x01, 0, 0x01, 0})}}), "a stop of another channel");

    // 3: another timer for one of the stream's channels.
    Check(AfterStartError({{Command(CommandId::kChannelTimer, {0x80, 0x180, 0, 0})}}) == timer, "another timer");
    Check(!AfterStartError({{Command(CommandId::kChannelTimer, {0xC0, 0x200, 0, 0}),
                             Command(CommandId::kChannelTimer, {0x01, 0x180, 0, 0})}}),
          "the start's timer, and a timer of another channel");

    // 4: a volume of 0, or a second level after the start. The first level and its repeats pass, in later lists too.
    Check(AfterStartError({{Command(CommandId::kChannelVolume, {0x40, 0, 0, 0})}}) == silences, "a volume of 0");
    Check(AfterStartError({{Command(CommandId::kChannelVolume, {0x40, 0x80, 0, 0})}}) == silences,
          "a volume whose 7 bits that the hardware reads are 0");
    Check(!AfterStartError({{Command(CommandId::kChannelVolume, {0xC0, 100, 1, 0})},
                            {Command(CommandId::kChannelVolume, {0x40, 100, 1, 0}),
                             Command(CommandId::kChannelVolume, {0x01, 0, 0, 0})}}),
          "the first level, its repeat, and a volume of 0 on another channel");
    Check(AfterStartError({{Command(CommandId::kChannelVolume, {0xC0, 100, 0, 0})},
                           {Command(CommandId::kChannelVolume, {0xC0, 90, 0, 0})}}) == second_level,
          "a second volume in a later list");
    Check(AfterStartError({{Command(CommandId::kChannelVolume, {0xC0, 100, 0, 0}),
                            Command(CommandId::kChannelVolume, {0x80, 100, 2, 0})}}) == second_level,
          "a second divider");

    // 4, in a fade-in at the start: silence until the first level, then louder levels with the same divider, until a
    // level repeats.
    const auto volume = [](uint32_t value, uint32_t divider)
    {
        return ntdlib::ntr::snd::CommandList{Command(CommandId::kChannelVolume, {0xC0, value, divider, 0})};
    };
    Check(!AfterStartError({volume(0, 0), volume(40, 0), volume(80, 0), volume(127, 0), volume(127, 0)}, false, {},
                           false, true),
          "a fade-in from silence to a level that repeats");
    Check(AfterStartError({volume(40, 0), volume(0, 0)}, false, {}, false, true) == silences,
          "a volume of 0 after the first level of a fade-in");
    Check(AfterStartError({volume(80, 0), volume(40, 0)}, false, {}, false, true) == second_level,
          "a quieter level in a fade-in");
    Check(AfterStartError({volume(40, 0), volume(80, 1)}, false, {}, false, true) == second_level,
          "a louder level at another divider in a fade-in");
    Check(AfterStartError({volume(40, 0), volume(40, 0), volume(80, 0)}, false, {}, false, true) == second_level,
          "a louder level after a repeat ends the fade-in");
    Check(AfterStartError({volume(0, 0), volume(40, 0)}) == silences, "a volume of 0 without a fade-in");

    // 5: the commands of a sequence, a player or a track, and the master volume.
    for (const CommandId id :
         {CommandId::kStartSequence, CommandId::kStopSequence, CommandId::kPrepareSequence,
          CommandId::kStartPreparedSequence, CommandId::kTrackParameter,
          CommandId::kMuteTrack, CommandId::kPlayerLocalVariable, CommandId::kGlobalVariable, CommandId::kMasterVolume})
    {
        const std::optional<std::string> error = AfterStartError({{Command(id)}});
        Check(error && error->starts_with(prefix), "command " + std::to_string(static_cast<uint32_t>(id)) + " fails");
    }

    // 5, a player's parameter: it fails for a player that plays a sequence, and passes for one that plays none.
    const auto parameter_error = [](std::set<int> sequence_players)
    {
        twosf::rip::ChannelStart start;
        start.started = true;
        start.hardware = {6, 7};
        start.sequence_players = std::move(sequence_players);
        std::optional<std::string> error;
        twosf::rip::ReadCommandsAfterStart(
            {{Command(CommandId::kPlayerParameter, {0, ntdlib::ntr::snd::kPlayerFaderOffset, 0xFEE0, 2})}}, start,
            false, [&error](std::string message) { error = std::move(message); });
        return error;
    };
    const std::optional<std::string> fader_error = parameter_error({0});
    Check(fader_error && fader_error->starts_with(prefix), "a fader of a player that plays a sequence");
    Check(!parameter_error({1}), "a fader of a player that plays none");

    // The rest pass.
    Check(
        !AfterStartError(
            {{Command(CommandId::kChannelPan, {0xC0, 64, 0, 0}), Command(CommandId::kSetUpAlarm, {1, 0x100, 0x10, 0}),
              Command(CommandId::kLockChannels, {0xC0, 0, 0, 0}), Command(CommandId::kUnlockChannels, {0xC0, 0, 0, 0}),
              Command(CommandId::kStopUnlockedChannels, {0xFFFF, 0, 0, 0}),
              Command(CommandId::kAllocatableChannels, {0, 0xFFFF, 0, 0}),
              Command(CommandId::kSetSharedWork, {0x02100000, 0, 0, 0}),
              Command(CommandId::kReadDriverInfo, {0x02100000, 0, 0, 0}), Command(CommandId::kInvalidateSequence),
              Command(CommandId::kInvalidateBank), Command(CommandId::kInvalidateWave),
              Command(CommandId::kSurroundDecay), Command(CommandId::kMasterPan, {64, 0, 0, 0}),
              Command(CommandId::kOutputSelector), Command(CommandId::kSetUpCapture),
              Command(CommandId::kPauseSequence), Command(CommandId::kSkipSequence)}}),
        "the pans, the alarms, the locks, the shared work, the master pan and the captures pass");
}

// The level that the start list sets after the start command is the first level. A different level in a later list
// fails, and the same level passes. A volume of 0 there fails. A start list without a level leaves the first later
// level free.
void TestStartListLevel()
{
    using ntdlib::ntr::snd::CommandId;
    const std::vector<std::vector<uint8_t>> heads(4, std::vector<uint8_t>(0x800));
    const std::vector<uint8_t> memory(0x4000);
    const auto error_of = [&heads, &memory](std::optional<uint32_t> start_volume, uint32_t later_volume)
    {
        ntdlib::ntr::snd::CommandList list = StartList(0x800, 0x200);
        if (start_volume)
        {
            list.push_back(Command(CommandId::kChannelVolume, {0xC0, *start_volume, 0, 0}));
        }
        const ntdlib::ntr::snd::CommandList later = {Command(CommandId::kChannelVolume, {0xC0, later_volume, 0, 0})};
        twosf::rip::ChannelStart start;
        std::optional<std::string> error;
        const auto fail = [&error](std::string message)
        {
            error = error.value_or(std::move(message));
        };

        const std::size_t read = twosf::rip::ReadCommands(list, memory, heads, 2, start, fail);
        twosf::rip::ReadCommandsAfterStart(std::span(list).subspan(read), start, false, fail);
        twosf::rip::ReadCommandsAfterStart(later, start, false, fail);

        return error;
    };

    const std::string prefix = "a driver command after the start ";
    Check(error_of(100, 90) == prefix + "sets a second level for the stream's channels",
          "another level after the level of the start list");
    Check(!error_of(100, 100), "the level of the start list again");
    Check(error_of(0, 100) == prefix + "silences one of the stream's channels", "a volume of 0 in the start list");
    Check(!error_of(std::nullopt, 90), "a first level in a later list");
}

// The rule after the start of a stream whose player keeps its channels open (ChannelStart::silence_ends and others):
// a volume of 0 or a stop passes only where the stream may end, and ends it. A level above 0 after that end fails, and
// so does a level above 0 for another open channel of the player. A volume of 0 for another channel passes.
void TestReadCommandsAfterPlayedHead()
{
    using ntdlib::ntr::snd::CommandId;
    const auto error_of = [](const std::vector<std::pair<ntdlib::ntr::snd::Command, bool>>& commands)
    {
        twosf::rip::ChannelStart start;
        start.started = true;
        start.hardware = {10, 11};
        start.timer = 0x200;
        start.level = twosf::rip::ChannelLevel{.volume = 127};
        start.others = {12, 13};
        start.silence_ends = true;
        std::optional<std::string> error;
        const auto fail = [&error](std::string message)
        {
            error = error.value_or(std::move(message));
        };

        for (const auto& [command, may_end] : commands)
        {
            twosf::rip::ReadCommandsAfterStart(std::vector{command}, start, may_end, fail);
        }

        return error;
    };
    const ntdlib::ntr::snd::Command silence = Command(CommandId::kChannelVolume, {0xC00, 0, 0, 0});
    const ntdlib::ntr::snd::Command level = Command(CommandId::kChannelVolume, {0xC00, 127, 0, 0});
    const ntdlib::ntr::snd::Command stop = Command(CommandId::kStopTimer, {0xC00, 0, 0, 0});

    const std::string prefix = "a driver command after the start ";
    Check(error_of({{level, false}, {silence, true}}) == std::nullopt,
          "the start's level, then a volume of 0 at the end");
    Check(error_of({{silence, false}}) == prefix + "silences one of the stream's channels",
          "a volume of 0 before the end");
    Check(error_of({{silence, true}, {level, true}}) ==
              prefix + "sounds one of the stream's channels after the stream's end",
          "a level after a volume of 0 at the end");
    Check(error_of({{stop, true}, {level, true}}) ==
              prefix + "sounds one of the stream's channels after the stream's end",
          "a level after a stop at the end");
    Check(error_of({{Command(CommandId::kChannelVolume, {0xC00, 100, 0, 0}), false}}) ==
              prefix + "sets a second level for the stream's channels",
          "another level than the start's");
    Check(error_of({{Command(CommandId::kChannelVolume, {0x1000, 127, 0, 0}), false}}) ==
              prefix + "sounds another channel of the stream player",
          "a level above 0 for another open channel");
    Check(!error_of({{Command(CommandId::kChannelVolume, {0x3000, 0, 0, 0}), false},
                     {Command(CommandId::kChannelVolume, {0x4000, 127, 0, 0}), false}}),
          "a volume of 0 for the other open channels, and a level for a channel that isn't open");
}

// Sample `sample` of a made ring of `samples` 16-bit samples, wrapping at `samples`: (sample % samples + 1) * 100.
int16_t RingSample(uint32_t sample, uint32_t samples)
{
    return static_cast<int16_t>((sample % samples + 1) * 100);
}

// A ring of `samples` 16-bit samples at `address` in `memory`, main memory: sample i is RingSample(i + shift).
void FillRing(std::vector<uint8_t>& memory, uint32_t address, uint32_t samples, uint32_t shift = 0)
{
    for (uint32_t i = 0; i < samples; i++)
    {
        const auto value = static_cast<uint16_t>(RingSample(i + shift, samples));
        xsflib::StoreLe16(&memory[address - ntdlib::ntr::kMainMemory + 2 * i], value);
    }
}

// The head of FillRing's samples from `first`, `count` of them, wrapping at `samples`.
std::vector<uint8_t> RingHead(uint32_t first, uint32_t count, uint32_t samples)
{
    std::vector<uint8_t> head;
    for (uint32_t i = 0; i < count; i++)
    {
        xsflib::AppendLe16(head, static_cast<uint16_t>(RingSample(first + i, samples)));
    }

    return head;
}

// PlayedHeads: a head counts as played when an open channel at a level above 0 plays its first sample and its data
// contains the head, wrapping around the loop; a sample passed since the last call counts, as far as the clocks
// between the calls reach. Once every channel with a head is played, the start is the earliest start that a head
// gives after its offset. A mono stream may play on two channels with two buffers. The start fails for one buffer
// where the stream has two channels, for two levels, for starts more than a sample apart, and for another open channel
// above volume 0. A channel at volume 0 plays nothing, and so does a channel that waits for its first sample.
void TestPlayedHeads()
{
    using Open = twosf::rip::PlayedHeads::Open;
    constexpr uint32_t kRing = 0x02001000;
    constexpr uint32_t kOtherRing = 0x02002000;
    constexpr uint32_t kSamples = 64;
    constexpr uint32_t kTimer = 0x200;
    constexpr uint64_t kSampleClocks = 2 * kTimer;
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    FillRing(memory, kRing, kSamples);
    FillRing(memory, kOtherRing, kSamples);
    const twosf::rip::ChannelSetup ring = {
        .data = kRing, .bytes = 2 * kSamples, .timer = kTimer, .format = 1, .loops = true};
    twosf::rip::ChannelSetup other_ring = ring;
    other_ring.data = kOtherRing;
    const auto open =
        [](uint32_t channel, const twosf::rip::ChannelSetup& setup, uint32_t position, uint32_t volume = 127)
    {
        return Open{.channel = channel, .setup = setup, .position = position, .level = {.volume = volume}};
    };
    // A stereo stream whose heads start at sample 60 (wrapping) and 10 of the rings, after 60 and 10 samples.
    const std::vector<std::vector<uint8_t>> heads = {RingHead(60, 16, kSamples), RingHead(60, 16, kSamples),
                                                     RingHead(10, 16, kSamples), RingHead(10, 16, kSamples)};
    const std::vector<uint32_t> offsets = {60, 60, 10, 10};

    // The rings contain the stream from its sample 0 at their sample 0. The second channel's head plays at sample 10,
    // at clock 100,000, and the first channel's at sample 60, 50 samples later. Channel 12 stays at volume 0.
    twosf::rip::PlayedHeads played(heads, offsets);
    const std::vector<Open> before = {open(10, ring, 9), open(11, other_ring, 9), open(12, ring, 9, 0)};
    const std::vector<Open> first = {open(10, ring, 10), open(11, other_ring, 10), open(12, ring, 10, 0)};
    const std::vector<Open> second = {open(10, ring, 60), open(11, other_ring, 60), open(12, ring, 60, 0)};
    const bool none = played.Add(memory, before, 100000 - kSampleClocks);
    const bool one = played.Add(memory, first, 100000);
    const bool both = played.Add(memory, second, 100000 + 50 * kSampleClocks);
    twosf::rip::ChannelStart start;
    const std::variant<uint64_t, std::string> result = played.Start(second, start);

    Check(!none && !one && both, "every channel of the stream must be played");
    Check(std::holds_alternative<uint64_t>(result) && std::get<uint64_t>(result) == 100000 - 10 * kSampleClocks,
          "the start: the head's play less its offset");
    Check(start.started && start.hardware == std::set<uint32_t>{10, 11} && start.others == std::set<uint32_t>{12} &&
              start.timer == kTimer && start.level == twosf::rip::ChannelLevel{.volume = 127} && !start.silence_ends,
          "the start's channels, timer, level and others");

    // A sample passed since the last call counts: a mono stream's head at sample 10.
    const std::vector<std::vector<uint8_t>> equal = {RingHead(10, 16, kSamples), RingHead(10, 16, kSamples)};
    twosf::rip::PlayedHeads equal_played(equal, {10, 10});
    equal_played.Add(memory, std::vector{open(10, ring, 8)}, 0);
    Check(equal_played.Add(memory, std::vector{open(10, ring, 11)}, kSampleClocks),
          "a head passed since the last call");

    // A call can come several samples after the last (a burst of the ARM9 runs the machine past a step's end): the
    // samples that the clocks between the calls hold count. A move of the position that the clocks don't hold counts
    // only as far as they reach.
    twosf::rip::PlayedHeads gap_played(equal, {10, 10});
    gap_played.Add(memory, std::vector{open(10, ring, 8)}, 0);
    Check(gap_played.Add(memory, std::vector{open(10, ring, 15)}, 7 * kSampleClocks),
          "a head passed in a call 7 samples after the last");
    twosf::rip::PlayedHeads jump_played(equal, {10, 10});
    jump_played.Add(memory, std::vector{open(10, ring, 8)}, 20 * kSampleClocks);
    Check(!jump_played.Add(memory, std::vector{open(10, ring, 15)}, 21 * kSampleClocks),
          "a move of 7 samples in the clocks of one");

    // A started channel's place is 0 while it waits for its first sample: the head at sample 0 plays once it has
    // started, 3 samples later.
    const std::vector<std::vector<uint8_t>> at_start = {RingHead(0, 16, kSamples), RingHead(0, 16, kSamples)};
    twosf::rip::PlayedHeads waiting(at_start, {0, 0});
    Open wait = open(10, ring, 0);
    wait.started = false;
    const bool during_wait = waiting.Add(memory, std::vector{wait}, 1000);
    const bool after_wait = waiting.Add(memory, std::vector{open(10, ring, 0)}, 1000 + 3 * kSampleClocks);
    twosf::rip::ChannelStart waited;
    const std::variant<uint64_t, std::string> waited_start = waiting.Start(std::vector{open(10, ring, 0)}, waited);
    Check(!during_wait && after_wait && std::holds_alternative<uint64_t>(waited_start) &&
              std::get<uint64_t>(waited_start) == 1000 + 3 * kSampleClocks,
          "a channel that waits for its first sample");

    // The failures. The third ring contains the second ring's samples 10 later: its sample 10 holds the head of the
    // second channel at the stream's sample 10.
    constexpr uint32_t kThirdRing = 0x02003000;
    FillRing(memory, kThirdRing, kSamples, 10);
    twosf::rip::ChannelSetup third_ring = ring;
    third_ring.data = kThirdRing;
    const auto start_error = [&](std::vector<Open> now, const std::vector<std::vector<uint8_t>>& stream_heads,
                                 const std::vector<uint32_t>& stream_offsets)
    {
        twosf::rip::PlayedHeads stream_played(stream_heads, stream_offsets);
        if (!stream_played.Add(memory, now, 100000))
        {
            return std::string("not played");
        }

        twosf::rip::ChannelStart failed;
        const std::variant<uint64_t, std::string> failure = stream_played.Start(now, failed);
        return std::holds_alternative<std::string>(failure) ? std::get<std::string>(failure) : std::string();
    };
    const std::vector<std::vector<uint8_t>> two = {RingHead(10, 16, kSamples), RingHead(10, 16, kSamples),
                                                   RingHead(20, 16, kSamples), RingHead(20, 16, kSamples)};
    const std::vector<uint32_t> at_10 = {10, 10, 10, 10};
    const std::vector<Open> together = {open(10, ring, 10), open(11, third_ring, 10)};
    const std::vector<std::vector<uint8_t>> equal_heads(4, RingHead(10, 16, kSamples));
    Check(start_error(together, two, at_10).empty(), "two channels that start together");
    Check(start_error({open(10, ring, 10), open(11, third_ring, 10), open(12, ring, 0, 1)}, two, at_10) ==
              "another channel of the stream player sounds at the stream's start",
          "another open channel above volume 0");
    Check(start_error({open(10, ring, 10), open(11, ring, 10)}, equal_heads, at_10) ==
              "the stream's channels play 1 buffers, and the stream has 2 channels",
          "one buffer for two channels");
    Check(start_error({open(10, ring, 10), open(11, other_ring, 10)}, equal, {10, 10}).empty(),
          "a mono stream on two channels with two buffers");
    Check(start_error({open(10, ring, 10), open(11, third_ring, 10, 100)}, two, at_10) ==
              "the stream's channels play at different levels",
          "two levels");
    Check(start_error(together, two, {10, 10, 12, 12}) == "the stream's channels start more than a sample apart",
          "starts two samples apart");
    Check(start_error({open(10, ring, 10, 0), open(11, third_ring, 10)}, two, at_10) == "not played",
          "a channel at volume 0 plays nothing");
    Check(start_error({open(10, ring, 10), open(11, third_ring, 11)}, two, at_10) == "not played",
          "a channel past its head's first sample, with no earlier call");
}

// PlayedHeads::Start fails where a channel that played a head has closed, and where the channels play at different
// timers. Hold keeps a list's commands only once a head has been played.
void TestPlayedHeadsCloseAndHold()
{
    using Open = twosf::rip::PlayedHeads::Open;
    using ntdlib::ntr::snd::CommandId;
    constexpr uint32_t kRing = 0x02001000;
    constexpr uint32_t kOtherRing = 0x02002000;
    constexpr uint32_t kSamples = 64;
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    FillRing(memory, kRing, kSamples);
    FillRing(memory, kOtherRing, kSamples, 10);
    const twosf::rip::ChannelSetup ring = {
        .data = kRing, .bytes = 2 * kSamples, .timer = 0x200, .format = 1, .loops = true};
    twosf::rip::ChannelSetup other_ring = ring;
    other_ring.data = kOtherRing;
    twosf::rip::ChannelSetup slower = other_ring;
    slower.timer = 0x400;
    const auto open = [](uint32_t channel, const twosf::rip::ChannelSetup& setup, uint32_t position)
    {
        return Open{.channel = channel, .setup = setup, .position = position, .level = {.volume = 127}};
    };
    const std::vector<std::vector<uint8_t>> heads = {RingHead(10, 16, kSamples), RingHead(10, 16, kSamples),
                                                     RingHead(20, 16, kSamples), RingHead(20, 16, kSamples)};
    const std::vector<uint32_t> offsets = {10, 10, 10, 10};
    const auto start_error = [&](const std::vector<Open>& played, const std::vector<Open>& at_start)
    {
        twosf::rip::PlayedHeads heads_played(heads, offsets);
        heads_played.Add(memory, played, 100000);
        twosf::rip::ChannelStart start;
        const std::variant<uint64_t, std::string> result = heads_played.Start(at_start, start);
        return std::holds_alternative<std::string>(result) ? std::get<std::string>(result) : std::string();
    };
    const std::vector<Open> both = {open(10, ring, 10), open(11, other_ring, 10)};
    const ntdlib::ntr::snd::Command level = {.id = CommandId::kChannelVolume, .args = {0xC00, 127, 0, 0}};
    twosf::rip::PlayedHeads held(heads, offsets);

    held.Hold(std::vector{level});
    const std::size_t before = held.Held().size();
    held.Add(memory, std::vector{open(10, ring, 10)}, 100000);
    held.Hold(std::vector{level, level});

    Check(start_error(both, both).empty(), "both channels open at the start");
    Check(start_error(both, {open(10, ring, 10)}) == "one of the stream's channels closes before the stream's start",
          "a channel that closes");
    Check(start_error({open(10, ring, 10), open(11, slower, 10)}, {open(10, ring, 10), open(11, slower, 10)}) ==
              "the stream's channels play at different rates",
          "two timers");
    Check(before == 0 && held.Held().size() == 2, "Hold keeps the commands from the first played head on");
}

// SetHeadsFromSamples: each head starts at the channel's first sample that isn't the silence, twice, with its offset.
// A channel that is silence throughout keeps its first samples at offset 0, and a short channel gives a short head.
void TestSetHeadsFromSamples()
{
    std::vector<int16_t> late(300, 32);
    late[100] = 500;
    late[101] = -500;
    const std::vector<int16_t> silent(300, 32);
    const std::vector<int16_t> short_channel = {32, 7, 8};
    twosf::rip::StreamSegment segment;

    twosf::rip::SetHeadsFromSamples(segment, std::vector{late, silent, short_channel}, 32);

    std::vector<uint8_t> late_head;
    for (std::size_t i = 100; i < 300; i++)
    {
        xsflib::AppendLe16(late_head, static_cast<uint16_t>(late[i]));
    }
    std::vector<uint8_t> silent_head;
    for (std::size_t i = 0; i < twosf::rip::kStreamHeadSamples; i++)
    {
        xsflib::AppendLe16(silent_head, 32);
    }
    const bool six = segment.heads.size() == 6;
    Check(six && segment.head_offsets == std::vector<uint32_t>{100, 100, 0, 0, 1, 1},
          "two heads for each channel, with their offsets");
    Check(six && segment.heads[0] == late_head && segment.heads[1] == late_head,
          "a head from the first sample that isn't the silence, to the channel's end");
    Check(six && segment.heads[2] == silent_head, "a channel of silence keeps its first samples");
    Check(six && segment.heads[4] == std::vector<uint8_t>{7, 0, 8, 0}, "a short channel");
}

// HeadChannelsAt finds a head at its offset in the data's loop, wrapping around to the data's start, and at the data's
// start without an offset. A head at another place doesn't count.
void TestHeadChannelsAt()
{
    constexpr uint32_t kRing = 0x02001000;
    constexpr uint32_t kSamples = 64;
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    FillRing(memory, kRing, kSamples);
    const twosf::rip::ChannelSetup ring = {
        .data = kRing, .bytes = 2 * kSamples, .timer = 0x200, .format = 1, .loops = true};
    const std::vector<std::vector<uint8_t>> heads = {RingHead(60, 16, kSamples), RingHead(60, 16, kSamples),
                                                     RingHead(0, 16, kSamples), RingHead(0, 16, kSamples)};

    const std::set<uint32_t> wrapped =
        twosf::rip::HeadChannelsAt(memory, ring, heads, std::vector<uint32_t>{124, 124, 0, 0});
    const std::set<uint32_t> no_offsets = twosf::rip::HeadChannelsAt(memory, ring, heads);
    const std::set<uint32_t> elsewhere =
        twosf::rip::HeadChannelsAt(memory, ring, heads, std::vector<uint32_t>{59, 59, 1, 1});

    Check(wrapped == std::set<uint32_t>{0, 1}, "a head at 124 samples, 60 in the loop, wraps around");
    Check(no_offsets == std::set<uint32_t>{1}, "without offsets, only the head at the data's start");
    Check(elsewhere.empty(), "heads at other places");
}

// StreamMayEnd: a stream without a loop may end once its samples have played, at two system clocks a timer tick.
void TestStreamMayEnd()
{
    twosf::rip::StreamTarget target;
    target.samples = 100;
    twosf::rip::StreamTarget looped = target;
    looped.loop = true;

    Check(!twosf::rip::StreamMayEnd(target, 1000, 0x200, 1000 + 100 * 0x400 - 1), "before the samples' end");
    Check(twosf::rip::StreamMayEnd(target, 1000, 0x200, 1000 + 100 * 0x400), "at the samples' end");
    Check(!twosf::rip::StreamMayEnd(looped, 1000, 0x200, 1000000000), "a loop never ends");
}

// An ARM7 binary that turns the sound unit on, starts channel 6 on a looped buffer of 8-bit samples and halts for good.
// With `tone`, the buffer is a square wave and the output changes from the start. Without it, the buffer contains zeros
// and the output stays the same.
std::vector<uint8_t> Channel6Arm7(bool tone)
{
    constexpr uint32_t kLoopedPcm8 = 0x8840007F; // started, looped, 8-bit samples, at the centre, at full volume

    std::vector<uint32_t> buffer;
    for (uint32_t i = 0; i < 4; i++)
    {
        buffer.push_back(tone ? (i % 2 == 0 ? 0x7F7F7F7Fu : 0x80808080u) : 0);
    }

    return twosf::testing::Channel6Arm7(buffer, kLoopedPcm8);
}

// An image with an archive of one stream as a file, `stream` (a silent one by default), whose boot sends the driver the
// start of two channels only with a backup memory. Both channels play the stream's start, the zeros of main memory:
// channel 6 at a timer of 0x200, channel 7 at `timer_7`. The list of the start ends with `start_rest`. When `later` has
// commands, the boot sends them as a second list after the start. When `early` has commands, the boot sends them as a
// list first, then counts down kEarlyCount loops, several steps of the run (rip::kRunStep), before the start. The
// image's ARM7 is `arm7`.
std::vector<uint8_t> StreamStartWithBackupImage(uint32_t timer_7 = 0x100,
                                                std::vector<uint8_t> arm7 = twosf::testing::Halts(),
                                                const std::vector<std::vector<uint32_t>>& later = {},
                                                std::vector<uint8_t> stream = StreamOf(false),
                                                const std::vector<std::vector<uint32_t>>& start_rest = {},
                                                const std::vector<std::vector<uint32_t>>& early = {})
{
    using ntdlib::ntr::snd::CommandId;
    constexpr uint32_t kList = twosf::testing::kArm9Base + 0x400;
    constexpr uint32_t kLaterList = kList + 0x100;
    constexpr uint32_t kEarlyList = kList + 0x200;
    constexpr uint32_t kEarlyCount = 0x200000;
    constexpr uint32_t kData = twosf::testing::kArm9Base + 0x1000;
    constexpr uint32_t kBufferWords = 0x200;
    constexpr int kTimerShift = 16;

    arm::ArmAssembler a(twosf::testing::kArm9Base);
    const int halt = a.NewLabel();
    twosf::testing::EmitBackupCheck(a, halt);
    if (!early.empty())
    {
        twosf::testing::EmitSendLists(a, {kEarlyList});
        const int count = a.NewLabel();
        a.LoadConstant(2, kEarlyCount);
        a.Bind(count);
        a.Sub(2, 2, 1, true);
        a.B(count, arm::Condition::kNe);
    }
    std::vector<uint32_t> lists = {kList};
    if (!later.empty())
    {
        lists.push_back(kLaterList);
    }
    twosf::testing::EmitSendLists(a, lists);
    twosf::testing::EmitHaltForever(a, halt);
    twosf::testing::EndCodeAt(a, kList);

    // Channels 6 and 7 play the data at their timers, and the timer starts both.
    std::vector<std::vector<uint32_t>> start = {
        {static_cast<uint32_t>(CommandId::kSetUpPcmChannel), 6 | 0x200u << kTimerShift, kData, kBufferWords, 0},
        {static_cast<uint32_t>(CommandId::kSetUpPcmChannel), 7 | timer_7 << kTimerShift, kData, kBufferWords, 0},
        {static_cast<uint32_t>(CommandId::kStartTimer), 0xC0, 0, 1, 0}};
    start.insert(start.end(), start_rest.begin(), start_rest.end());
    twosf::testing::EmitList(a, kList, start);
    twosf::testing::PadTo(a, kLaterList);
    twosf::testing::EmitList(a, kLaterList, later);
    twosf::testing::PadTo(a, kEarlyList);
    twosf::testing::EmitList(a, kEarlyList, early);
    twosf::testing::PadTo(a, kData + 4 * kBufferWords);

    sdat::ArchiveModel model;
    model.file_alignment = 4;
    model.files = {std::move(stream)};
    model.streams = {sdat::StreamInfo{.file_id = 0, .volume = 100}};

    return twosf::testing::ImageWithArm9(a.Finish(), {{"sound/sound_data.sdat", sdat::BuildArchive(model)}},
                                         std::move(arm7));
}

// RunStreamMini boots with the backup memory that it's given: the channels start only with one, and their rates then
// differ.
void TestRunStreamMiniWithBackup()
{
    const std::vector<uint8_t> image = StreamStartWithBackupImage();
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const ntdlib::ntr::RomFile* archive = rom.Find("sound/sound_data.sdat");
    if (!Check(archive != nullptr, "the archive's file"))
    {
        return;
    }

    const twosf::rip::StreamRun with =
        twosf::rip::RunStreamMini(image, 0, archive->id, 0, {}, 1.0, twosf::testing::TestBackup());
    const twosf::rip::StreamRun without = twosf::rip::RunStreamMini(image, 0, archive->id, 0, {}, 1.0, {});

    Check(with.error == "the stream's channels play at different rates",
          "the run with a backup memory starts the channels: " + with.error.value_or(""));
    Check(without.error == "the stream's channels don't sound within 1 s of the boot",
          "the run without one doesn't: " + without.error.value_or(""));
}

// The error of a stream mini's run with no stream player that reads the stream's file again.
constexpr std::string_view kNoRefill = "the stream player reads nothing more of the stream's file after the start";

// RunStreamMini reports whether the sound unit's output changes after the channels start (rip::BootsError). The ARM7
// starts channel 6 on a square wave or on zeros. Neither run has a stream player that reads the file again.
void TestRunStreamMiniSounded()
{
    constexpr uint32_t kTimer = 0x200;
    const std::vector<uint8_t> tone = StreamStartWithBackupImage(kTimer, Channel6Arm7(true));
    const std::vector<uint8_t> quiet = StreamStartWithBackupImage(kTimer, Channel6Arm7(false));
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(tone);
    const uint32_t archive = rom.Find("sound/sound_data.sdat")->id;

    const twosf::rip::StreamRun sounds =
        twosf::rip::RunStreamMini(tone, 0, archive, 0, {}, 1.0, twosf::testing::TestBackup());
    const twosf::rip::StreamRun silent =
        twosf::rip::RunStreamMini(quiet, 0, archive, 0, {}, 1.0, twosf::testing::TestBackup());

    Check(sounds.error == kNoRefill && sounds.sounded,
          "the run with a square wave sounds: " + sounds.error.value_or(""));
    Check(silent.error == kNoRefill && !silent.sounded,
          "the run with zeros stays silent: " + silent.error.value_or(""));
}

// RunStreamMini with a target that sets `heads_after_start`: the channels' buffer, the zeros of main memory, must start
// with a head of the stream's channel at some step after the start. Heads of zeros pass that check, and the run then
// fails only for the missing refills. Heads that the buffer never starts with fail it. The ARM7 starts channel 6 on a
// square wave.
void TestRunStreamMiniHeadsAfterStart()
{
    constexpr uint32_t kTimer = 0x200;
    const std::vector<uint8_t> image = StreamStartWithBackupImage(kTimer, Channel6Arm7(true));
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const uint32_t archive = rom.Find("sound/sound_data.sdat")->id;
    const auto run = [&](uint8_t head_byte)
    {
        twosf::rip::StreamTarget target = twosf::rip::ArchiveStreamTarget(rom, archive, 0, {});
        target.heads_after_start = true;
        target.segments.front().heads.assign(2, std::vector<uint8_t>(0x200, head_byte));
        return twosf::rip::RunStreamMini(image, 0, archive, target, 1.0, twosf::testing::TestBackup()).error;
    };

    const std::optional<std::string> filled = run(0);
    const std::optional<std::string> never = run(0x5A);

    Check(filled == kNoRefill,
          "a buffer that starts with the heads: " + filled.value_or(""));
    Check(never == "the stream's channels don't play the stream: their buffers never start with the stream's samples",
          "a buffer that never starts with the heads: " + never.value_or(""));
}

// A stream of `samples` silent samples at 32,728 Hz, with a loop from its start when `loops`.
std::vector<uint8_t> SilentStream(std::size_t samples, bool loops)
{
    const std::vector<int16_t> channel(samples, 0);
    const std::optional<uint32_t> loop_start = loops ? std::optional<uint32_t>(0) : std::nullopt;

    return sdat::EncodeStream(std::vector<std::vector<int16_t>>{channel}, 32728, sdat::WaveEncoding::kImaAdpcm,
                              loop_start);
}

// RunStreamMini reads the commands after the start by ReadCommandsAfterStart, from the start list on. A stop of the
// stream's channels fails a stream with a loop and one that lasts past the run, and passes one that ends in the run. A
// later level other than the one after the start command in the start list fails, and the same level passes. The
// channels play at 32,728.5 Hz: 5 s are 163,642 samples.
void TestRunStreamMiniAfterStart()
{
    using ntdlib::ntr::snd::CommandId;
    constexpr uint32_t kTimer = 0x200;
    const std::vector<std::vector<uint32_t>> silence = {
        {static_cast<uint32_t>(CommandId::kChannelVolume), 0x40, 0, 0, 0}};
    const std::vector<std::vector<uint32_t>> stop = {{static_cast<uint32_t>(CommandId::kStopTimer), 0x40, 0, 0, 0}};
    const std::vector<std::vector<uint32_t>> level = {
        {static_cast<uint32_t>(CommandId::kChannelVolume), 0xC0, 100, 0, 0}};
    const std::vector<std::vector<uint32_t>> lower = {
        {static_cast<uint32_t>(CommandId::kChannelVolume), 0xC0, 90, 0, 0}};
    const auto run = [](const std::vector<uint8_t>& image)
    {
        const uint32_t archive = ntdlib::ntr::Rom::Parse(image).Find("sound/sound_data.sdat")->id;
        return twosf::rip::RunStreamMini(image, 0, archive, 0, {}, 1.0, twosf::testing::TestBackup()).error;
    };
    const std::vector<uint8_t> silenced = StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), silence);
    const std::vector<uint8_t> looped =
        StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), stop, SilentStream(4096, true));
    const std::vector<uint8_t> past_run =
        StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), stop, SilentStream(164000, false));
    const std::vector<uint8_t> in_run =
        StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), stop, SilentStream(163000, false));
    const std::vector<uint8_t> lowered =
        StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), lower, StreamOf(false), level);
    const std::vector<uint8_t> kept =
        StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), level, StreamOf(false), level);

    const std::optional<std::string> silenced_error = run(silenced);
    const std::optional<std::string> looped_error = run(looped);
    const std::optional<std::string> past_run_error = run(past_run);
    const std::optional<std::string> in_run_error = run(in_run);
    const std::optional<std::string> lowered_error = run(lowered);
    const std::optional<std::string> kept_error = run(kept);

    const std::string prefix = "a driver command after the start ";
    Check(silenced_error == prefix + "silences one of the stream's channels",
          "a volume of 0 after the start: " + silenced_error.value_or(""));
    Check(looped_error == prefix + "stops one of the stream's channels",
          "a stop of a stream with a loop: " + looped_error.value_or(""));
    Check(past_run_error == prefix + "stops one of the stream's channels",
          "a stop of a stream that lasts past the run: " + past_run_error.value_or(""));
    Check(in_run_error == "the stream's channels don't sound within 1 s of the boot",
          "a stop of a stream that ends in the run passes: " + in_run_error.value_or(""));
    Check(lowered_error == prefix + "sets a second level for the stream's channels",
          "a later level other than the start list's: " + lowered_error.value_or(""));
    Check(kept_error == "the stream's channels don't sound within 1 s of the boot",
          "the level of the start list again passes: " + kept_error.value_or(""));
}

// Rule 5 of ReadCommandsAfterStart in a run whose commands count only after the hook: a sequence that the boot starts
// before the hook still counts, so a later fader of its player fails. A fader of a player with no sequence passes, and
// the run then fails only because the stream doesn't sound. The hook comes after the early list and before the start.
void TestRunStreamMiniSequenceBeforeHook()
{
    using ntdlib::ntr::snd::CommandId;
    constexpr uint32_t kTimer = 0x200;
    constexpr uint64_t kHookClock = twosf::rip::kRunStep; // the second step of the run: past the early list
    const auto start_sequence = [](uint32_t player)
    {
        return std::vector<std::vector<uint32_t>>{{static_cast<uint32_t>(CommandId::kStartSequence), player, 0, 0, 0}};
    };
    const std::vector<std::vector<uint32_t>> fader = {{static_cast<uint32_t>(CommandId::kPlayerParameter), 0,
                                                       ntdlib::ntr::snd::kPlayerFaderOffset, 0xFEE0, 2}};
    const auto run = [&](const std::vector<std::vector<uint32_t>>& early)
    {
        const std::vector<uint8_t> image =
            StreamStartWithBackupImage(kTimer, twosf::testing::Halts(), fader, StreamOf(false), {}, early);
        const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
        const uint32_t archive = rom.Find("sound/sound_data.sdat")->id;
        twosf::rip::StreamTarget target = twosf::rip::ArchiveStreamTarget(rom, archive, 0, {});
        target.commands_after_hook = true;
        return twosf::rip::RunStreamMini(image, kHookClock, archive, target, 1.0, twosf::testing::TestBackup())
            .error;
    };

    const std::optional<std::string> same_player = run(start_sequence(0));
    const std::optional<std::string> other_player = run(start_sequence(1));

    Check(same_player == "a driver command after the start sets a player's or a track's volume, mute or parameter",
          "a fader of the player of a sequence that starts before the hook: " + same_player.value_or(""));
    Check(other_player == "the stream's channels don't sound within 1 s of the boot",
          "a fader of a player with no sequence: " + other_player.value_or(""));
}

// The format and the repeat of a setup's fourth argument: a loop of 16-bit samples.
constexpr uint32_t kLoopedPcm16 = 1u << 24 | 1u << 26;

// The ticks of a sample of the timer of RingImage's channel, and the system's clocks of a sample.
constexpr uint32_t kRingTimer = 0x1000;
constexpr uint64_t kRingSampleClocks = 2 * kRingTimer;

// The rate of RingImage's channel.
constexpr double kRingRate = static_cast<double>(ntdlib::sdat::kTimerClockHz) / kRingTimer;

// The SOUNDxCNT of an open channel: started, looped, 16-bit samples, at the centre, at full volume.
constexpr uint32_t kOpen = 0xA840007F;

// The check of the card's reads for a run of a made image, which reads no card.
void NoReads(ntdlib::ntr::Machine& /*machine*/, const std::function<void(std::string)>& /*fail*/) {}

// Where RingImage's ARM9 spins when it's asked to.
constexpr uint32_t kRingSpin = twosf::testing::kArm9Base + 0x200;

// An image whose ARM7 starts channel 6 with `control` on `ring`, an even number of 16-bit samples, at a timer of
// kRingTimer ticks, after a count down from `delay` (Channel6Arm7), and whose ARM9 sends the driver's setup of that
// channel at the boot, then halts: the format, the repeat and the loop's start of `setup_format`, with the ring as its
// data. With `spins`, the ARM9 branches to itself at kRingSpin for good in place of the halt. The ARM7 doesn't run the
// driver: the command only gives the setup that the run reads.
std::vector<uint8_t> RingImage(std::span<const int16_t> ring, uint32_t control, uint32_t setup_format = kLoopedPcm16,
                               uint32_t delay = 0, bool spins = false)
{
    using ntdlib::ntr::snd::CommandId;
    constexpr uint32_t kList = twosf::testing::kArm9Base + 0x400;
    constexpr uint32_t kRing = twosf::testing::kArm7Base + 0x100; // Channel6Arm7's buffer
    constexpr int kTimerShift = 16;

    std::vector<uint32_t> words;
    for (std::size_t i = 0; i + 1 < ring.size(); i += 2)
    {
        words.push_back(static_cast<uint16_t>(ring[i]) | uint32_t{static_cast<uint16_t>(ring[i + 1])} << 16);
    }

    arm::ArmAssembler a(twosf::testing::kArm9Base);
    const int halt = a.NewLabel();
    twosf::testing::EmitSendLists(a, {kList});
    if (spins)
    {
        a.B(halt);
        twosf::testing::PadTo(a, kRingSpin);
        a.Bind(halt);
        a.B(halt);
    }
    else
    {
        twosf::testing::EmitHaltForever(a, halt);
    }
    twosf::testing::EndCodeAt(a, kList);
    twosf::testing::EmitList(a, kList,
                             {{static_cast<uint32_t>(CommandId::kSetUpPcmChannel), 6 | kRingTimer << kTimerShift, kRing,
                               static_cast<uint32_t>(words.size()), setup_format}});

    return twosf::testing::ImageWithArm9(a.Finish(), {}, twosf::testing::Channel6Arm7(words, control, delay));
}

// RingImage on a ring of 128 16-bit samples (FillRing's).
std::vector<uint8_t> OpenChannelImage(uint32_t control, uint32_t setup_format = kLoopedPcm16, uint32_t delay = 0)
{
    constexpr uint32_t kSamples = 128;
    std::vector<int16_t> ring;
    for (uint32_t i = 0; i < kSamples; i++)
    {
        ring.push_back(RingSample(i, kSamples));
    }

    return RingImage(ring, control, setup_format, delay);
}

// RunStreamMini with a target that sets `played_head` and `channels_open`: channel 6 stays open on its ring from the
// boot on. A head that the channel plays at a level above 0 starts the stream after the hook, and the run then fails
// only for the missing refills. The start comes from the head's play less its offset: a head at sample 40 and a head at
// sample 0 give the same start, a whole number of passes of the ring apart. The run steps to the hook exactly: with the
// hook four samples before the head's play, the start is the same pass's. A channel at volume 0 plays no head, and a
// stereo stream fails with one open channel. A channel counts as open only where its SOUNDxCNT gives a loop of PCM16
// and its timer runs, and its setup loops from the data's start. Without `channels_open`, a channel that opens after
// the hook, as a start command opens it, starts the stream, and a stereo stream on one channel fails at its start.
void TestRunStreamMiniPlayedHead()
{
    constexpr uint32_t kSilent = 0xA8400000;  // the same at volume 0
    constexpr uint32_t kStopped = 0x2840007F; // the same, not started
    constexpr uint32_t kPcm8 = 0x8840007F;    // started, looped, 8-bit samples
    constexpr uint32_t kOnce = 0xB040007F;    // started, played once, 16-bit samples
    constexpr uint32_t kLate = 0x80000;       // the count down before the channel opens: well past the hook
    constexpr uint64_t kHook = twosf::rip::kRunStep;
    constexpr double kSampleMs = kRingSampleClocks * 1000.0 / ntdlib::ntr::kSystemClockHz;
    constexpr double kPassMs = 128 * kSampleMs;
    const auto run = [](uint32_t control, uint32_t first, uint32_t channels, uint64_t hook = kHook,
                        uint32_t setup_format = kLoopedPcm16, bool channels_open = true, uint32_t delay = 0)
    {
        const std::vector<uint8_t> image = OpenChannelImage(control, setup_format, delay);
        twosf::rip::StreamTarget target;
        target.played_head = true;
        target.channels_open = channels_open;
        target.channels = channels;
        twosf::rip::StreamSegment& segment = target.segments.emplace_back();
        for (uint32_t channel = 0; channel < channels; channel++)
        {
            segment.heads.insert(segment.heads.end(), 2, RingHead(first, 16, 128));
            segment.head_offsets.insert(segment.head_offsets.end(), 2, first);
        }
        return twosf::rip::RunStreamMini(image, hook, target, 1.0, {}, NoReads);
    };

    const twosf::rip::StreamRun at_40 = run(kOpen, 40, 1);
    const twosf::rip::StreamRun at_0 = run(kOpen, 0, 1);
    const auto play_clock =
        static_cast<uint64_t>(at_40.start_ms * ntdlib::ntr::kSystemClockHz / 1000.0) + 40 * kRingSampleClocks;
    const twosf::rip::StreamRun near_hook = run(kOpen, 40, 1, play_clock - 4 * 1024);
    const twosf::rip::StreamRun silent = run(kSilent, 40, 1);
    const twosf::rip::StreamRun stereo = run(kOpen, 40, 2);
    const std::vector<std::pair<std::string, std::optional<std::string>>> closed = {
        {"PCM8", run(kPcm8, 40, 1).error},
        {"a channel that plays once", run(kOnce, 40, 1).error},
        {"a loop from word 4", run(kOpen, 40, 1, kHook, kLoopedPcm16 | 4).error},
        {"a stopped timer", run(kStopped, 40, 1).error}};
    const twosf::rip::StreamRun late_open = run(kOpen, 40, 1, kHook, kLoopedPcm16, true, kLate);
    const twosf::rip::StreamRun late_started = run(kOpen, 40, 1, kHook, kLoopedPcm16, false, kLate);
    const twosf::rip::StreamRun stereo_started = run(kOpen, 40, 2, kHook, kLoopedPcm16, false);

    Check(at_40.error == kNoRefill && at_0.error == kNoRefill,
          "the head plays: " + at_40.error.value_or("") + ", " + at_0.error.value_or(""));
    const double apart = std::fmod(std::abs(at_40.start_ms - at_0.start_ms), kPassMs);
    Check(at_40.start_ms > 0 && (apart <= kSampleMs || kPassMs - apart <= kSampleMs),
          "the same start from either head: " + std::to_string(at_40.start_ms) + " and " +
              std::to_string(at_0.start_ms) + " ms");
    Check(near_hook.error == kNoRefill && std::abs(near_hook.start_ms - at_40.start_ms) <= kSampleMs,
          "a head just after the hook: " + std::to_string(near_hook.start_ms) + " ms, " + near_hook.error.value_or(""));
    Check(silent.error == "no channel of the stream player plays the stream's samples within 1 s of the boot",
          "a channel at volume 0: " + silent.error.value_or(""));
    Check(stereo.error == "the stream player keeps 1 of the stream's 2 channels open at the hook",
          "one open channel for a stereo stream: " + stereo.error.value_or(""));
    for (const auto& [name, error] : closed)
    {
        Check(error == "the stream player keeps 0 of the stream's 1 channels open at the hook",
              name + " isn't open: " + error.value_or(""));
    }
    Check(late_open.error == "the stream player keeps 0 of the stream's 1 channels open at the hook",
          "a channel that opens after the hook, for a player that keeps them open: " + late_open.error.value_or(""));
    Check(late_started.error == kNoRefill && late_started.start_ms > kHook * 1000.0 / ntdlib::ntr::kSystemClockHz,
          "a channel that opens after the hook: " + late_started.error.value_or(""));
    Check(stereo_started.error == "the stream's channels play 1 buffers, and the stream has 2 channels",
          "a stereo stream on one channel, without channels open at the hook: " + stereo_started.error.value_or(""));
}

// Sample `sample` of segment `number` of a made chain.
int16_t ChainSample(uint32_t number, uint32_t sample)
{
    return static_cast<int16_t>((number + 1) * 1000 + sample);
}

// A segment of a made chain: `samples` samples (ChainSample), with the heads of its one channel (SetHeadsFromSamples)
// and `rate`.
twosf::rip::StreamSegment ChainSegment(uint32_t number, uint32_t samples, std::optional<double> rate = std::nullopt)
{
    std::vector<int16_t> channel;
    for (uint32_t i = 0; i < samples; i++)
    {
        channel.push_back(ChainSample(number, i));
    }

    twosf::rip::StreamSegment segment;
    twosf::rip::SetHeadsFromSamples(segment, std::vector<std::vector<int16_t>>{channel}, 0);
    segment.samples = samples;
    segment.rate = rate;

    return segment;
}

// The samples of each segment of the made chains.
constexpr uint32_t kChainSamples = 300;

// The samples of `segments` of ChainSegment in turn, each of `samples`, with `gap` samples of 1 after the first.
std::vector<int16_t> ChainRing(std::initializer_list<uint32_t> segments, uint32_t gap = 0,
                               uint32_t samples = kChainSamples)
{
    std::vector<int16_t> ring;
    for (const uint32_t number : segments)
    {
        for (uint32_t i = 0; i < samples; i++)
        {
            ring.push_back(ChainSample(number, i));
        }
        if (ring.size() == samples)
        {
            ring.insert(ring.end(), gap, 1);
        }
    }

    return ring;
}

// A target of one channel that follows its chain by the played heads, with segments 0 and 1 of the made chains, and the
// start of channel 10 at `timer`.
std::pair<twosf::rip::StreamTarget, twosf::rip::ChannelStart> TwoSegmentChain(uint32_t timer)
{
    twosf::rip::StreamTarget target;
    target.played_head = true;
    target.channels = 1;
    target.segments = {ChainSegment(0, kChainSamples), ChainSegment(1, kChainSamples)};
    twosf::rip::ChannelStart start;
    start.hardware = {10};
    start.timer = timer;

    return {target, start};
}

// SetChain gives a chain its samples and its loop from its order. TargetError refuses a target with no file, several
// files with no order, an order past the segments or a loop past the order, samples or a loop that the order doesn't
// give, a chain without the played head, a segment with other channels than the stream, and a chain at two rates. A
// segment without a rate doesn't count.
void TestChainTargets()
{
    twosf::rip::StreamTarget target;
    target.segments = {ChainSegment(0, 100, 32728.0), ChainSegment(1, 50), ChainSegment(2, 30, 32728.0)};
    target.channels = 1;
    target.played_head = true;
    twosf::rip::SetChain(target, {0, 1, 1, 2}, 1);
    twosf::rip::StreamTarget mixed = target;
    mixed.segments[2].rate = 16364.0;
    twosf::rip::StreamTarget stereo = target;
    stereo.channels = 2;
    twosf::rip::StreamTarget no_head = target;
    no_head.played_head = false;
    twosf::rip::StreamTarget past = target;
    past.order.push_back(3);
    twosf::rip::StreamTarget loop_past = target;
    loop_past.loop_entry = 4;
    twosf::rip::StreamTarget unordered = target;
    unordered.order.clear();
    twosf::rip::StreamTarget single;
    single.segments = {ChainSegment(0, 100)};
    twosf::rip::StreamTarget by_hand = target;
    by_hand.loop_start = 0;

    const std::optional<std::string> error = twosf::rip::TargetError(target);

    Check(target.samples == 230 && target.loop_start == 100 && target.loop, "a chain's samples and loop");
    Check(!error, "a chain: " + error.value_or(""));
    Check(!twosf::rip::TargetError(single), "a stream of one file");
    Check(twosf::rip::TargetError(twosf::rip::StreamTarget{}) == "the stream has no file", "no file");
    Check(twosf::rip::TargetError(unordered) == "the stream's files have no order of play", "no order");
    const std::string past_error = "the chain's order names a segment or an entry that it doesn't have";
    Check(twosf::rip::TargetError(past) == past_error && twosf::rip::TargetError(loop_past) == past_error,
          "an order or a loop past the end");
    Check(twosf::rip::TargetError(by_hand) == "the chain's samples and loop aren't those of its order (SetChain)",
          "a loop start that isn't the order's");
    Check(twosf::rip::TargetError(no_head) == "a chain's joins are found only by the heads that its channels play",
          "a chain without the played head");
    Check(twosf::rip::TargetError(stereo) == "segment 0 of the chain has 1 channels, and the stream has 2",
          "a segment of other channels");
    Check(twosf::rip::TargetError(mixed) ==
              "the chain's segments play at 2 rates: a chain at several rates isn't "
              "supported",
          "a chain at two rates");
}

// A chain with silent entries: its start is the first entry that sounds, and its samples and loop count from there.
// A silent entry gets no join, and the next entry's place counts the silent entry's samples. A loop into the silence
// before the first sound is refused.
void TestSilentEntries()
{
    twosf::rip::StreamTarget target;
    target.segments = {ChainSegment(0, 40), ChainSegment(1, 100, 32728.0), ChainSegment(2, 30, 32728.0)};
    target.segments[0].silent = true;
    target.channels = 1;
    target.played_head = true;
    twosf::rip::SetChain(target, {0, 0, 1, 0, 2}, 2);
    twosf::rip::StreamTarget into_silence = target;
    into_silence.loop_entry = 1;
    into_silence.loop_start = 0;

    const twosf::rip::OrderSamples samples = twosf::rip::SamplesOf(target.segments, target.order);
    twosf::rip::ChannelStart start;
    start.hardware = {10};
    start.timer = 0x200;
    const twosf::rip::ChainJoins joins(target, start, 10000000);

    Check(samples.first == 2 && samples.lead == 80 && target.samples == 170 && target.loop_start == 0 && target.loop,
          "the samples and the loop from the first sound");
    Check(&twosf::rip::FirstSegment(target) == &target.segments[1], "the first segment that sounds");
    Check(!twosf::rip::TargetError(target), "a chain with silent entries");
    Check(twosf::rip::TargetError(into_silence) == "the chain's loop starts in its silence before the first sound",
          "a loop into the silence before the first sound");
    // The joins: entry 4 (segment 2) 140 samples after the start, past the silent entry 3, then the loop to entry 2.
    constexpr uint64_t kSampleClocks = 2 * 0x200;
    constexpr auto kWindow = static_cast<uint64_t>(twosf::rip::kJoinWindowMs * ntdlib::ntr::kSystemClockHz / 1000.0);
    const uint64_t head = twosf::rip::HeadOffset(target.segments[2].head_offsets, 0);
    Check(joins.WindowStart() == 10000000 + kSampleClocks * (140 + head) - kWindow,
          "the first join after the silent entry");
}

// The levels that the SDK's stream player sets for a record volume (StreamLevel): ntdlib's conversion as SOUNDxCNT's
// volume and divider.
const twosf::rip::ChannelLevel kLevel127 = twosf::rip::StreamLevel(127); // volume 0x7F, divider 0
const twosf::rip::ChannelLevel kLevel100 = twosf::rip::StreamLevel(100); // volume 0x65, divider 0
const twosf::rip::ChannelLevel kLevel32 = twosf::rip::StreamLevel(32);   // volume 0x40, divider 1
const twosf::rip::ChannelLevel kLevel0 = twosf::rip::StreamLevel(0);     // volume 0, divider 3

// The entries of `levels` at `clock` (EntryLevels::At), by number.
std::vector<std::size_t> EntriesAt(const twosf::rip::EntryLevels& levels, uint64_t clock)
{
    std::vector<std::size_t> entries;
    for (const twosf::rip::EntryLevel& entry : levels.At(clock))
    {
        entries.push_back(entry.entry);
    }

    return entries;
}

// EntryLevels: an entry's level fits from one loop of the channel's buffer before its first sample plays to
// kLevelLateClocks after its last, and the last entry's level holds after its end. The channel plays a buffer of 128
// 16-bit samples at a timer of 0x2000, and the chain's entries 0, 1 and 3 last 300 samples. Entry 2, of 30 samples, is
// shorter than the buffer's loop: both its neighbours fit while it plays. The places count from the first entry that
// sounds, after a silent lead. A stream of one file has one level throughout, and a target without levels gives none.
void TestEntryLevels()
{
    constexpr uint32_t kTimer = 0x2000;
    constexpr int64_t kSampleClocks = 2 * kTimer;
    constexpr int64_t kEarly = 128 * kSampleClocks;
    constexpr auto kLate = static_cast<int64_t>(twosf::rip::kLevelLateClocks);
    constexpr int64_t kStart = 100000000;
    twosf::rip::StreamTarget target;
    target.played_head = true;
    target.channels = 1;
    target.segments = {ChainSegment(0, 300), ChainSegment(1, 300), ChainSegment(2, 30), ChainSegment(3, 40)};
    target.segments[3].silent = true;
    twosf::rip::SetChain(target, {3, 0, 1, 2, 1}, std::nullopt);
    target.levels = {kLevel0, kLevel127, kLevel32, kLevel100, kLevel32};
    twosf::rip::ChannelStart start;
    start.hardware = {10};
    start.timer = kTimer;
    start.setups[10] = {.data = 0x02001000, .bytes = 0x100, .timer = kTimer, .format = 1, .loops = true};
    const twosf::rip::EntryLevels levels(target, start, kStart);
    const auto at = [&levels](int64_t clock)
    {
        return EntriesAt(levels, static_cast<uint64_t>(clock));
    };
    const int64_t second = kStart + 300 * kSampleClocks;
    const int64_t third = second + 300 * kSampleClocks;
    const int64_t fourth = third + 30 * kSampleClocks;

    Check(!twosf::rip::TargetError(target), "a chain with levels");
    Check(at(kStart) == std::vector<std::size_t>{0, 1} && at(kStart + kLate) == std::vector<std::size_t>{1},
          "the start: the silent lead before it, then the first entry that sounds");
    const std::vector<std::size_t> first_alone = {1};
    Check(at(second - kEarly - 1) == first_alone, "the next entry's level one clock before the buffer's loop");
    Check(at(second - kEarly) == std::vector<std::size_t>{1, 2}, "the next entry's level from the buffer's loop on");
    Check(at(second + kLate - 1) == std::vector<std::size_t>{1, 2},
          "the entry's level until kLevelLateClocks after it");
    Check(at(second + kLate) == std::vector<std::size_t>{2}, "then the next entry's alone");
    Check(at(third + 10 * kSampleClocks) == std::vector<std::size_t>{2, 3, 4},
          "an entry shorter than the window: the levels of both its neighbours fit");
    Check(at(fourth + 1000 * kSampleClocks) == std::vector<std::size_t>{4}, "the last entry's level after its end");

    twosf::rip::StreamTarget single;
    single.played_head = true;
    single.channels = 1;
    single.segments = {ChainSegment(0, 300)};
    single.levels = {kLevel100};
    const twosf::rip::EntryLevels single_levels(single, start, kStart);
    twosf::rip::StreamTarget none = single;
    none.levels.clear();
    Check(EntriesAt(single_levels, 0) == std::vector<std::size_t>{0} && single_levels.At(UINT64_MAX).size() == 1 &&
              single_levels.At(0).front().level == kLevel100,
          "a stream of one file: its one level throughout");
    Check(twosf::rip::EntryLevels(none, start, kStart).At(kStart).empty(), "a target without levels gives none");
}

// AfterStartError on the one list `list` with `levels`.
std::optional<std::string> LevelsError(const ntdlib::ntr::snd::CommandList& list,
                                       const std::vector<twosf::rip::EntryLevel>& levels, bool silence_ends = false,
                                       bool ends_in_run = false)
{
    return AfterStartError({list}, ends_in_run, levels, silence_ends);
}

// A command that sets the level of channels 6 and 7.
ntdlib::ntr::snd::Command LevelCommand(const twosf::rip::ChannelLevel& level)
{
    return Command(ntdlib::ntr::snd::CommandId::kChannelVolume, {0xC0, level.volume, level.divider, 0});
}

// Rule 4 of ReadCommandsAfterStart with the levels of the entries that fit: a level passes when an entry gives it, a
// change to the next entry's level and a volume of 0 for an entry at volume 0 included. Another volume, the same
// volume with another divider and a volume of 0 for entries that sound fail, with the entries' levels in the error.
// The end of a stream that ends in the run comes first: a volume of 0 there ends it, and a level above 0 after that
// fails. Without levels, the rule stays: TestReadCommandsAfterStart.
void TestReadCommandsAfterStartWithLevels()
{
    const std::string prefix = "a driver command after the start sets the stream's channels to the level ";
    const std::vector<twosf::rip::EntryLevel> one = {{.entry = 3, .level = kLevel100}};
    const std::vector<twosf::rip::EntryLevel> join = {{.entry = 3, .level = kLevel100},
                                                      {.entry = 4, .level = kLevel32}};
    const std::vector<twosf::rip::EntryLevel> into_silence = {{.entry = 3, .level = kLevel100},
                                                              {.entry = 4, .level = kLevel0}};
    const twosf::rip::ChannelLevel other_divider = {.volume = kLevel100.volume, .divider = 1};

    Check(!LevelsError({LevelCommand(kLevel100), LevelCommand(kLevel100)}, one), "the entry's level, twice");
    Check(!LevelsError({LevelCommand(kLevel100), LevelCommand(kLevel32), LevelCommand(kLevel100)}, join),
          "both levels at a join");
    Check(LevelsError({LevelCommand({.volume = 90})}, one) ==
              prefix + "(volume 90, divider 0), not the level of entry 3 (volume 101, divider 0)",
          "another volume");
    Check(LevelsError({LevelCommand(other_divider)}, join) ==
              prefix +
                  "(volume 101, divider 1), not the level of entry 3 (volume 101, divider 0) or entry 4 (volume "
                  "64, divider 1)",
          "the same volume with another divider at a join");
    Check(!LevelsError({LevelCommand(kLevel0)}, into_silence), "a volume of 0 at a join into an entry at volume 0");
    Check(LevelsError({LevelCommand(kLevel0)}, one) ==
              prefix + "(volume 0, divider 3), not the level of entry 3 (volume 101, divider 0)",
          "a volume of 0 away from a join");
    Check(LevelsError({LevelCommand(kLevel0)}, join).has_value(), "a volume of 0 at a join into an entry that sounds");
    Check(!LevelsError({LevelCommand(kLevel0)}, one, true, true), "a volume of 0 ends a stream that ends in the run");
    Check(LevelsError({LevelCommand(kLevel0), LevelCommand(kLevel100)}, one, true, true) ==
              "a driver command after the start sounds one of the stream's channels after the stream's end",
          "a level above 0 after the end");
}

// TargetError on levels: one for each entry of the order, or one for a stream of one file, with the played head. A
// stream that loops has one level: a loop with two levels fails, and a loop with one level for each entry passes.
void TestLevelTargets()
{
    twosf::rip::StreamTarget chain;
    chain.played_head = true;
    chain.channels = 1;
    chain.segments = {ChainSegment(0, 100), ChainSegment(1, 50)};
    twosf::rip::SetChain(chain, {0, 1, 0}, std::nullopt);
    chain.levels = {kLevel127, kLevel100, kLevel127};
    twosf::rip::StreamTarget short_levels = chain;
    short_levels.levels.pop_back();
    twosf::rip::StreamTarget looped = chain;
    twosf::rip::SetChain(looped, {0, 1, 0}, 1);
    twosf::rip::StreamTarget looped_once = looped;
    looped_once.levels.assign(3, kLevel100);
    twosf::rip::StreamTarget single;
    single.channels = 1;
    single.segments = {ChainSegment(0, 100)};
    single.levels = {kLevel100};
    twosf::rip::StreamTarget single_head = single;
    single_head.played_head = true;

    Check(!twosf::rip::TargetError(chain), "a level for each entry");
    Check(twosf::rip::TargetError(short_levels) == "the stream gives 2 levels for its 3 entries", "a level short");
    Check(twosf::rip::TargetError(looped) == "a stream that loops plays its entries at several levels",
          "a loop with two levels");
    Check(!twosf::rip::TargetError(looped_once), "a loop with one level");
    Check(twosf::rip::TargetError(single) ==
              "the levels of a stream's entries are checked only by the heads that its channels play",
          "levels without the played head");
    Check(!twosf::rip::TargetError(single_head), "a stream of one file with its level");
}

// ListError: the words of the game's list, each in its place.
void TestListError()
{
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    constexpr uint32_t kList = 0x020CC340;
    const std::vector<uint32_t> words = {5, 7, 0xFFFFFFFF};
    for (std::size_t i = 0; i < words.size(); i++)
    {
        xsflib::StoreLe32(&memory[kList - ntdlib::ntr::kMainMemory + 4 * i], words[i]);
    }

    const std::optional<std::string> held = twosf::rip::ListError(memory, {.address = kList, .words = words});
    const std::optional<std::string> wrong =
        twosf::rip::ListError(memory, {.address = kList, .words = {5, 8, 0xFFFFFFFF}});
    const std::optional<std::string> outside = twosf::rip::ListError(memory, {.address = 0x02400000, .words = {0}});

    Check(!held, "the list holds the song's streams");
    Check(wrong == "the game's list doesn't hold the song's streams at entry 1", "one wrong stream");
    Check(outside == "the game's list doesn't hold the song's streams at entry 0", "a list outside main memory");
}

// ChainJoins on the open channels of single output samples: each join passes where its head plays at its place on the
// stream's channel, and the loop's join after the last. A join one output sample late passes. A join on another
// channel, a join while another open channel sounds, a join one and a half or two samples late and a join whose window
// closes fail. The windows open 50 ms before each place.
void TestChainJoins()
{
    using Open = twosf::rip::PlayedHeads::Open;
    constexpr uint32_t kRing = 0x02001000;
    constexpr uint32_t kTimer = 0x200;
    constexpr uint64_t kSampleClocks = 2 * kTimer;
    constexpr uint64_t kStart = 10000000;
    constexpr auto kWindow = static_cast<uint64_t>(twosf::rip::kJoinWindowMs * ntdlib::ntr::kSystemClockHz / 1000.0);
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    const std::vector<int16_t> ring = ChainRing({0, 1});
    for (std::size_t i = 0; i < ring.size(); i++)
    {
        xsflib::StoreLe16(&memory[kRing - ntdlib::ntr::kMainMemory + 2 * i], static_cast<uint16_t>(ring[i]));
    }
    const twosf::rip::ChannelSetup setup = {
        .data = kRing, .bytes = static_cast<uint32_t>(2 * ring.size()), .timer = kTimer, .format = 1, .loops = true};
    auto [target, start] = TwoSegmentChain(kTimer);
    twosf::rip::SetChain(target, {0, 1}, 0);
    const auto open = [&setup](uint32_t channel, uint32_t position, uint32_t volume = 127)
    {
        return Open{.channel = channel, .setup = setup, .position = position, .level = {.volume = volume}};
    };
    const uint64_t first_place = kStart + kSampleClocks * kChainSamples;
    const uint64_t loop_place = kStart + 2 * kSampleClocks * kChainSamples;
    const auto error_at = [&](std::vector<Open> now, uint64_t clock)
    {
        twosf::rip::ChainJoins joins(target, start, kStart);
        return joins.Add(memory, now, clock).value_or("");
    };

    twosf::rip::ChainJoins joins(target, start, kStart);
    const std::optional<uint64_t> first_window = joins.WindowStart();
    const std::optional<std::string> first = joins.Add(memory, std::vector{open(10, 300)}, first_place);
    const std::optional<uint64_t> loop_window = joins.WindowStart();
    const std::optional<std::string> loop = joins.Add(memory, std::vector{open(10, 0)}, loop_place);

    Check(first_window == first_place - kWindow && loop_window == loop_place - kWindow, "the windows");
    Check(!first && !loop && !joins.WindowStart(), "the join and the loop at their places");
    Check(joins.End() > loop_place + kWindow, "the end past the last window");
    Check(error_at({open(11, 300)}, first_place) ==
              "the chain's entry 1 (segment 1) plays on other channels than the "
              "stream's start",
          "a join on another channel");
    Check(error_at({open(10, 300), open(12, 100)}, first_place) ==
              "the chain's entry 1 (segment 1): another channel of the stream player sounds at the stream's start",
          "a join while another open channel sounds");
    Check(error_at({open(10, 300)}, first_place + twosf::rip::kSampleStep).empty(), "a join one output sample late");
    Check(error_at({open(10, 300)}, first_place + 3 * twosf::rip::kSampleStep / 2) ==
              "the chain's entry 1 (segment 1) plays 2 samples after its place",
          "a join one and a half output samples late");
    Check(error_at({open(10, 300)}, first_place + 2 * kSampleClocks) ==
              "the chain's entry 1 (segment 1) plays 2 samples after its place",
          "a join two samples late");
    Check(error_at({open(10, 100)}, first_place + kWindow + 1) ==
              "the chain's entry 1 (segment 1) doesn't play within 50 ms of its place, 300 samples after the stream's "
              "start",
          "a window that closes");
}

// A player that writes two samples to its buffer for each of the stream's, the stream's last
// (StreamSegment::head_step): a head is every second sample of the buffer, and the chain's places count the buffer's
// samples. The join plays at its place; the same heads without the step play nowhere.
void TestChainJoinsWithStep()
{
    using Open = twosf::rip::PlayedHeads::Open;
    constexpr uint32_t kRing = 0x02001000;
    constexpr uint32_t kTimer = 0x200;
    constexpr uint64_t kSampleClocks = 2 * kTimer;
    constexpr uint64_t kStart = 10000000;
    std::vector<uint8_t> memory(ntdlib::ntr::kMainMemorySize);
    const std::vector<int16_t> stream = ChainRing({0, 1});
    for (std::size_t i = 0; i < stream.size(); i++)
    {
        const uint32_t at = kRing - ntdlib::ntr::kMainMemory + 4 * static_cast<uint32_t>(i);
        xsflib::StoreLe16(&memory[at], 1);
        xsflib::StoreLe16(&memory[at + 2], static_cast<uint16_t>(stream[i]));
    }
    const twosf::rip::ChannelSetup setup = {
        .data = kRing, .bytes = static_cast<uint32_t>(4 * stream.size()), .timer = kTimer, .format = 1, .loops = true};
    auto [target, start] = TwoSegmentChain(kTimer);
    for (twosf::rip::StreamSegment& segment : target.segments)
    {
        segment.head_step = 2;
        segment.samples *= 2;
        segment.head_offsets = {1, 1};
    }
    twosf::rip::SetChain(target, {0, 1}, std::nullopt);
    const Open joined = {.channel = 10, .setup = setup, .position = 601, .level = {.volume = 127}};
    const uint64_t place = kStart + kSampleClocks * 601;

    twosf::rip::ChainJoins joins(target, start, kStart);
    const std::optional<std::string> error = joins.Add(memory, std::vector{joined}, place);
    twosf::rip::PlayedHeads strided(target.segments[1].heads, {601, 601}, 2);
    twosf::rip::PlayedHeads contiguous(target.segments[1].heads, {601, 601});

    Check(!error && !joins.WindowStart(), "the join at its place in the buffer's samples");
    Check(strided.Add(memory, std::vector{joined}, place), "a head of every second sample");
    Check(!contiguous.Add(memory, std::vector{joined}, place), "the same head without the step");
}

// RunStreamMini follows a chain (ChainJoins) on a ring that plays it: segment 0's head starts it, and each later entry
// of the order, then the loop's, must play its head at the place that the samples before it give. A join at its place
// passes, with a segment that the order names twice. A join late by 32 samples, a wrong segment, a missing loop and a
// chain at two rates fail. A run with a backup memory checks the start alone. A chain whose loop returns after
// kMiniPlaySeconds is followed to the loop.
void TestRunStreamMiniChain()
{
    const auto run = [](std::initializer_list<uint32_t> ring_segments, std::vector<uint32_t> order,
                        std::optional<std::size_t> loop_entry, uint32_t gap = 0, uint32_t hook_sample = 68,
                        const ntdlib::ntr::BackupMemory& backup = {}, double second_rate = 0)
    {
        // The ring's rate: the setups at another rate don't count (ReadCommands).
        const std::vector<uint8_t> image = RingImage(ChainRing(ring_segments, gap), kOpen);
        twosf::rip::StreamTarget target;
        target.played_head = true;
        target.channels = 1;
        target.segments = {ChainSegment(0, kChainSamples, kRingRate), ChainSegment(1, kChainSamples),
                           ChainSegment(2, kChainSamples, second_rate == 0 ? kRingRate : second_rate)};
        twosf::rip::SetChain(target, std::move(order), loop_entry);
        return twosf::rip::RunStreamMini(image, hook_sample * kRingSampleClocks, target, 1.0, backup, NoReads);
    };

    const twosf::rip::StreamRun joined = run({0, 1}, {0, 1}, 0);
    const twosf::rip::StreamRun three = run({0, 1, 2, 1, 2}, {0, 1, 2}, 1);
    const twosf::rip::StreamRun twice = run({0, 0, 1}, {0, 0, 1}, 0, 0, 650);
    const twosf::rip::StreamRun not_twice = run({0, 1, 1}, {0, 0, 1}, 0, 0, 650);
    const twosf::rip::StreamRun late = run({0, 1}, {0, 1}, 0, 32);
    const twosf::rip::StreamRun wrong = run({0, 2}, {0, 1}, 0);
    const twosf::rip::StreamRun no_loop = run({0, 1, 2}, {0, 1}, 0);
    const twosf::rip::StreamRun backup_no_loop = run({0, 1, 2}, {0, 1}, 0, 0, 68, twosf::testing::TestBackup());
    const twosf::rip::StreamRun ends = run({0, 1, 2}, {0, 1}, std::nullopt);
    const twosf::rip::StreamRun mixed = run({0, 1, 2}, {0, 1, 2}, 0, 0, 68, {}, 2000.0);
    // Segments of 3 s at the ring's rate: the loop's place comes after 6 s.
    constexpr uint32_t kLongSamples = 12000;
    twosf::rip::StreamTarget long_target;
    long_target.played_head = true;
    long_target.channels = 1;
    long_target.segments = {ChainSegment(0, kLongSamples), ChainSegment(1, kLongSamples)};
    twosf::rip::SetChain(long_target, {0, 1}, 0);
    const twosf::rip::StreamRun long_no_loop =
        twosf::rip::RunStreamMini(RingImage(ChainRing({0, 1, 2}, 0, kLongSamples), kOpen), 68 * kRingSampleClocks,
                                  long_target, 15.0, {}, NoReads);

    Check(joined.error == kNoRefill, "a chain of two segments with its loop: " + joined.error.value_or(""));
    Check(three.error == kNoRefill, "a chain of three with a loop to the second: " + three.error.value_or(""));
    Check(twice.error == kNoRefill, "a segment that the order names twice: " + twice.error.value_or(""));
    Check(not_twice.error ==
              "the chain's entry 1 (segment 0) doesn't play within 50 ms of its place, 300 samples after the stream's "
              "start",
          "another segment where the order names one twice: " + not_twice.error.value_or(""));
    Check(late.error == "the chain's entry 1 (segment 1) plays 32 samples after its place",
          "a join 32 samples late: " + late.error.value_or(""));
    Check(wrong.error ==
              "the chain's entry 1 (segment 1) doesn't play within 50 ms of its place, 300 samples after the stream's "
              "start",
          "a wrong segment: " + wrong.error.value_or(""));
    Check(no_loop.error ==
              "the chain's entry 0 (segment 0) doesn't play within 50 ms of its place, 600 samples after the stream's "
              "start",
          "a missing loop: " + no_loop.error.value_or(""));
    Check(backup_no_loop.error == kNoRefill,
          "a run with a backup memory checks the start alone: " + backup_no_loop.error.value_or(""));
    Check(ends.error == kNoRefill, "a chain without a loop: " + ends.error.value_or(""));
    Check(mixed.error == "the chain's segments play at 2 rates: a chain at several rates isn't supported",
          "a chain at two rates: " + mixed.error.value_or(""));
    Check(
        long_no_loop.error ==
            "the chain's entry 0 (segment 0) doesn't play within 50 ms of its place, 24000 samples after the stream's "
            "start",
        "a missing loop after kMiniPlaySeconds: " + long_no_loop.error.value_or(""));
}

// RunStreamMini's checks of a game that plays lists (StreamTarget::list, StreamTarget::hook) on the made chain of two
// segments. Once the stream sounds, the words of the game's list must be the song's: the zeros of main memory pass as a
// list of zeros, and a list with one other word fails. The stub never returns to the hook: a hook that the boot enters
// once passes, and a hook that the game's code enters again fails.
void TestRunStreamMiniListAndHook()
{
    constexpr uint32_t kList = 0x02300000; // zeros in RingImage's memory
    const auto run = [](twosf::rip::ListWords list, std::optional<uint32_t> hook, bool spins)
    {
        const std::vector<uint8_t> image = RingImage(ChainRing({0, 1}), kOpen, kLoopedPcm16, 0, spins);
        twosf::rip::StreamTarget target;
        target.played_head = true;
        target.channels = 1;
        target.segments = {ChainSegment(0, kChainSamples, kRingRate), ChainSegment(1, kChainSamples, kRingRate)};
        twosf::rip::SetChain(target, {0, 1}, 0);
        target.list = std::move(list);
        target.hook = hook;
        return twosf::rip::RunStreamMini(image, 68 * kRingSampleClocks, target, 1.0, {}, NoReads).error;
    };

    const std::optional<std::string> held = run({.address = kList, .words = {0, 0}}, std::nullopt, false);
    const std::optional<std::string> wrong = run({.address = kList, .words = {0, 7}}, std::nullopt, false);
    const std::optional<std::string> once = run({.address = kList, .words = {0}}, twosf::testing::kArm9Base, true);
    const std::optional<std::string> again = run({.address = kList, .words = {0}}, kRingSpin, true);

    Check(held == kNoRefill, "the game's list holds the song's words: " + held.value_or(""));
    Check(wrong == "the game's list doesn't hold the song's streams at entry 1",
          "one other word in the game's list: " + wrong.value_or(""));
    Check(once == kNoRefill, "a hook that the boot enters once: " + once.value_or(""));
    Check(again == "the game enters the hook again after the stub has started",
          "a hook that the game enters again: " + again.value_or(""));
}

// RunStreamMini's limit for the first sound adds the time of the silent entries before it: a chain whose ring plays
// 1.5 s of silence (a silent entry of 6,000 samples) before its first head passes within 1 s and the lead. The same
// ring with the silence as a part of no entry fails.
void TestRunStreamMiniSilentLead()
{
    constexpr uint32_t kLead = 6000;
    std::vector<int16_t> ring(kLead, 0);
    const std::vector<int16_t> chain = ChainRing({1, 2});
    ring.insert(ring.end(), chain.begin(), chain.end());
    const std::vector<uint8_t> image = RingImage(ring, kOpen);
    const auto run = [&image](bool lead)
    {
        twosf::rip::StreamTarget target;
        target.played_head = true;
        target.channels = 1;
        target.segments = {ChainSegment(0, kLead, kRingRate), ChainSegment(1, kChainSamples, kRingRate),
                           ChainSegment(2, kChainSamples, kRingRate)};
        target.segments[0].silent = true;
        twosf::rip::SetChain(target, lead ? std::vector<uint32_t>{0, 1, 2} : std::vector<uint32_t>{1, 2}, std::nullopt);
        return twosf::rip::RunStreamMini(image, 68 * kRingSampleClocks, target, 1.0, {}, NoReads).error;
    };

    const std::optional<std::string> with_lead = run(true);
    const std::optional<std::string> without = run(false);

    Check(with_lead == kNoRefill, "a silent lead past the limit: " + with_lead.value_or(""));
    Check(without == "no channel of the stream player plays the stream's samples within 1 s of the boot",
          "the same silence outside the chain: " + without.value_or(""));
}

// RunStreamMini checks the level of the stream's channels on each step after the start against the levels of the
// entries that fit then (EntryLevels): the ring plays the made chain of three segments at full volume (kOpen). Levels
// of 127 pass. A second entry at volume 100 fails once the first entry's level no longer fits, and a first entry at
// 100 fails at the start. No level is checked once the stream may have ended: with segments of kShortSegment samples,
// the chain may end within the run, and the second entry at 100 passes there.
void TestRunStreamMiniLevels()
{
    constexpr uint32_t kShortSegment = 20;
    const auto run = [](std::vector<twosf::rip::ChannelLevel> levels, uint32_t samples = kChainSamples)
    {
        const std::vector<uint8_t> image = RingImage(ChainRing({0, 1, 2}, 0, samples), kOpen);
        twosf::rip::StreamTarget target;
        target.played_head = true;
        target.channels = 1;
        target.segments = {ChainSegment(0, samples, kRingRate), ChainSegment(1, samples, kRingRate)};
        twosf::rip::SetChain(target, {0, 1}, std::nullopt);
        target.levels = std::move(levels);

        return twosf::rip::RunStreamMini(image, 68 * kRingSampleClocks, target, 1.0, {}, NoReads).error;
    };

    const std::optional<std::string> full = run({kLevel127, kLevel127});
    const std::optional<std::string> second = run({kLevel127, kLevel100});
    const std::optional<std::string> first = run({kLevel100, kLevel100});
    const std::optional<std::string> ended = run({kLevel127, kLevel100}, kShortSegment);

    Check(full == kNoRefill, "the levels of the ring: " + full.value_or(""));
    Check(second ==
              "the stream's channel 6 has the level (volume 127, divider 0), not the level of entry 1 (volume "
              "101, divider 0)",
          "a change that never comes: " + second.value_or(""));
    Check(first ==
              "the stream's channel 6 has the level (volume 127, divider 0), not the level of entry 0 (volume "
              "101, divider 0) or entry 1 (volume 101, divider 0)",
          "a wrong level at the start: " + first.value_or(""));
    Check(ended == kNoRefill, "no level after the stream may end: " + ended.value_or(""));
}

// A stream mini's runs pass with the same rate on every boot. A run with a backup memory fails when the channels play
// at another rate than the first, even when it matches the run before it. A failed run keeps its error. Each check
// keeps the run's sound.
void TestStreamChecks()
{
    twosf::rip::StreamRun first;
    first.rate = 32728.5;
    first.sounded = true;
    twosf::rip::StreamRun same = first;
    same.sounded = false;
    twosf::rip::StreamRun other = first;
    other.rate = 16364.25;
    twosf::rip::StreamRun failed = other;
    failed.error = "the stream's channels don't sound within 2 s of the boot";

    const std::vector<twosf::rip::BootRun> checks =
        twosf::rip::StreamChecks(std::vector{first, same, other, failed, other});

    Check(checks.size() == 5, "a check for each run");
    Check(!checks[0].error && checks[0].sounded && !checks[1].error && !checks[1].sounded,
          "the same rate, with each run's sound");
    Check(checks[2].error == "the stream's channels play at another rate than with no backup memory",
          "another rate with a backup memory");
    Check(checks[3].error == failed.error, "a failed run keeps its error");
    Check(checks[4].error == checks[2].error, "a run like the one before it, with other rate than the first");
}

} // namespace

int main()
{
    TestStreamStarts();
    TestThumbStreamStart();
    TestStreams();
    TestStreamRecords();
    TestStreamFileReads();
    TestReadCommands();
    TestReadCommandsAtRate();
    TestReadCommandsHeadsAfterStart();
    TestReadCommandsAfterStart();
    TestReadCommandsAfterPlayedHead();
    TestStartListLevel();
    TestPlayedHeads();
    TestPlayedHeadsCloseAndHold();
    TestSetHeadsFromSamples();
    TestHeadChannelsAt();
    TestStreamMayEnd();
    TestRunStreamMiniWithBackup();
    TestRunStreamMiniSounded();
    TestRunStreamMiniAfterStart();
    TestRunStreamMiniSequenceBeforeHook();
    TestRunStreamMiniHeadsAfterStart();
    TestRunStreamMiniPlayedHead();
    TestChainTargets();
    TestChainJoins();
    TestChainJoinsWithStep();
    TestSilentEntries();
    TestEntryLevels();
    TestReadCommandsAfterStartWithLevels();
    TestLevelTargets();
    TestListError();
    TestRunStreamMiniChain();
    TestRunStreamMiniListAndHook();
    TestRunStreamMiniSilentLead();
    TestRunStreamMiniLevels();
    TestStreamChecks();
    TestStreamTiming();
    TestSetupLoop();

    return xsflib::testing::Summary("stream_set");
}
