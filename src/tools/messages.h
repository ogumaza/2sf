// SPDX-License-Identifier: MIT

// The messages that 2sfrip's rips of every driver print: a refusal, a count with its noun, the known bugs that a set
// fixes, the lines of the long stages, and the minis that fail their runs. RunMiniJobs runs the minis and prints those
// that fail.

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

// `count` and the noun for it, for a message: `one` for a count of 1 and `many` for any other, such as "1 file" or
// "3 files".
std::string CountOf(std::size_t count, std::string_view one, std::string_view many);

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
