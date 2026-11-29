// SPDX-License-Identifier: MIT

// Tests the parts of a set for a game on Krawall (rip/krawall_set.h): the stub on ntdlib's ARM interpreter (the play
// routine with the name in the stub's data and a loop of 1, then the wait for each frame), the name in the stub's data,
// and the block that a mini writes.

#include "rip/krawall_set.h"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "ntdlib/arm/cpu.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "rip/profile.h"
#include "rip/set.h"
#include "stub_memory.h"
#include "twosf/twosf_file.h"

namespace
{

namespace arm = ntdlib::arm;

using twosf::rip::KrawallProfile;
using twosf::testing::kBase;
using twosf::testing::kReturn;
using twosf::testing::kStack;
using twosf::testing::Memory;
using xsflib::testing::Check;

// A profile whose routines are in the test's memory. Each one returns at once.
KrawallProfile TestProfile()
{
    KrawallProfile profile;
    profile.game.main_loop.address = kBase + 0x1000;
    profile.game.main_loop_size = 0xC8;
    profile.row.play_music = kBase + 0x100;
    profile.wait_vblank = kBase + 0x110;

    return profile;
}

// The routines that the stub with `name` calls, in their order, up to its third wait: the play routine with the text
// at its first argument and its second argument, then the waits.
std::string RunStub(const std::string& name)
{
    const KrawallProfile profile = TestProfile();
    Memory memory;
    for (const uint32_t address : {profile.row.play_music, profile.wait_vblank})
    {
        xsflib::StoreLe32(memory.At(address), kReturn);
    }

    const twosf::rip::KrawallStub stub = twosf::rip::BuildKrawallStub(profile, name);
    Check(stub.stub.bytes.size() <= profile.game.main_loop_size, "the stub fits in the main loop");
    std::memcpy(memory.At(profile.game.main_loop.address), stub.stub.bytes.data(), stub.stub.bytes.size());

    arm::Cpu cpu(memory, arm::Architecture::kArmV5TE);
    cpu.Jump(profile.game.main_loop.address, arm::Mode::kSystem);
    cpu.SetReg(13, kStack);
    std::string calls;
    const auto run_to = [&](uint32_t address, const char* routine)
    {
        cpu.SetStopAddress(address);
        const bool reached = cpu.Run(100000) == arm::StopReason::kStopAddress;
        std::string values;
        if (address == profile.row.play_music)
        {
            const uint32_t name_at = cpu.Reg(0);
            std::string text = "?";
            if (name_at == profile.game.main_loop.address + stub.stub.data_offset)
            {
                const auto* bytes = reinterpret_cast<const char*>(memory.At(name_at));
                text = '"' + std::string(bytes, strnlen(bytes, twosf::rip::kKrawallNameBytes)) + '"';
            }
            values = text + ", " + std::to_string(cpu.Reg(1));
        }
        calls += std::string(calls.empty() ? "" : " ") + (reached ? routine : "?") + "(" + values + ")";
        cpu.SetStopAddress(0xFFFFFFFF);
        cpu.Run(1);
    };

    run_to(profile.row.play_music, "play");
    for (int frame = 0; frame < 3; frame++)
    {
        run_to(profile.wait_vblank, "wait");
    }

    return calls;
}

void TestStub()
{
    Check(RunStub("1_Menu.mus") == "play(\"1_Menu.mus\", 1) wait() wait() wait()",
          "the stub plays the file in loop mode, then waits for each frame");
    Check(RunStub("7a_BoneDesert_HurryUp.mus") == "play(\"7a_BoneDesert_HurryUp.mus\", 1) wait() wait() wait()",
          "the stub takes the game's longest name");
}

// The stub's data starts at a word, and its loop of frames follows the play routine's call.
void TestStubLayout()
{
    const KrawallProfile profile = TestProfile();

    const twosf::rip::KrawallStub stub = twosf::rip::BuildKrawallStub(profile, "1_Menu.mus");

    Check(stub.stub.data_offset % 4 == 0, "the data start at a word");
    Check(stub.stub.data_offset + twosf::rip::kKrawallNameBytes == stub.stub.bytes.size(), "the name ends the stub");
    Check(stub.frames_offset > 0 && stub.frames_offset < stub.stub.data_offset, "the loop of frames is in the code");
}

// A name of kKrawallNameBytes bytes or more has no room for its zero.
void TestLongName()
{
    const std::string longest(twosf::rip::kKrawallNameBytes - 1, 'A');
    const std::string too_long(twosf::rip::kKrawallNameBytes, 'A');
    const KrawallProfile profile = TestProfile();
    twosf::rip::SetImage set;
    set.data = 0x40;

    bool stub_refused = false;
    try
    {
        twosf::rip::BuildKrawallStub(profile, too_long);
    }
    catch (const std::invalid_argument&)
    {
        stub_refused = true;
    }
    bool block_refused = false;
    try
    {
        twosf::rip::KrawallMiniBlock(set, too_long);
    }
    catch (const std::invalid_argument&)
    {
        block_refused = true;
    }

    Check(RunStub(longest) == "play(\"" + longest + "\", 1) wait() wait() wait()", "a name of 31 bytes");
    Check(stub_refused && block_refused, "a name of 32 bytes is refused");
}

// A mini writes the whole of the stub's data: the name, then zeros over the rest of the library's name.
void TestMiniBlock()
{
    twosf::rip::SetImage set;
    set.data = 0x40;

    const twosf::Block block = twosf::rip::KrawallMiniBlock(set, "2_EggIsland.mus");

    std::vector<uint8_t> expected(twosf::rip::kKrawallNameBytes, 0);
    const std::string name = "2_EggIsland.mus";
    std::memcpy(expected.data(), name.data(), name.size());
    Check(block == twosf::Block{0x40, expected}, "the block is the name in the whole of the stub's data");
}

} // namespace

int main()
{
    TestStub();
    TestStubLayout();
    TestLongName();
    TestMiniBlock();

    return xsflib::testing::Summary("krawall_set");
}
