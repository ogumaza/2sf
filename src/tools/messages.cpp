// SPDX-License-Identifier: MIT

#include "tools/messages.h"

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "xsflib/cli/rip.h"
#include "xsflib/cli/streams.h"
#include "xsflib/known_bugs.h"
#include "xsflib/text.h"

namespace twosf::tools
{

int Refuse(const std::string& input, const std::string& why)
{
    std::fprintf(stderr, "error: %s: %s\n", input.c_str(), why.c_str());

    return 1;
}

std::string FailedMinis(std::size_t failed, std::size_t minis, std::string_view verb, std::string_view object,
                        std::string_view kind)
{
    const std::string one(kind);
    return std::to_string(failed) + " of " + xsflib::Counted(minis, one, one + "s") + " " +
           xsflib::Plural(failed, "doesn't", "don't") + " " + std::string(verb) + " " +
           xsflib::Plural(failed, "its", "their") + " " + std::string(object) + " on the DS";
}

int RefuseGame(const std::string& input, const std::string& why)
{
    return Refuse(input, "2sfrip can't rip this game: " + why);
}

void ReportFixedBugs(std::span<const xsflib::KnownBug> fixed, const xsflib::KnownBugs& bugs, std::string_view why)
{
    for (const xsflib::KnownBug& bug : fixed)
    {
        std::fprintf(xsflib::cli::Progress(), "fixed: %.*s\n", static_cast<int>(bug.description.size()),
                     bug.description.data());
    }
    if (bugs != xsflib::KnownBugs() && fixed.empty())
    {
        std::fprintf(stderr, "warning: --fix-driver-bugs changes nothing: %.*s\n", static_cast<int>(why.size()),
                     why.data());
    }
}

rip::BootProgress ReportGameBoots(std::size_t boots)
{
    std::fprintf(xsflib::cli::Progress(), "booting the game to the hook (%s)\n",
                 xsflib::Counted(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots, xsflib::cli::Progress());
}

void WarnEffectsNotSequenced(bool effects, const xsflib::cli::RipOptions& o)
{
    if (effects && !o.bgm)
    {
        std::fprintf(stderr,
                     "warning: --effects adds nothing: this game's sound effects are waves that no sequence plays\n");
    }
}

rip::BootProgress ReportMainLoopBoots(std::size_t boots)
{
    std::fprintf(xsflib::cli::Progress(), "booting the game and the library to the main loop (%s)\n",
                 xsflib::Counted(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots, xsflib::cli::Progress());
}

rip::BootProgress ReportLibraryBoots(std::size_t boots, std::string_view program)
{
    const std::string of = program.empty() ? "" : " of " + std::string(program);
    std::fprintf(xsflib::cli::Progress(), "checking the library%s (%s)\n", of.c_str(),
                 xsflib::Counted(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots, xsflib::cli::Progress());
}

} // namespace twosf::tools
