// SPDX-License-Identifier: MIT

// 2sfrip's rip of a game on a DS build of Krawall (rip/krawall_set.h): the music files of the set, the start of every
// mini on ntdlib's DS, the lengths from ntdlib's walk of each piece, the tags and the files.

#pragma once

#include <string>

#include "ntdlib/ntr/rom.h"
#include "xsflib/cli/rip.h"

namespace twosf::tools
{

// Rips `rom`, read from `input`, into a set of its music: a mini for each music file, in the order of
// ntdlib::krawall::FindNtrMusicFiles, titled with the file's name without its extension. The game's sound effects
// are waves that no sequence plays, and the set leaves them out: `effects` only prints a warning. Returns 1 if the rip
// fails, or 0.
int RipKrawall(const std::string& input, const ntdlib::ntr::Rom& rom, const xsflib::cli::RipOptions& o, bool effects,
               xsflib::cli::FileNameRegistries& names);

} // namespace twosf::tools
