// SPDX-License-Identifier: MIT

// The parts of a set for a game on a DS build of Krawall (rip/profile.h, KrawallProfile): the stub, the minis' blocks
// and the start of a mini's piece on ntdlib's DS.
//
// The stub replaces the game's main loop (rip/set.h). It calls the game's routine that plays a music file with the name
// in its data and a loop of 1, as the game does for every piece. The routine stops the music, loads the file and its
// samples, and starts the module. The stub then waits for each frame. The SDK's stream calls the stream's callback
// for each half of its buffers, and the callback runs the mixer and the player. A mini writes the name of its music
// file over the stub's data.

#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "ntdlib/ntr/machine.h"

#include "rip/profile.h"
#include "rip/set.h"
#include "twosf/twosf_file.h"

namespace twosf::rip
{

// The size of the stub's data: a music file's name, such as "2a_EggIsland_HurryUp.mus", and the zero after it.
constexpr uint32_t kKrawallNameBytes = 32;

// The stub of a game on Krawall, and where its loop of frames is from its start: the stub reaches it once the play
// routine returns.
struct KrawallStub
{
    Stub stub;
    uint32_t frames_offset = 0;
};

// Assembles the stub of `profile` with the music file `name` in its data. Throws std::invalid_argument for a name of
// kKrawallNameBytes bytes or more.
KrawallStub BuildKrawallStub(const KrawallProfile& profile, std::string_view name);

// The block of the mini that plays the music file `name`: the whole of the stub's data, the name and zeros after it.
// Throws std::invalid_argument for a name of kKrawallNameBytes bytes or more.
Block KrawallMiniBlock(const SetImage& set, std::string_view name);

// Boots `image`, a set's image with a mini in place, with `backup` in its card, until the stub's play routine returns
// and the stream's callback runs after it. Returns the milliseconds from the boot to that call of the callback: the
// model of the player (krawall::NtrPlayer) runs its first frame there. `stub` is the stub that the set's library has.
// Throws std::runtime_error when the routine doesn't return within 10 seconds of the boot, or the callback doesn't run
// within a second after it.
double RunKrawallStart(std::span<const uint8_t> image, const KrawallProfile& profile, const KrawallStub& stub,
                       const ntdlib::ntr::BackupMemory& backup = {});

} // namespace twosf::rip
