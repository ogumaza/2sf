// SPDX-License-Identifier: MIT

// Tests the stub of a game that plays its music as streams from ROM.TOC and ROM.WAD (rip/wad_set.h): the direct calls
// (rip/arm_code.h) that keep the stub small, read back through ntdlib's decoder of branches, the stub's calls in order
// and the data that a mini writes.

#include "rip/wad_set.h"

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "ntdlib/arm/assembler.h"
#include "ntdlib/arm/branch.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "rip/arm_code.h"
#include "rip/profile.h"

namespace
{

namespace arm = ntdlib::arm;

using twosf::rip::WadStreamProfile;
using xsflib::testing::Check;

constexpr uint32_t kHook = 0x02010000;
constexpr uint32_t kWaitVblank = 0x02000400; // ARM code

WadStreamProfile TestProfile()
{
    return {.game_code = "TEST",
            .hook = {kHook, {}},
            .hook_size = 0xC8,
            .manager = 0x02100000,
            .sound = 0x02100100,
            .frame = 0x02100200,
            .request = {0x02004001, {}},
            .sound_before = {0x02004101, {}},
            .sound_frame = {0x02004203, {}},
            .sound_after = {0x02004301, {}},
            .music_volume = {0x02004401, {}},
            .current_stream = 0x02100300,
            .played_ms = 0x02100400,
            .place = 0x02100500,
            .start_clock = 0x02100600,
            .new_game = {0x02004501, {}},
            .state = 0x02100700,
            .mute_frames = 0x02100780,
            .last_stream = 0x02100800,
            .stations = 0x02100900,
            .frame_blanks = 2};
}

// Where the call `instruction` at `address` goes, with bit 0 set for Thumb code, or 0 for another instruction.
uint32_t CallTarget(uint32_t address, uint32_t instruction)
{
    if (arm::IsBlxImmediate(instruction))
    {
        return arm::BlxTarget(address, instruction) | 1;
    }

    if (arm::IsBranch(instruction) && arm::IsLink(instruction))
    {
        return arm::BranchTarget(address, instruction);
    }

    return 0;
}

void TestDirectCalls()
{
    // Thumb targets at a multiple of 4 and 2 past one, forwards and backwards, and an ARM target.
    const uint32_t from = 0x02010040;
    for (const uint32_t target : {0x02020001u, 0x02020003u, 0x02000001u, 0x02000003u, 0x02020000u, 0x02000004u})
    {
        arm::ArmAssembler a(from);
        twosf::rip::CallDirect(a, target);
        const std::vector<uint8_t> bytes = a.Finish();
        Check(bytes.size() == 4, "a direct call is one instruction");
        Check(CallTarget(from, xsflib::LoadLe32(bytes.data())) == target, "a direct call goes to its target");
    }

    arm::ArmAssembler far(0x02000000);
    bool threw = false;
    try
    {
        twosf::rip::CallDirect(far, 0x06000001);
    }
    catch (const std::logic_error&)
    {
        threw = true;
    }
    Check(threw, "a call beyond 32 MiB throws");
}

void TestStub()
{
    const WadStreamProfile profile = TestProfile();
    const twosf::rip::WadStub stub = twosf::rip::BuildWadStub(profile, kWaitVblank);
    Check(stub.bytes.size() <= profile.hook_size, "the stub fits in the code before the set-up's literal pool");
    Check(xsflib::LoadLe32(stub.bytes.data()) == twosf::rip::kThumbToArm, "the stub starts in Thumb state");

    std::vector<uint32_t> calls;
    for (uint32_t at = 4; at < stub.data_offset; at += 4)
    {
        if (const uint32_t target = CallTarget(kHook + at, xsflib::LoadLe32(stub.bytes.data() + at)); target != 0)
        {
            calls.push_back(target);
        }
    }
    const std::vector<uint32_t> expected = {profile.new_game.address,
                                            profile.request.address,
                                            profile.sound_before.address,
                                            profile.sound_frame.address,
                                            profile.sound_after.address,
                                            kWaitVblank,
                                            kWaitVblank};
    Check(calls == expected, "the stub sets the game's state, requests the stream and runs the frame");

    bool names_mute = false;
    for (uint32_t at = 4; at + 4 <= stub.data_offset; at += 4)
    {
        names_mute = names_mute || xsflib::LoadLe32(stub.bytes.data() + at) == profile.mute_frames;
    }
    Check(names_mute, "the stub ends the count after the sound's set-up");

    const std::vector<uint8_t> data(stub.bytes.begin() + stub.data_offset, stub.bytes.end());
    Check(data == twosf::rip::WadStartWords(profile, 0), "the stub's data start stream 0");

    const std::vector<uint8_t> words = twosf::rip::WadStartWords(profile, 3);
    Check(xsflib::LoadLe32(&words[0]) == 3, "a mini's data name the stream");
    Check(xsflib::LoadLe32(&words[4]) == profile.played_ms + 12, "a mini's data name the stream's time played");
    Check(xsflib::LoadLe32(&words[8]) == profile.place + 12, "a mini's data name the stream's place");
    Check(xsflib::LoadLe32(&words[12]) == profile.start_clock + 12, "a mini's data name the stream's start");
    Check(xsflib::LoadLe32(&words[16]) == 0, "the stream that played last is another stream");
    Check(xsflib::LoadLe32(&twosf::rip::WadStartWords(profile, 0)[16]) == 1,
          "the stream that played last before stream 0 is stream 1");
}

} // namespace

int main()
{
    TestDirectCalls();
    TestStub();
    return xsflib::testing::Summary("wad_set");
}
