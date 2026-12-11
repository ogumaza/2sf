// SPDX-License-Identifier: MIT

#include "tools/wad_rip.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <map>
#include <optional>
#include <ranges>
#include <regex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound_routines.h"
#include "ntdlib/rockstar/streams.h"
#include "ntdlib/rockstar/wad.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/rip/length.h"

#include "rip/boots.h"
#include "rip/library_name.h"
#include "rip/profile.h"
#include "rip/stream_set.h"
#include "rip/wad_set.h"
#include "tools/hook_library.h"
#include "tools/messages.h"
#include "tools/set_files.h"

namespace twosf::tools
{

namespace
{

namespace ntr = ntdlib::ntr;
namespace rockstar = ntdlib::rockstar;

// A stream of the set.
struct Job
{
    uint32_t stream = 0;
    std::string label;
    rockstar::StreamRecord record;
    rockstar::StreamPass pass;
    double start_ms = 0;
    std::optional<xsflib::rip::Timing> timing;
    bool effect = false;
    std::optional<std::string> error; // why the mini's run on the DS fails
};

// The streams of the set, in its order: the stations in the table's order, the other streams at the music's volume,
// then with `effects` the rest. --only picks among them by label.
std::vector<Job> StreamJobs(const std::vector<rockstar::StreamRecord>& records, const std::vector<uint32_t>& stations,
                            const std::vector<bool>& music, bool effects, const xsflib::cli::RipOptions& o)
{
    std::vector<Job> jobs;
    const auto add = [&](uint32_t stream, std::string label, bool effect)
    {
        if (std::regex_search(label, o.only))
        {
            jobs.push_back({.stream = stream,
                            .label = std::move(label),
                            .record = records[stream],
                            .pass = rockstar::PassOf(records[stream]),
                            .effect = effect});
        }
    };

    for (std::size_t i = 0; i < stations.size(); i++)
    {
        add(stations[i], "Station " + std::to_string(i + 1), false);
    }
    for (const bool wanted_music : {true, false})
    {
        if (!wanted_music && (!effects || o.bgm))
        {
            break;
        }
        for (uint32_t stream = 0; stream < records.size(); stream++)
        {
            if (music[stream] == wanted_music && std::ranges::find(stations, stream) == stations.end())
            {
                add(stream, rip::SongLabel(stream, wanted_music), !wanted_music);
            }
        }
    }

    return jobs;
}

// The bytes of `job`'s stream that its pass reads, from the stream's offset in the stream file `file`: the pass's
// bytes, or the stream's sectors where they're more. A stream of PCM shorter than a chunk reads past its size.
std::span<const uint8_t> StreamBytes(std::span<const uint8_t> file, const Job& job)
{
    const uint32_t bytes = std::max({job.pass.bytes, job.record.size, job.record.sector_size});
    const uint32_t start = std::min<uint32_t>(job.record.offset, static_cast<uint32_t>(file.size()));

    return file.subspan(start, std::min<std::size_t>(bytes, file.size() - start));
}

// The block of `job`'s second library: the bytes of its stream (StreamBytes) at their place in the library's image,
// `streams` the stream file's place there.
Block StreamBlock(std::span<const uint8_t> file, const rockstar::WadPlace& streams, const Job& job)
{
    const std::span<const uint8_t> bytes = StreamBytes(file, job);

    return {streams.image_offset + job.record.offset, {bytes.begin(), bytes.end()}};
}

// Runs each job's mini on the DS on each of `boots` (rip::RunStreamMiniOnBoots): the checks confirm the set, and the
// run with no backup memory gives the time to the stream's start. After the hook, each card read must reach a range
// that the set keeps (`partial` gives the files that it keeps in part), or the mini's stream in the stream file. The
// stream's channel plays the 8-bit samples that the game decodes from the stream's first chunk. Its
// head is the stream's first samples as ntdlib gives them (rockstar::PlayedSamples): the run checks them. The length
// is two passes of the stream (rip::StreamTiming), at the rate of the channel, and the first sounds come from the
// render of 2sf's player (rip::TimeFromPlayer). Sets the error of each mini that fails.
void RunMinis(const rip::WadStreamProfile& profile, const rip::WadSet& set, std::span<const rip::SetBoot> boots,
              const std::map<uint32_t, rip::FileRanges>& partial, std::span<const uint8_t> file,
              const rockstar::WadPlace& streams, uint32_t wad_id, unsigned threads, std::vector<Job>& jobs)
{
    const ntr::Rom set_rom = ntr::Rom::Parse(set.image);
    const auto analyze = [&](Job& job)
    {
        std::vector<uint8_t> image = set.image;
        for (const Block& block :
             {Block{set.start_word, rip::WadStartWords(profile, job.stream)}, StreamBlock(file, streams, job)})
        {
            std::ranges::copy(block.data, image.begin() + block.offset);
        }

        const std::span<const uint8_t> bytes = StreamBytes(file, job);
        rip::StreamTarget target;
        rip::StreamSegment& segment = target.segments.emplace_back();
        segment.file_start = streams.image_offset + job.record.offset;
        segment.file_end = segment.file_start + static_cast<uint32_t>(bytes.size());
        // The channel plays 8-bit PCM from its buffer: the head is the stream's first samples, as stored and as decoded.
        const std::vector<int8_t> played = rockstar::PlayedSamples(job.record, bytes, rip::kStreamHeadSamples);
        const std::vector<uint8_t> head(played.begin(), played.end());
        if (std::ranges::all_of(head, [](uint8_t sample) { return sample == 0; }))
        {
            job.error = "the stream starts with silence: its head would match an empty buffer";
            return false;
        }
        segment.heads = {head, head};
        segment.samples = job.pass.samples;
        segment.rate = job.record.rate;
        target.channels = 1;
        target.samples = job.pass.samples;
        target.loop = true;
        target.commands_after_hook = true;
        target.rises_at_start = true; // the update fades a stream in over its first frames
        target.hook = profile.hook.address;

        // The reads of the mini's stream count as kept. The set holds zeros in place of the other streams.
        std::map<uint32_t, rip::FileRanges> kept_ranges = partial;
        const ntr::RomFile& wad = set_rom.Files().at(wad_id);
        xsflib::AddRange(kept_ranges[wad_id], segment.file_start - wad.start, segment.file_end - wad.start);
        const std::vector<std::pair<uint32_t, uint32_t>> kept = rip::KeptRanges(set_rom, kept_ranges);

        rip::StreamMiniResult result = rip::RunStreamMiniOnBoots(std::move(image), boots, target, kept, job.label);
        job.error = std::move(result.error);
        job.start_ms = result.start_ms;
        job.timing = std::move(result.timing);

        return !job.error;
    };

    RunMiniJobs(jobs, threads, analyze);
}

} // namespace

int RipWadStreams(const std::string& input, const ntr::Rom& game, const xsflib::cli::RipOptions& o, bool effects,
                  xsflib::cli::FileNameRegistries& names)
{
    std::string error;
    const rip::WadStreamProfile* profile = rip::FindWadStreamProfile(game, error);
    if (profile == nullptr)
    {
        return RefuseGame(input, error);
    }

    // The game with the profile's patches: the boots and the set start from it.
    const std::vector<uint8_t> patched = rip::PatchedImage(game, profile->patches);
    const ntr::Rom rom = ntr::Rom::Parse(patched);

    // The search of the SDK's routines gives OS_WaitVBlankIntr, a routine without arguments.
    const ntr::LoadedCode arm9 = ntr::Arm9Code(rom);
    const ntr::SoundRoutines routines = ntr::FindSoundRoutines(arm9, rom.Header().arm9.entry);
    if (routines.waits.size() != 1 || !routines.waits.front().arguments.empty())
    {
        return RefuseGame(input, "the search of the game's code doesn't find exactly one OS_WaitVBlankIntr");
    }

    std::optional<rockstar::WadPlace> streams;
    std::vector<rockstar::StreamRecord> records;
    std::vector<uint32_t> stations;
    try
    {
        streams = rockstar::FindWadFile(rom, rockstar::kStreamFile);
        std::optional<std::vector<rockstar::StreamRecord>> table = rockstar::ReadStreamTable(rom);
        if (!streams || !table)
        {
            return RefuseGame(input, "ROM.WAD has no stream file or no stream table");
        }
        records = std::move(*table);
        stations = rip::StationStreams(arm9, *profile, static_cast<uint32_t>(records.size()));
    }
    catch (const std::exception& e)
    {
        return Refuse(input, "2sfrip can't read the streams: " + std::string(e.what()));
    }

    std::fprintf(stderr, "%s: %s, ROM.WAD streams, %zu streams, %zu stations\n", input.c_str(),
                 rip::LibraryBase(profile->game_code).c_str(), records.size(), stations.size());

    // The library keeps ROM.WAD at its size with the ranges that the boots read: the stream file is zeros.
    const ntr::RomFile* wad = rom.Find("ROM.WAD");
    const rip::WadStub stub = rip::BuildWadStub(*profile, routines.waits.front().address);
    const auto image_of = [&](const std::map<uint32_t, std::vector<uint8_t>>& kept)
    {
        return rip::MakeWadSet(rom, *profile, stub, kept).image;
    };
    const std::optional<HookLibrary> library =
        MakeHookLibrary(rom, profile->hook.address, {}, image_of, kStartLimitSeconds, error, {{wad->id, {}}});
    if (!library)
    {
        return RefuseGame(input, error);
    }
    const rip::WadSet set = rip::MakeWadSet(rom, *profile, stub, rip::KeptFiles(rom, library->files, library->partial));
    const ntr::Rom set_rom = ntr::Rom::Parse(set.image);
    const std::optional<rockstar::WadPlace> set_streams = rockstar::FindWadFile(set_rom, rockstar::kStreamFile);
    if (!set_streams)
    {
        return RefuseGame(input, "the library's ROM.TOC doesn't find the stream file");
    }

    // The game plays the stations and some other streams at the music's volume. Those are the set's music.
    const std::vector<bool> music = rip::MusicVolumeStreams(set.image, *profile, static_cast<uint32_t>(records.size()));
    if (o.list)
    {
        for (const Job& job : StreamJobs(records, stations, music, true, xsflib::cli::RipOptions{}))
        {
            std::printf("%s\n", job.label.c_str());
        }

        std::fflush(stdout);
        return 0;
    }

    std::vector<Job> jobs = StreamJobs(records, stations, music, effects, o);
    if (jobs.empty())
    {
        return Refuse(input, "no stream to rip");
    }

    const std::span<const uint8_t> file = rom.Image().subspan(streams->image_offset, streams->size);
    RunMinis(*profile, set, library->boots, library->partial, file, *set_streams, wad->id, o.jobs, jobs);
    const auto failed = [](const Job& job) { return job.error.has_value(); };
    const auto music_failed = [](const Job& job) { return job.error && !job.effect; };
    if (const auto count = std::ranges::count_if(jobs, music_failed); count > 0)
    {
        return RefuseGame(input, std::to_string(count) + " of " + std::to_string(jobs.size()) +
                                     " minis don't play their stream on the DS");
    }

    // An effect that the checks can't confirm stays out of the set.
    for (const Job& job : jobs | std::views::filter(failed))
    {
        std::fprintf(stderr, "%s: left out of the set\n", job.label.c_str());
    }
    std::erase_if(jobs, failed);
    if (jobs.empty())
    {
        return Refuse(input, "no stream to rip");
    }

    SetParts parts;
    for (const Job& job : jobs)
    {
        MiniSpec& mini = parts.minis.emplace_back();
        mini.title = job.label;
        mini.block = {set.start_word, rip::WadStartWords(*profile, job.stream)};
        mini.libraries = {parts.libraries.size()};
        parts.libraries.push_back({job.label, StreamBlock(file, *set_streams, job)});
        if (o.lengths)
        {
            mini.timing = job.timing;
        }
    }

    return WriteSet(input, rom, set.image, parts, o, names);
}

} // namespace twosf::tools
