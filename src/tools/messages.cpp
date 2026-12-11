// SPDX-License-Identifier: MIT

#include "tools/messages.h"

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "xsflib/known_bugs.h"

namespace twosf::tools
{

int Refuse(const std::string& input, const std::string& why)
{
    std::fprintf(stderr, "error: %s: %s\n", input.c_str(), why.c_str());

    return 1;
}

int RefuseGame(const std::string& input, const std::string& why)
{
    return Refuse(input, "2sfrip can't rip this game: " + why);
}

std::string CountOf(std::size_t count, std::string_view one, std::string_view many)
{
    return std::to_string(count) + " " + std::string(count == 1 ? one : many);
}

void ReportFixedBugs(std::span<const xsflib::KnownBug> fixed, const xsflib::KnownBugs& bugs, std::string_view why)
{
    for (const xsflib::KnownBug& bug : fixed)
    {
        std::fprintf(stderr, "fixed: %.*s\n", static_cast<int>(bug.description.size()), bug.description.data());
    }
    if (bugs != xsflib::KnownBugs() && fixed.empty())
    {
        std::fprintf(stderr, "warning: --fix-driver-bugs changes nothing: %.*s\n", static_cast<int>(why.size()),
                     why.data());
    }
}

rip::BootProgress ReportGameBoots(std::size_t boots)
{
    std::fprintf(stderr, "booting the game to the hook (%s)\n", CountOf(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots);
}

rip::BootProgress ReportMainLoopBoots(std::size_t boots)
{
    std::fprintf(stderr, "booting the game and the library to the main loop (%s)\n",
                 CountOf(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots);
}

rip::BootProgress ReportLibraryBoots(std::size_t boots, std::string_view program)
{
    const std::string of = program.empty() ? "" : " of " + std::string(program);
    std::fprintf(stderr, "checking the library%s (%s)\n", of.c_str(), CountOf(boots, "boot", "boots").c_str());

    return rip::BootProgress(boots);
}

} // namespace twosf::tools
