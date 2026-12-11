// SPDX-License-Identifier: MIT

#include "tools/krawall_rip.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>
#include <regex>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/krawall/ntr.h"
#include "ntdlib/krawall/walk.h"
#include "ntdlib/ntr/machine.h"
#include "xsflib/player/track_length.h"
#include "xsflib/rip/length.h"

#include "rip/boots.h"
#include "rip/krawall_set.h"
#include "rip/library_name.h"
#include "rip/mini_render.h"
#include "rip/profile.h"
#include "rip/set.h"
#include "tools/messages.h"
#include "tools/set_files.h"

namespace twosf::tools
{

namespace
{

namespace krawall = ntdlib::krawall;
namespace ntr = ntdlib::ntr;

// The milliseconds of one of the mixer's samples at the DS's rate.
constexpr double kSampleMs = 1000.0 / krawall::kNtrOutputRate;

// A music file of the set.
struct Job
{
    krawall::NtrMusicFile file;
    std::string label; // the file's name without its extension
    std::optional<xsflib::rip::Timing> timing;
    std::optional<std::string> error; // why the mini's start on the DS fails
};

// The music files in the order of FindNtrMusicFiles. --only picks among them by label.
std::vector<Job> MusicJobs(const std::vector<krawall::NtrMusicFile>& files, const xsflib::cli::RipOptions& o)
{
    std::vector<Job> jobs;
    for (const krawall::NtrMusicFile& file : files)
    {
        if (std::regex_search(file.name, o.only))
        {
            jobs.push_back({.file = file, .label = file.name});
        }
    }

    return jobs;
}

// The first of the model's samples that isn't 0 on either side, from the player's start, or nothing within
// xsflib::player::kMaxLeadMs.
std::optional<uint64_t> FirstModelSample(const krawall::NtrImage& image)
{
    krawall::NtrPlayer player(image.View(), image.info, image.info.songs[0]);
    player.MixOutput(true);
    const auto most = static_cast<uint64_t>(xsflib::player::kMaxLeadMs / kSampleMs);
    uint64_t start = 0;
    while (player.Playing() && start < most)
    {
        player.Frame();

        for (std::size_t i = 0; i < player.LeftOutput().size(); i++)
        {
            if (player.LeftOutput()[i] != 0 || player.RightOutput()[i] != 0)
            {
                return start + i;
            }
        }

        start += player.LeftOutput().size();
    }

    return std::nullopt;
}

// The timing of the piece in `image` from ntdlib's walk (krawall::MeasurePiece), counted from the player's start: the
// intro and two passes of the loop, then the fade. A piece that stops ends at its last tick. The model's first sample
// that isn't 0 is the analysis's first sample: the render's must come within rip::kRenderModelMs of it.
xsflib::rip::Timing MeasureJob(const krawall::NtrImage& image)
{
    const xsflib::rip::LengthRules rules;
    krawall::NtrPlayer player(image.View(), image.info, image.info.songs[0]);
    const auto most_samples = static_cast<uint64_t>(rules.max_ms / kSampleMs);
    const krawall::PieceLength length = krawall::MeasurePiece(player, most_samples);

    xsflib::rip::Timing timing;
    if (length.pass != 0)
    {
        constexpr auto kPasses = static_cast<uint64_t>(xsflib::rip::kLengthLoops);
        timing = xsflib::rip::PassesAt(length.intro + kPasses * length.pass, length.pass, kSampleMs, rules.fade_ms);
    }
    else if (length.stopped)
    {
        timing = xsflib::rip::EndAt(length.intro, kSampleMs);
    }
    else if (length.cut_off)
    {
        timing = {.length_ms = static_cast<long long>(rules.max_ms),
                  .fade_ms = static_cast<long long>(rules.fade_ms),
                  .at_limit = true};
    }
    else
    {
        throw std::runtime_error("the model of the player plays no tick");
    }

    if (const std::optional<uint64_t> first = FirstModelSample(image))
    {
        timing.first_sample_ms = std::llround(static_cast<double>(*first) * kSampleMs);
    }

    return timing;
}

// Starts each job's mini on the DS on each of the library's boots, and times it. The start comes from the run with no
// backup memory: the model's first frame is the stream's first call of its callback after the play routine returns,
// and the half of the buffers that the call fills plays after the other half. On 2sf's player, the first sample that
// isn't 0 then comes 0.79 ms before the model's in every piece of M&M's Break 'Em. The length comes from the walk, and
// the first sounds from the render of 2sf's player (rip::TimeFromPlayer). Returns the number of minis that fail.
std::size_t RunMinis(const ntr::Rom& rom, const rip::KrawallProfile& profile, const rip::KrawallStub& stub,
                     const rip::MainLoopSet& library, unsigned threads, std::vector<Job>& jobs)
{
    const krawall::NtrLayout layout = krawall::DefaultNtrLayout(rom, profile.row);
    const auto analyze = [&](Job& job)
    {
        std::vector<uint8_t> image = library.set.image;
        const Block block = rip::KrawallMiniBlock(library.set, job.file.file_name);
        std::ranges::copy(block.data, image.begin() + block.offset);

        double start_ms = 0;
        try
        {
            for (std::size_t i = 0; i < library.backups.size(); i++)
            {
                const auto run_start = [&]
                {
                    return rip::RunKrawallStart(image, profile, stub, library.backups[i]);
                };
                const double first_call_ms = rip::RunOnBoot(library.backups[i], run_start);
                if (i == 0)
                {
                    start_ms = first_call_ms + krawall::kNtrFrameSamples * kSampleMs;
                }
            }
        }
        catch (const std::exception& e)
        {
            job.error = e.what();
            return false;
        }

        try
        {
            const krawall::NtrImage piece = krawall::BuildNtrImage(rom, profile.row, rom.FileData(job.file.id), layout);
            xsflib::rip::Timing timing = MeasureJob(piece);
            rip::PrintRenderReport(job.label, rip::TimeFromPlayer(std::move(image), start_ms, job.label, timing));
            job.timing = timing;
        }
        catch (const std::exception& e)
        {
            std::fprintf(stderr, "warning: %s: %s\n", job.label.c_str(), e.what());
        }

        return true;
    };
    return RunMiniJobs(jobs, threads, analyze);
}

} // namespace

int RipKrawall(const std::string& input, const ntr::Rom& rom, const xsflib::cli::RipOptions& o, bool effects,
               xsflib::cli::FileNameRegistries& names)
{
    std::string error;
    const std::optional<rip::KrawallProfile> profile = rip::FindKrawallProfile(rom, error);
    if (!profile)
    {
        return RefuseGame(input, error);
    }

    const std::vector<krawall::NtrMusicFile> files = krawall::FindNtrMusicFiles(rom);
    std::fprintf(stderr, "%s: %s version %d, Krawall, %zu music files\n", input.c_str(),
                 rip::LibraryBase(profile->game.game_code).c_str(), profile->row.version, files.size());
    if (o.list)
    {
        for (const krawall::NtrMusicFile& file : files)
        {
            std::printf("%s\n", file.name.c_str());
        }

        std::fflush(stdout);
        return 0;
    }

    if (effects && !o.bgm)
    {
        std::fprintf(stderr,
                     "warning: --effects adds nothing: this game's sound effects are waves that no sequence plays\n");
    }

    std::vector<Job> jobs = MusicJobs(files, o);
    if (jobs.empty())
    {
        return Refuse(input, "no music file to rip");
    }

    // The library plays the first music file. The game and the library boot on each backup memory.
    const rip::KrawallStub stub = rip::BuildKrawallStub(*profile, files.front().file_name);
    std::optional<rip::MainLoopSet> library;
    {
        rip::BootProgress progress = ReportMainLoopBoots(2 * rip::BootBackups(rom.Header().game_code).size());
        library = rip::MakeMainLoopSet(rom, profile->game, stub.stub, error, &progress);
    }
    if (!library)
    {
        return Refuse(input, error);
    }

    const std::size_t failed = RunMinis(rom, *profile, stub, *library, o.jobs, jobs);
    if (failed > 0)
    {
        return RefuseGame(input, std::to_string(failed) + " of " + std::to_string(jobs.size()) +
                                     " minis don't start their piece on the DS");
    }

    std::vector<MiniSpec> minis;
    for (const Job& job : jobs)
    {
        MiniSpec& mini = minis.emplace_back();
        mini.title = job.label;
        mini.block = rip::KrawallMiniBlock(library->set, job.file.file_name);
        if (o.lengths)
        {
            mini.timing = job.timing;
        }
    }

    return WriteSet(input, rom, library->set.image, {.minis = std::move(minis)}, o, names);
}

} // namespace twosf::tools
