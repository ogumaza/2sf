// SPDX-License-Identifier: MIT

// 2sfrip's rip of a game on DSE, Procyon Studio's sound driver (rip/dse_set.h): the songs of the set, the confirmation
// of every mini on ntdlib's DS, the lengths, the tags and the files.

#pragma once

#include <string>

#include "ntdlib/ntr/rom.h"
#include "xsflib/cli/rip.h"
#include "xsflib/known_bugs.h"

namespace twosf::tools
{

// Rips `rom`, read from `input`, into a set of its music. `effects` adds the streams of sound effects
// (rip::DseStreamKind::effects). 2sfrip doesn't rip the sequenced sound effects of a game on DSE yet. The set's code
// plays the fixes of the known bugs of DSE's driver that `bugs` doesn't play (rip::MakeDseSet). Returns 1 if the rip
// fails, or 0.
int RipDse(const std::string& input, const ntdlib::ntr::Rom& rom, const xsflib::cli::RipOptions& o, bool effects,
           xsflib::KnownBugs bugs, xsflib::cli::FileNameRegistries& names);

} // namespace twosf::tools
