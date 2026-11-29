// SPDX-License-Identifier: MIT

#include "rip/krawall_set.h"

#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/arm/assembler.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"

#include "rip/arm_code.h"
#include "rip/boots.h"

namespace twosf::rip
{

namespace
{

namespace arm = ntdlib::arm;

// The time within which the play routine returns to the stub after the boot, and the time within which the stream's
// callback runs after that.
constexpr uint64_t kReturnLimitSeconds = 10;
constexpr uint64_t kCallLimitSeconds = 1;

void CheckName(std::string_view name)
{
    if (name.size() >= kKrawallNameBytes)
    {
        throw std::invalid_argument("the music file's name " + std::string(name) + " is longer than the stub's " +
                                    std::to_string(kKrawallNameBytes - 1) + " bytes");
    }
}

} // namespace

KrawallStub BuildKrawallStub(const KrawallProfile& profile, std::string_view name)
{
    CheckName(name);

    arm::ArmAssembler a(profile.game.main_loop.address);
    const int data = a.NewLabel();
    const int frame = a.NewLabel();

    // The play routine (name, 1): a piece in loop mode, as the game plays every piece.
    a.LoadAddress(0, data);
    a.Mov(1, 1);
    CallOnArm9(a, profile.row.play_music);

    // Each frame, the wait for the vertical blank.
    a.Bind(frame);
    CallOnArm9(a, profile.wait_vblank);
    a.B(frame);

    a.Pool();
    a.Bind(data);
    EmitWords(a, TextField(name, kKrawallNameBytes));

    KrawallStub stub;
    stub.stub.data_offset = a.Address(data) - profile.game.main_loop.address;
    stub.frames_offset = a.Address(frame) - profile.game.main_loop.address;
    stub.stub.bytes = a.Finish();

    return stub;
}

Block KrawallMiniBlock(const SetImage& set, std::string_view name)
{
    CheckName(name);

    return {set.data, TextField(name, kKrawallNameBytes)};
}

double RunKrawallStart(std::span<const uint8_t> image, const KrawallProfile& profile, const KrawallStub& stub,
                       const ntdlib::ntr::BackupMemory& backup)
{
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const auto machine = std::make_unique<ntdlib::ntr::Machine>(rom, backup);
    std::vector<ntdlib::ntr::SoundOutput> sound;
    machine->Arm9().SetStopAddress(profile.game.main_loop.address + stub.frames_offset);
    if (!machine->Run(kReturnLimitSeconds * ntdlib::ntr::kSystemClockHz, sound))
    {
        throw std::runtime_error("the play routine doesn't return within " + std::to_string(kReturnLimitSeconds) +
                                 " seconds of the boot");
    }

    machine->Arm9().SetStopAddress(profile.row.stream_callback);
    if (!machine->Run(machine->Clock() + kCallLimitSeconds * ntdlib::ntr::kSystemClockHz, sound))
    {
        throw std::runtime_error("the stream's callback doesn't run within " + std::to_string(kCallLimitSeconds) +
                                 " second of the play routine's return");
    }

    return ClockMs(machine->Clock());
}

} // namespace twosf::rip
