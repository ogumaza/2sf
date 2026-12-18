// SPDX-License-Identifier: MIT

// 2sfrip's rip of a game on Amaze Entertainment's module player (rip/amaze_set.h): the pieces of the set in the states
// in which the game starts them, the card pages that their runs read, the start of every mini on ntdlib's DS, the
// lengths from ntdlib's walk of each piece, the tags and the files.

#pragma once

#include <string>

#include "ntdlib/ntr/rom.h"
#include "xsflib/cli/rip.h"

namespace twosf::tools
{

// Rips `rom`, read from `input`, into a set of its music: a mini for each state of each music number
// (ntdlib::amaze::StartsOf), by number, each number's first state first, titled "Song N" with the state's suffix. The
// game's sound effects are waves that no sequence plays, and the set leaves them out: `effects` only prints a warning.
// Returns 1 if the rip fails, or 0.
int RipAmaze(const std::string& input, const ntdlib::ntr::Rom& rom, const xsflib::cli::RipOptions& o, bool effects,
             xsflib::cli::FileNameRegistries& names);

} // namespace twosf::tools
