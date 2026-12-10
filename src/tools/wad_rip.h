// SPDX-License-Identifier: MIT

// 2sfrip's rip of a game that plays its music as streams from ROM.TOC and ROM.WAD on its stream manager
// (rip/wad_set.h): the streams of the set, the start of every mini on ntdlib's DS, the lengths from each stream's pass,
// the tags and the files.

#pragma once

#include <string>

#include "ntdlib/ntr/rom.h"
#include "xsflib/cli/rip.h"

namespace twosf::tools
{

// Rips `rom`, read from `input`, into a set of its streams: a mini for each radio station, in the order of the game's
// table of stations, titled "Station N", then a mini for each other stream that the game plays at the music's volume,
// titled with rip::SongLabel. With `effects`, a mini for each other stream follows, titled "Effect N". Returns 1 if
// the rip fails, or 0.
int RipWadStreams(const std::string& input, const ntdlib::ntr::Rom& rom, const xsflib::cli::RipOptions& o, bool effects,
                  xsflib::cli::FileNameRegistries& names);

} // namespace twosf::tools
