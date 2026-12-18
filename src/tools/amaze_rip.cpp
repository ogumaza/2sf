// SPDX-License-Identifier: MIT

#include "tools/amaze_rip.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/amaze/game.h"
#include "ntdlib/amaze/run.h"
#include "ntdlib/amaze/sound_data.h"
#include "ntdlib/amaze/starts.h"
#include "ntdlib/amaze/walk.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/compact_image.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/cli/streams.h"
#include "xsflib/rip/length.h"
#include "xsflib/text.h"

#include "rip/amaze_set.h"
#include "rip/boots.h"
#include "rip/library_name.h"
#include "rip/mini_render.h"
#include "rip/profile.h"
#include "tools/hook_library.h"
#include "tools/messages.h"
#include "tools/set_files.h"

namespace twosf::tools
{

namespace
{

namespace amaze = ntdlib::amaze;
namespace ntr = ntdlib::ntr;

// The milliseconds of a cycle of the DS's system clock, the step of the timings: a tick of the player is no whole
// number of vertical blanks.
constexpr double kCycleMs = 1000.0 / ntr::kSystemClockHz;

// The seconds from the boot within which a piece's walk must reach its first tick.
constexpr double kFirstTickLimitSeconds = 30.0;

// The file of the game's level data.
constexpr const char* kLevelDataPath = "rom.bin";

// A state of a music number in the set.
struct Job
{
    amaze::PieceStart start;
    std::string label;                        // "Song N" and the state's suffix
    rip::FileRanges reads;                    // the ranges of SoundData.rom that the piece's run reads
    std::optional<amaze::PieceLength> length; // from the walk of the piece on the full image
    std::optional<xsflib::rip::Timing> timing;
    std::optional<std::string> error;
};

// The stub's words of `start`.
amaze::StubWords WordsOf(const amaze::PieceStart& start)
{
    return {.number = start.number, .section = start.section, .level = start.level};
}

// The states in the order of StartsOf. --only picks among them by label.
std::vector<Job> PieceJobs(const std::vector<amaze::PieceStart>& starts, const xsflib::cli::RipOptions& o)
{
    std::vector<Job> jobs;
    for (const amaze::PieceStart& start : starts)
    {
        std::string label = rip::SongLabel(start.number, true) + start.suffix;
        if (std::regex_search(label, o.only))
        {
            jobs.push_back({.start = start, .label = std::move(label)});
        }
    }

    return jobs;
}

// Cycles of the system clock from vertical blanks, rounded.
uint64_t CyclesOf(double vblanks)
{
    return static_cast<uint64_t>(std::llround(vblanks * static_cast<double>(ntr::kFrameCycles)));
}

// The timing of `length`, counted from the piece's first tick: the intro and two passes of the loop, then the fade. A
// piece that ends ends at its last tick. 2sf's player then gives the last sound (rip::TimeFromPlayer).
xsflib::rip::Timing TimingOf(const amaze::PieceLength& length)
{
    const xsflib::rip::LengthRules rules;
    if (length.pass != 0)
    {
        constexpr auto kPasses = static_cast<double>(xsflib::rip::kLengthLoops);
        return xsflib::rip::PassesAt(CyclesOf(length.intro + kPasses * length.pass), CyclesOf(length.pass), kCycleMs,
                                     rules.fade_ms);
    }
    if (length.ended)
    {
        return xsflib::rip::EndAt(CyclesOf(length.intro), kCycleMs);
    }
    if (length.cut_off)
    {
        return {.length_ms = static_cast<long long>(rules.max_ms),
                .fade_ms = static_cast<long long>(rules.fade_ms),
                .at_limit = true};
    }

    throw std::runtime_error("the piece plays no tick");
}

// Walks each job's piece on `full`, the set's image with every file, on the boot with no backup memory: its length
// (amaze::MeasurePiece) and the card pages of `sound_data`, SoundData.rom, that the run reads. The library keeps
// those pages. Returns the number of jobs that fail.
std::size_t MeasureJobs(std::span<const uint8_t> full, const rip::AmazeProfile& profile, const ntr::RomFile& sound_data,
                        unsigned threads, std::vector<Job>& jobs)
{
    const ntr::Rom rom = ntr::Rom::Parse(full);
    const xsflib::rip::LengthRules rules;
    const auto most = static_cast<uint64_t>((kFirstTickLimitSeconds + rules.max_ms / 1000.0) * rip::kVBlankHz);
    const auto measure = [&](Job& job)
    {
        try
        {
            amaze::Run run(rom, *profile.game, WordsOf(job.start));
            run.Machine().on_card_read = [&](uint32_t address, uint32_t bytes)
            {
                const uint32_t first = std::max(address, sound_data.start);
                const uint32_t end = std::min(address + bytes, sound_data.end);
                if (first < end)
                {
                    rip::AddCardPages(job.reads, sound_data, first - sound_data.start, end - sound_data.start);
                }
            };
            job.length = amaze::MeasurePiece(run, most);
        }
        catch (const std::exception& e)
        {
            job.error = e.what();
        }

        return false;
    };

    return RunMiniJobs(jobs, threads, measure);
}

// Runs each job's mini on each of `boots`, the library's: the stub plays the job's number from its section, the piece
// starts at its level and sounds, and no card read leaves `kept` (RunAmazeMini, rip::BootsError). The start comes from
// the run with no backup memory: the first tick's clock. The length comes from the walk, and the first sounds from the
// render of 2sf's player (rip::TimeFromPlayer). Returns the number of minis that fail.
std::size_t RunMinis(const rip::AmazeSet& set, const rip::AmazeProfile& profile, std::span<const rip::SetBoot> boots,
                     std::span<const std::pair<uint32_t, uint32_t>> kept, unsigned threads, std::vector<Job>& jobs)
{
    const std::vector<ntr::BackupMemory> backups = rip::BackupsOf(boots);
    const auto analyze = [&](Job& job)
    {
        std::vector<uint8_t> image = set.image;
        const Block block = rip::AmazeMiniBlock(set, WordsOf(job.start));
        std::ranges::copy(block.data, image.begin() + block.offset);

        double start_ms = 0;
        std::vector<rip::BootRun> runs;
        try
        {
            for (const rip::SetBoot& boot : boots)
            {
                const auto run_mini = [&]
                {
                    return rip::RunAmazeMini(image, profile, boot, WordsOf(job.start), kept);
                };
                const rip::AmazeMiniRun run = rip::RunOnBoot(boot.backup, run_mini);
                if (runs.empty())
                {
                    start_ms = run.first_tick_ms;
                }

                runs.push_back(run.boot);
            }
        }
        catch (const std::exception& e)
        {
            job.error = e.what();
            return false;
        }

        job.error = rip::BootsError(backups, runs);
        if (job.error)
        {
            return false;
        }

        const auto measure = [&]
        {
            return TimingOf(*job.length);
        };
        job.timing = rip::MeasuredTiming(std::move(image), start_ms, job.label, measure);

        return true;
    };

    return RunMiniJobs(jobs, threads, analyze);
}

} // namespace

int RipAmaze(const std::string& input, const ntr::Rom& game, const xsflib::cli::RipOptions& o, bool effects,
             xsflib::cli::FileNameRegistries& names)
{
    std::string error;
    const std::optional<rip::AmazeProfile> profile = rip::FindAmazeProfile(game, error);
    if (!profile)
    {
        return RefuseGame(input, error);
    }

    // The game's boots and the set start from the image whose save set-up returns at once.
    const std::vector<uint8_t> boot_image = rip::AmazeBootImage(game, *profile);
    const ntr::Rom rom = ntr::Rom::Parse(boot_image);
    const ntr::RomFile* sound_data = rom.Find(amaze::kSoundDataPath);
    if (sound_data == nullptr)
    {
        return RefuseGame(input, std::string("it has no ") + amaze::kSoundDataPath);
    }

    std::vector<amaze::PieceStart> starts;
    try
    {
        const amaze::SoundData data(rom.FileData(sound_data->id));
        starts = amaze::StartsOf(*profile->game, ntr::Arm9Code(rom), data);
    }
    catch (const std::exception& e)
    {
        return Refuse(input, "2sfrip can't read the music: " + std::string(e.what()));
    }

    // A piece is a music number, and each of its states gets a mini.
    std::set<uint32_t> numbers;
    for (const amaze::PieceStart& start : starts)
    {
        numbers.insert(start.number);
    }

    std::fprintf(xsflib::cli::Progress(), "%s: %s version %d, Amaze Entertainment's module player, %s in %s\n",
                 input.c_str(), rip::LibraryBase(profile->game->code).c_str(), profile->game->version,
                 xsflib::Counted(numbers.size(), "piece", "pieces").c_str(),
                 xsflib::Counted(starts.size(), "state", "states").c_str());

    std::vector<Job> jobs;
    const auto piece_jobs = [&](const xsflib::cli::RipOptions& options)
    {
        return PieceJobs(starts, options);
    };
    if (const std::optional<int> exit_code = StartJobs(input, o, effects, "piece", piece_jobs, jobs))
    {
        return *exit_code;
    }

    // The library's stub plays the game's first state. Each piece's walk on the full image gives its length and the
    // pages of SoundData.rom that it reads.
    const amaze::StubWords library_words = WordsOf(starts.front());
    const auto image_of = [&](const std::map<uint32_t, std::vector<uint8_t>>& files)
    {
        return rip::MakeAmazeSet(rom, *profile, library_words, files).image;
    };
    const std::vector<uint8_t> full = image_of(ntr::WholeFiles(rom, ntr::EveryFile(rom)));
    if (const std::size_t failed = MeasureJobs(full, *profile, *sound_data, o.jobs, jobs); failed > 0)
    {
        return RefuseGame(input, FailedMinis(failed, jobs.size(), "play", "piece", "state"));
    }

    // SoundData.rom stays at its size with the pages that the boots and the pieces read.
    std::map<uint32_t, rip::FileRanges> partial = {{sound_data->id, {}}};
    for (const Job& job : jobs)
    {
        xsflib::AddRanges(partial[sound_data->id], job.reads);
    }

    // Every release's boot reads a little of the level data, rom.bin (19 MB): the library keeps those pages.
    if (const ntr::RomFile* level_data = rom.Find(kLevelDataPath); level_data != nullptr)
    {
        partial[level_data->id] = {};
    }

    const std::optional<HookLibrary> library =
        MakeHookLibrary(rom, profile->game->loop_routine.address, {}, image_of, kStartLimitSeconds, error, partial);
    if (!library)
    {
        return RefuseGame(input, error);
    }

    const rip::AmazeSet set =
        rip::MakeAmazeSet(rom, *profile, library_words, rip::KeptFiles(rom, library->files, library->partial));
    const std::vector<std::pair<uint32_t, uint32_t>> kept =
        rip::KeptRanges(ntr::Rom::Parse(set.image), library->partial);
    if (const std::size_t failed = RunMinis(set, *profile, library->boots, kept, o.jobs, jobs); failed > 0)
    {
        return RefuseGame(input, FailedMinis(failed, jobs.size(), "play", "piece"));
    }

    const auto block_of = [&](const Job& job)
    {
        return rip::AmazeMiniBlock(set, WordsOf(job.start));
    };

    return WriteSet(input, rom, set.image, {.minis = MinisOf(jobs, o.lengths, block_of)}, o, names);
}

} // namespace twosf::tools
