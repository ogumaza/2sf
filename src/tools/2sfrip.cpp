// SPDX-License-Identifier: MIT

// 2sfrip: rips a Nintendo DS game's music into a 2SF set: one .2sflib and one .mini2sf for each song. The library is
// the game's cartridge image, cut to what the music reads, with a stub that starts the song whose number the mini
// stores. The game's sound driver plays it.
//
// usage: 2sfrip [options] <image> [<image> ...]

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <optional>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/universomo/formats.h"
#include "ntdlib/universomo/walk.h"
#include "xsflib/binary.h"
#include "xsflib/cli/length_analysis.h"
#include "xsflib/cli/rip.h"
#include "xsflib/cli/streams.h"
#include "xsflib/files.h"
#include "xsflib/known_bugs.h"
#include "xsflib/rip/length.h"

#include "rip/amaze_set.h"
#include "rip/boots.h"
#include "rip/dse_set.h"
#include "rip/library_name.h"
#include "rip/mini_render.h"
#include "rip/profile.h"
#include "rip/set.h"
#include "rip/spd_set.h"
#include "tools/amaze_rip.h"
#include "tools/dse_rip.h"
#include "tools/krawall_rip.h"
#include "tools/messages.h"
#include "tools/sdat_rip.h"
#include "tools/set_files.h"
#include "tools/spd_rip.h"
#include "tools/wad_rip.h"

namespace
{

namespace universomo = ntdlib::universomo;

// The paragraphs of the help that describe the tool.
const std::vector<std::string> kDescription = {
    "Rips each Nintendo DS cartridge image into a .2sflib, a .mini2sf for each song and a playlist, !playlist.m3u. "
    "The library is the game's image, cut to what the music reads, with a stub that starts the song that the mini "
    "names. The game's sound driver plays it.",
    "Games: Beat City (USA), the three Pokémon Mystery Dungeon: Explorers games (USA), Super Princess Peach (USA), "
    "M&M's Break 'Em (USA), the radio stations and music streams of Grand Theft Auto: Chinatown Wars (USA), LEGO Star "
    "Wars II: The Original Trilogy (USA, Europe, Japan), and games "
    "on the SDK's sound archives (SDAT) whose sound routines 2sfrip finds, such as The Legend of Zelda: Phantom "
    "Hourglass (USA), Spirit Tracks (USA, Europe), Four Swords Anniversary Edition (USA, Europe), Pokémon Mystery "
    "Dungeon: Blue Rescue Team (USA), Pokémon Diamond, Pearl, Platinum, HeartGold, SoulSilver, Black, White, Black 2 "
    "and White 2 (USA), Mario Kart DS (USA), and the songs of n-Space's music player in Call of Duty 4: Modern "
    "Warfare (USA) and 007: Blood Stone (USA). 2sfrip runs every mini of a game on the SDK's archives on its model of "
    "the DS, and refuses the game when one fails. Such a set contains the archive's streams too: each stream file "
    "goes in a library of its own. A game that runs only on a DSi runs in the model's DSi mode, and its set plays "
    "only in 2sf's player."};

// The options of 2sfrip that the rip frame doesn't read.
const std::vector<xsflib::cli::HelpOption> kOptions = {
    {"--effects", "rip the sound effects too"},
    {"--stream-files",
     "write the game's stream files (.strm) beside the set, in place of stream minis, and a .txtp for each song that "
     "chains streams. They play at full level"},
    {"--fix-driver-bugs",
     "fix the known bugs of the game's sound driver (default: rip them as the game plays them). The Explorers games "
     "and Nine Hours, Nine Persons, Nine Doors take the fix of DSE's key groups, and Osu! Tatakae! Ouendan 2 the fix "
     "of three streams' rates"},
};

constexpr char kToolName[] = "2sfrip";

struct Options : xsflib::cli::RipOptions
{
    bool effects = false;
    bool stream_files = false;
    xsflib::KnownBugSetting known_bugs = xsflib::KnownBugSetting::kFollowMode; // kFix with --fix-driver-bugs
};

int ParseOption(const std::string& option, const std::function<std::string()>&, Options& o)
{
    if (option == "--effects")
    {
        o.effects = true;
        return 0;
    }

    if (option == "--stream-files")
    {
        o.stream_files = true;
        return 0;
    }

    if (option == "--fix-driver-bugs")
    {
        o.known_bugs = xsflib::KnownBugSetting::kFix;
        return 0;
    }

    return -1;
}

// A song to rip.
struct Job
{
    uint32_t index = 0; // the job's place in the list of jobs, from 1: its song file is songs[index - 1]
    uint32_t song = 0;
    universomo::SoundKind kind = universomo::SoundKind::kMusic;
    bool loops = true;
    std::string label;
    std::optional<xsflib::rip::Timing> timing;
};

const char* KindName(universomo::SoundKind kind)
{
    switch (kind)
    {
    case universomo::SoundKind::kMusic:
        return "music";
    case universomo::SoundKind::kLoopedEffect:
        return "looped effect";
    case universomo::SoundKind::kEffect:
    default:
        return "effect";
    }
}

std::span<const uint8_t> FileOf(const ntdlib::ntr::Rom& rom, const std::string& path)
{
    const ntdlib::ntr::RomFile* file = rom.Find(path);
    if (file == nullptr)
    {
        throw xsflib::FormatError("the image has no file " + path);
    }

    return rom.FileData(file->id);
}

// The songs in the order of the set: the music by number, then the effects by number with --effects. --only picks among
// them by label or by "Song N".
std::vector<Job> SongJobs(const std::vector<universomo::Sound>& sounds, const Options& o)
{
    std::vector<uint32_t> order;
    for (const bool music : {true, false})
    {
        for (uint32_t song = 0; song < sounds.size(); ++song)
        {
            if ((sounds[song].kind == universomo::SoundKind::kMusic) == music)
            {
                order.push_back(song);
            }
        }
    }

    std::vector<Job> jobs;
    for (const uint32_t song : order)
    {
        const universomo::Sound& sound = sounds[song];
        const std::string label = twosf::rip::SongLabel(song, sound.kind == universomo::SoundKind::kMusic);
        const std::string number = "Song " + std::to_string(song);
        const bool wanted = sound.kind == universomo::SoundKind::kMusic || (o.effects && !o.bgm);
        if (wanted && (std::regex_search(label, o.only) || std::regex_search(number, o.only)))
        {
            jobs.push_back({uint32_t(jobs.size() + 1), song, sound.kind, sound.loops, label, std::nullopt});
        }
    }

    return jobs;
}

// The timing of song `song` from the boot: the boot to its first tick on the model of the DS, then its intro and two
// passes of its loop, or its end, from the walk. A loop fades over xsflib's fade. The boot has no backup memory. The
// boot with each of `backups` after the first must reach the first tick too. The first sounds, and the end of a song
// that ends, come from the render of 2sf's player (twosf::rip::TimeFromPlayer).
xsflib::rip::Timing SongTiming(const twosf::rip::SetImage& set, const twosf::rip::UniversomoProfile& profile,
                               const universomo::Song& song, const Job& job,
                               std::span<const ntdlib::ntr::BackupMemory> backups)
{
    for (const ntdlib::ntr::BackupMemory& backup : backups.subspan(1))
    {
        const auto first_tick = [&]
        {
            return twosf::rip::FirstTickMs(set, profile, job.song, job.loops, backup);
        };
        twosf::rip::RunOnBoot(backup, first_tick);
    }

    const double first_tick_ms = twosf::rip::FirstTickMs(set, profile, job.song, job.loops);
    const universomo::SongLength length = universomo::MeasureSong(song, job.loops);
    const auto ms = [](uint64_t ticks, double from)
    {
        return static_cast<long long>(from + double(ticks) * 1000.0 / universomo::kTicksPerSecond + 0.5);
    };

    if (!job.loops)
    {
        return {.length_ms = ms(length.intro, first_tick_ms)};
    }

    const xsflib::rip::LoopPass pass{.start_ms = ms(length.intro, first_tick_ms), .length_ms = ms(length.loop, 0.0)};

    return {.length_ms = pass.start_ms + xsflib::rip::kLengthLoops * pass.length_ms,
            .fade_ms = static_cast<long long>(xsflib::rip::LengthRules().fade_ms),
            .loop = pass};
}

int RipInput(const std::string& input, const Options& o, xsflib::cli::FileNameRegistries& names)
{
    std::vector<uint8_t> image;
    if (!xsflib::ReadFile(xsflib::PathFromUtf8(input), image))
    {
        std::fprintf(stderr, "error: can't read %s\n", input.c_str());
        return 1;
    }

    try
    {
        const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
        if (!twosf::rip::SecureAreaDecrypted(rom))
        {
            return twosf::tools::Refuse(input, "the image's secure area is encrypted. Decrypt the image, then rip it.");
        }

        const std::string_view game_code = rom.Header().game_code;
        const bool dse = twosf::rip::ListsDseGame(game_code);
        const bool spd = twosf::rip::ListsSpdGame(game_code);
        const bool krawall = twosf::rip::ListsKrawallGame(game_code);
        const bool wad_streams = twosf::rip::ListsWadStreamGame(game_code);
        const bool amaze = twosf::rip::ListsAmazeGame(game_code);

        // Only the games on DSE and on the SDK's sound archives take fixes of their driver's known bugs. Their rips say
        // whether the game takes one.
        const xsflib::KnownBugs bugs(o.known_bugs, false);
        const bool sdat =
            !dse && !spd && !krawall && !wad_streams && !amaze && !twosf::rip::ListsUniversomoGame(game_code);
        if (!dse && !sdat)
        {
            twosf::tools::ReportFixedBugs({}, bugs);
        }

        if (sdat)
        {
            return twosf::tools::RipSdat(input, rom, o,
                                         {.effects = o.effects, .stream_files = o.stream_files, .bugs = bugs}, names);
        }

        // Only a game on the SDK's sound archive player has stream files to write.
        if (o.stream_files)
        {
            std::fprintf(stderr, "warning: --stream-files writes nothing: the rip has no streams\n");
        }

        if (dse)
        {
            return twosf::tools::RipDse(input, rom, o, o.effects, bugs, names);
        }

        if (spd)
        {
            return twosf::tools::RipSpd(input, rom, o, o.effects, names);
        }

        if (krawall)
        {
            return twosf::tools::RipKrawall(input, rom, o, o.effects, names);
        }

        if (wad_streams)
        {
            return twosf::tools::RipWadStreams(input, rom, o, o.effects, names);
        }

        if (amaze)
        {
            return twosf::tools::RipAmaze(input, rom, o, o.effects, names);
        }

        std::string error;
        const twosf::rip::UniversomoProfile* profile = twosf::rip::FindUniversomoProfile(rom, error);
        if (profile == nullptr)
        {
            return twosf::tools::Refuse(input, error);
        }

        const std::vector<universomo::Sound> sounds =
            universomo::ReadSoundTable(FileOf(rom, std::string(profile->sound_table)));
        std::fprintf(xsflib::cli::Progress(), "%s: %s, Universomo's driver, %zu songs\n", input.c_str(),
                     twosf::rip::LibraryBase(profile->game.game_code).c_str(), sounds.size());
        if (o.list)
        {
            for (uint32_t song = 0; song < sounds.size(); ++song)
            {
                std::printf("%4u  %-13s  %s\n", song, KindName(sounds[song].kind),
                            twosf::rip::SongLabel(song, sounds[song].kind == universomo::SoundKind::kMusic).c_str());
            }

            std::fflush(stdout);
            return 0;
        }

        std::vector<Job> jobs = SongJobs(sounds, o);
        if (jobs.empty())
        {
            return twosf::tools::Refuse(input, "no song to rip");
        }

        // The library, and the boots that the minis run on. The game and the library boot on each backup memory.
        std::optional<twosf::rip::MainLoopSet> library;
        {
            twosf::rip::BootProgress progress =
                twosf::tools::ReportMainLoopBoots(2 * twosf::rip::BootBackups(rom.Header().game_code).size());
            library =
                twosf::rip::MakeMainLoopSet(rom, profile->game, twosf::rip::BuildStub(*profile), error, &progress);
        }
        if (!library)
        {
            return twosf::tools::Refuse(input, error);
        }

        const twosf::rip::SetImage& set = library->set;
        const std::vector<ntdlib::ntr::BackupMemory>& backups = library->backups;

        // Each song's file is read before the analysis. A damaged one then stops the rip.
        std::vector<universomo::Song> songs;
        for (const Job& job : jobs)
        {
            songs.push_back(universomo::ReadSong(FileOf(rom, universomo::SongPath(job.song).substr(1))));
        }

        const auto analyze = [&](Job& job)
        {
            if (!o.lengths)
            {
                return false;
            }

            try
            {
                job.timing = SongTiming(set, *profile, songs[job.index - 1], job, backups);
            }
            catch (const std::exception& e)
            {
                std::fprintf(stderr, "warning: %s: %s\n", job.label.c_str(), e.what());
                return true;
            }

            twosf::rip::SetImage mini = set;
            twosf::rip::SetSong(mini, job.song, job.loops);
            twosf::rip::PrintRenderReport(
                job.label, twosf::rip::TimeFromPlayer(std::move(mini.image), 0.0, job.label, *job.timing));

            return true;
        };
        xsflib::cli::AnalysisSettings analysis;
        analysis.progress = "ran";
        xsflib::cli::AnalyzeLengths(jobs, o.jobs, analyze, analysis);

        // The minis, by the order of the jobs.
        std::vector<twosf::tools::MiniSpec> minis;
        for (const Job& job : jobs)
        {
            minis.push_back(
                {.title = job.label, .block = twosf::rip::MiniBlock(set, job.song, job.loops), .timing = job.timing});
        }

        return twosf::tools::WriteSet(input, rom, set.image, {.minis = std::move(minis)}, o, names);
    }
    catch (const std::exception& e)
    {
        return twosf::tools::Refuse(input, e.what());
    }
}

} // namespace

int main(int argc, char** argv)
{
    xsflib::cli::RipTool<Options> tool;
    tool.name = kToolName;
    tool.version = TWOSF_VERSION;
    tool.suffix = "_2sf";
    tool.description = kDescription;
    tool.input_word = "image";
    tool.sound_word = "song";
    tool.list_help = "the songs";
    tool.only_help = "rip only the songs whose name, such as \"Song 81\" or \"SEQ_12\", or title matches";
    // --no-length only leaves out the tags. The SDK, DSE and SPD rips still run the analysis to find the songs that
    // make no sound. The Krawall and WAD rips still run each mini as their check. Beat City's rip skips the analysis.
    tool.no_length_text = "omit the length and fade tags";
    tool.bgm_help = " (the default)";
    tool.jobs_word = "songs";
    tool.game_default = "the image's name";
    // 2sfby names a person. 2sfrip writes it only when --by gives it. Each mini gets the ripper tag
    // 2sfrip=2sfrip <version>.
    tool.by_defaults_to_tool = false;
    tool.droplet_app = false;
    tool.options = kOptions;
    tool.modes = false;
    tool.archives = false;
    tool.parse_option = ParseOption;
    tool.rip_input = RipInput;

    return xsflib::cli::RunRipTool(tool, argc, argv);
}
