// SPDX-License-Identifier: MIT

// The messages that 2sfrip's rips of every driver print: a refusal, the reason of a refusal for failed minis, the known
// bugs that a set fixes, the lines of the long stages, and the minis that fail their runs. RunMiniJobs runs the minis
// and prints those that fail.

#pragma once

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xsflib/cli/length_analysis.h"
#include "xsflib/known_bugs.h"

#include "rip/boots.h"

namespace twosf::tools
{

// Prints the error "error: <input>: <why>". Returns 1, the exit code of a rip that fails.
int Refuse(const std::string& input, const std::string& why);

// Prints the error "error: <input>: 2sfrip can't rip this game: <why>". Returns 1.
int RefuseGame(const std::string& input, const std::string& why);

// The reason of a refusal when `failed` of `minis` minis fail their runs: "3 of 30 minis don't play their song on the
// DS", or "1 of 30 minis doesn't play its song on the DS". `verb` and `object` name the action, such as "play" and
// "song". `kind` names the minis in the singular, such as "stream mini".
std::string FailedMinis(std::size_t failed, std::size_t minis, std::string_view verb, std::string_view object,
                        std::string_view kind = "mini");

// Prints "fixed: <description>" for each of `fixed`, the known bugs that a set fixes. When `bugs` asks for fixes and
// `fixed` is empty, prints the warning that --fix-driver-bugs changes nothing, with `why`.
void ReportFixedBugs(std::span<const xsflib::KnownBug> fixed, const xsflib::KnownBugs& bugs,
                     std::string_view why = "this game takes no fix");

// Prints "booting the game to the hook (4 boots)": the line before the boots that start a rip, with their count. The
// boots take seconds, and the line shows what runs meanwhile. Returns the progress of the boots (rip::BootProgress).
[[nodiscard]] rip::BootProgress ReportGameBoots(std::size_t boots);

// Prints "booting the game and the library to the main loop (8 boots)": the line before the boots that make a set
// whose stub replaces the main loop, with their count. Returns the progress of the boots.
[[nodiscard]] rip::BootProgress ReportMainLoopBoots(std::size_t boots);

// Prints "checking the library (8 boots)", or "checking the library of <program> (8 boots)" when `program` isn't empty:
// the line before the boots that check a library against the full image, with their count. Returns the progress of
// the boots.
[[nodiscard]] rip::BootProgress ReportLibraryBoots(std::size_t boots, std::string_view program = {});

// Prints the error of each of `jobs` that has one, after the job's label. A job has a `label` and an optional `error`.
// Returns the number of jobs with an error.
template <typename Job>
std::size_t ReportFailures(const std::vector<Job>& jobs)
{
    std::size_t failed = 0;
    for (const Job& job : jobs)
    {
        if (job.error)
        {
            std::fprintf(stderr, "%s: %s\n", job.label.c_str(), job.error->c_str());
            failed++;
        }
    }

    return failed;
}

// Runs `analyze` on each of `jobs` on `threads` threads, as xsflib::cli::AnalyzeLengths does, with the progress line
// "ran". Then prints the error of each job that has one (ReportFailures). Returns the number of jobs with an error.
template <typename Job, typename Analyze>
std::size_t RunMiniJobs(std::vector<Job>& jobs, unsigned threads, const Analyze& analyze)
{
    xsflib::cli::AnalysisSettings analysis;
    analysis.progress = "ran";
    xsflib::cli::AnalyzeLengths(jobs, threads, analyze, analysis);

    return ReportFailures(jobs);
}

} // namespace twosf::tools
