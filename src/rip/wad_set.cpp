// SPDX-License-Identifier: MIT

#include "rip/wad_set.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "ntdlib/arm/assembler.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/compact_image.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/main_memory.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"
#include "xsflib/bytes.h"

#include "rip/arm_code.h"

namespace twosf::rip
{

namespace
{

namespace arm = ntdlib::arm;
namespace ntr = ntdlib::ntr;

// The stub's data: the stream, then its words in the three arrays.
constexpr int kStreamField = 0;
constexpr int kPlayedField = 4;
constexpr int kPlaceField = 8;
constexpr int kStartField = 12;
constexpr int kLastField = 16;

// The end of the stations' table, and the most words that it may take.
constexpr int32_t kTableEnd = -1;
constexpr uint32_t kMostStations = 64;

// The most time that a boot may take to the hook, and that the predicate may take.
constexpr uint64_t kBootLimit = 30 * ntr::kSystemClockHz;
constexpr uint64_t kCallLimit = ntr::kSystemClockHz;

} // namespace

WadStub BuildWadStub(const WadStreamProfile& profile, uint32_t wait_vblank)
{
    constexpr int kData = 4; // the data's address, kept across the calls
    const uint32_t hook = profile.hook.address;

    arm::ArmAssembler a(hook);
    const int data = a.NewLabel();
    const int frame = a.NewLabel();

    // The hook is Thumb code: the stub goes on in ARM state at the next word. The stub has little room: each call is one
    // instruction.
    a.Word(kThumbToArm);

    // A new game's state, the stream's words in the arrays, the end of the count after the sound's set-up, then the
    // request.
    a.LoadConstant(0, profile.state);
    a.Mov(1, 0);
    CallDirect(a, profile.new_game.address);
    a.LoadAddress(kData, data);
    a.Mov(0, 0);
    a.Ldr(1, kData, kPlayedField);
    a.Str(0, 1);
    a.Ldr(1, kData, kPlaceField);
    a.Str(0, 1);
    a.LoadConstant(1, profile.mute_frames);
    a.Strb(0, 1);
    a.LoadConstant(0, 0xFFFFFFFF);
    a.Ldr(1, kData, kStartField);
    a.Str(0, 1);
    a.Ldr(0, kData, kLastField);
    a.LoadConstant(1, profile.last_stream);
    a.Str(0, 1);
    a.LoadConstant(0, profile.manager);
    a.Ldr(1, kData, kStreamField);
    CallDirect(a, profile.request.address);

    // The frames.
    a.Bind(frame);
    a.LoadConstant(0, profile.sound);
    CallDirect(a, profile.sound_before.address);
    a.LoadConstant(0, profile.frame);
    CallDirect(a, profile.sound_frame.address);
    a.LoadConstant(0, profile.sound);
    CallDirect(a, profile.sound_after.address);
    for (uint32_t blank = 0; blank < profile.frame_blanks; blank++)
    {
        CallDirect(a, wait_vblank);
    }
    a.B(frame);

    a.Pool();
    a.Bind(data);
    EmitWords(a, WadStartWords(profile, 0));

    WadStub stub;
    stub.data_offset = a.Address(data) - hook;
    stub.bytes = a.Finish();

    return stub;
}

std::vector<uint8_t> WadStartWords(const WadStreamProfile& profile, uint32_t stream)
{
    std::vector<uint8_t> words;
    xsflib::AppendLe32(words, stream);
    xsflib::AppendLe32(words, profile.played_ms + 4 * stream);
    xsflib::AppendLe32(words, profile.place + 4 * stream);
    xsflib::AppendLe32(words, profile.start_clock + 4 * stream);
    xsflib::AppendLe32(words, stream == 0 ? 1 : 0);

    return words;
}

WadSet MakeWadSet(const ntr::Rom& rom, const WadStreamProfile& profile, const WadStub& stub,
                  const std::map<uint32_t, std::vector<uint8_t>>& files)
{
    if (stub.bytes.size() > profile.hook_size)
    {
        throw std::runtime_error("the stub takes " + std::to_string(stub.bytes.size()) +
                                 " bytes, and the code after the hook has " + std::to_string(profile.hook_size));
    }

    ntr::CompactParts parts{.arm9 = ntr::UncompressedArm9(rom), .files = files};
    const uint32_t base = rom.Header().arm9.ram_address;
    std::ranges::copy(stub.bytes, parts.arm9.begin() + (profile.hook.address - base));

    WadSet set;
    set.image = ntr::WriteCompactImage(rom, parts);
    set.start_word = rom.Header().arm9.rom_offset + (profile.hook.address - base) + stub.data_offset;

    return set;
}

std::vector<uint32_t> StationStreams(const ntr::LoadedCode& arm9, const WadStreamProfile& profile, uint32_t streams)
{
    std::vector<uint32_t> stations;
    for (uint32_t i = 0; i < kMostStations; i++)
    {
        const std::optional<uint32_t> word = ntr::WordAt(arm9, profile.stations + 4 * i);
        if (!word)
        {
            break;
        }
        if (static_cast<int32_t>(*word) == kTableEnd)
        {
            return stations;
        }
        if (*word >= streams)
        {
            throw std::runtime_error("the stations' table names stream " + std::to_string(*word) +
                                     ", and the game has " + std::to_string(streams));
        }

        stations.push_back(*word);
    }

    throw std::runtime_error("the stations' table has no end");
}

std::vector<bool> MusicVolumeStreams(std::span<const uint8_t> image, const WadStreamProfile& profile, uint32_t streams)
{
    const ntr::Rom rom = ntr::Rom::Parse(image);
    const auto machine = std::make_unique<ntr::Machine>(rom);
    std::vector<ntr::SoundOutput> out;
    machine->Arm9().SetStopAddress(profile.hook.address);
    if (!machine->Run(kBootLimit, out))
    {
        throw std::runtime_error("the boot doesn't reach the hook within 30 s");
    }

    std::vector<bool> music;
    const std::span<uint8_t> memory = machine->MainMemory();
    for (uint32_t stream = 0; stream < streams; stream++)
    {
        xsflib::StoreLe32(memory.data() + (profile.current_stream - ntr::kMainMemory), stream);
        out.clear();
        music.push_back(machine->Call(profile.music_volume.address, {}, machine->Clock() + kCallLimit, out) == 0);
    }

    return music;
}

} // namespace twosf::rip
