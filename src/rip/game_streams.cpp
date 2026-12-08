// SPDX-License-Identifier: MIT

#include "rip/game_streams.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/inis/game.h"
#include "ntdlib/inis/known_bugs.h"
#include "ntdlib/inis/song.h"
#include "ntdlib/nspace/driver.h"
#include "ntdlib/nspace/game.h"
#include "ntdlib/nspace/player.h"
#include "ntdlib/nspace/song.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"
#include "ntdlib/sdat/decode.h"
#include "ntdlib/sdat/formats.h"
#include "xsflib/binary.h"
#include "xsflib/bytes.h"
#include "xsflib/player/track_length.h"
#include "xsflib/text.h"

#include "rip/arm_code.h"
#include "rip/game_start_table.h"

namespace twosf::rip
{

namespace
{

namespace inis = ntdlib::inis;
namespace nspace = ntdlib::nspace;
namespace ntr = ntdlib::ntr;
namespace sdat = ntdlib::sdat;

// A game in the table: its play routine, its frame routine, the number of its first stream, the file of the stream
// records, and the instruction words that FindGameStreams checks before it uses the entry.
struct GameStreamEntry
{
    std::string_view code;
    uint32_t play = 0;
    uint32_t frame = 0;
    uint32_t first_number = 0;
    std::string_view records;
    std::span<const ntr::GameWord> words;
};

// Four Swords Anniversary Edition (USA). The play routine 0x0208D240 compares its number with 490 (the literal at
// 0x0208D4F4, loaded at 0x0208D248) and takes a number from 490 on as a stream. 0x0208D32C and 0x0208D330 add 490 less
// 980 to the number. The result is the stream's index. The routine reads byte 0x12 of the stream's first record
// (0x0208D378): 0 starts one stream object, with the first record. `knife_sound.bin` contains the records.
//
// The play routine loads the stream's whole file. The frame routine 0x0208C534 updates the two stream objects
// (0x0208C048 each), calls the update of the SDK's sound library (0x0208C55C), then checks the objects' channels. The
// game calls it once a frame. A stream in IMA-ADPCM starts its channel in the update of its object.
constexpr std::array kKq9eWords = {
    ntr::GameWord{0x0208D248, 0xE59F12A4}, // ldr r1, [pc, #0x2A4]: 490
    ntr::GameWord{0x0208D4F4, 0x000001EA}, // 490
    ntr::GameWord{0x0208D32C, 0xE2410FF5}, // sub r0, r1, #980
    ntr::GameWord{0x0208D378, 0xE5D00012}, // ldrb r0, [r0, #0x12]
    ntr::GameWord{0x0208C534, 0xE92D4070}, // push {r4, r5, r6, lr}
    ntr::GameWord{0x0208C55C, 0xEB00CB1F}, // bl 0x020BF1E0, the update
};

// The European release (KQ9V): the same code, 0x20 bytes later.
constexpr std::array kKq9vWords = {
    ntr::GameWord{0x0208D268, 0xE59F12A4}, ntr::GameWord{0x0208D514, 0x000001EA}, ntr::GameWord{0x0208D34C, 0xE2410FF5},
    ntr::GameWord{0x0208D398, 0xE5D00012}, ntr::GameWord{0x0208C554, 0xE92D4070}, ntr::GameWord{0x0208C57C, 0xEB00CB1F},
};

constexpr std::array kGameStreamTable = {
    GameStreamEntry{"KQ9E", 0x0208D240, 0x0208C534, 490, "knife_sound.bin", kKq9eWords},
    GameStreamEntry{"KQ9V", 0x0208D260, 0x0208C554, 490, "knife_sound.bin", kKq9vWords},
};

// The records' file: the magic "DtLk", then at 0x10 a table of 4 sections, each with its offset from 0x10 and its size.
// Section 3 contains a pair of records of 0x30 bytes for each stream. The play routine reads the first of a pair when
// its byte 0x12 is 0. The record: the loop's first sample (a word at 0), the samples (a word at 4), the rate in Hz (a
// word at 8), the loop (a byte at 0x14), and the file's name from 0x15, after a backslash.
constexpr std::string_view kRecordsMagic = "DtLk";
constexpr std::size_t kSectionTable = 0x10;
constexpr std::size_t kStreamSection = 3;
constexpr std::size_t kRecordBytes = 0x30;
constexpr std::size_t kLoopStartField = 0x00;
constexpr std::size_t kSamplesField = 0x04;
constexpr std::size_t kRateField = 0x08;
constexpr std::size_t kSecondObjectField = 0x12;
constexpr std::size_t kLoopField = 0x14;
constexpr std::size_t kNameField = 0x15;

// The bytes of a stream file's start that the data of its channel's setup must begin with.
constexpr std::size_t kHeadBytes = 0x200;

// The streams of the records in `bytes`. Nothing, with the reason in `error`, when the records don't parse or name a
// file that the image doesn't have.
std::optional<std::vector<GameStream>> ParseRecords(const ntr::Rom& rom, std::span<const uint8_t> bytes,
                                                    uint32_t first_number, std::string& error)
{
    const std::size_t table_end = kSectionTable + 8 * (kStreamSection + 1);
    if (bytes.size() < table_end || std::string_view(reinterpret_cast<const char*>(bytes.data()), 4) != kRecordsMagic)
    {
        error = "the stream records' file has no section table";
        return std::nullopt;
    }

    const std::size_t section = kSectionTable + xsflib::LoadLe32(&bytes[kSectionTable + 8 * kStreamSection]);
    const std::size_t size = xsflib::LoadLe32(&bytes[kSectionTable + 8 * kStreamSection + 4]);
    if (section + size > bytes.size() || size % (2 * kRecordBytes) != 0)
    {
        error = "the stream records' section ends past the file's end";
        return std::nullopt;
    }

    std::vector<GameStream> streams;
    for (std::size_t at = section; at < section + size; at += 2 * kRecordBytes)
    {
        const std::span<const uint8_t> record = bytes.subspan(at, kRecordBytes);
        if (record[kSecondObjectField] != 0)
        {
            error = "a stream record starts two stream objects";
            return std::nullopt;
        }

        std::string name;
        for (std::size_t i = kNameField; i < kRecordBytes && record[i] != 0; i++)
        {
            name.push_back(static_cast<char>(record[i]));
        }
        if (name.starts_with('\\'))
        {
            name.erase(0, 1);
        }

        const auto file = std::ranges::find(rom.Files(), name, &ntr::RomFile::path);
        if (file == rom.Files().end())
        {
            error = "a stream record names " + name + ", which the image doesn't have";
            return std::nullopt;
        }

        GameStream& stream = streams.emplace_back();
        stream.label = name.substr(0, name.find('.'));
        stream.arguments = {first_number + static_cast<uint32_t>(streams.size() - 1)};
        stream.file_id = file->id;
        stream.loop_start = xsflib::LoadLe32(&record[kLoopStartField]);
        stream.samples = xsflib::LoadLe32(&record[kSamplesField]);
        stream.rate = xsflib::LoadLe32(&record[kRateField]);
        stream.loop = record[kLoopField] != 0;
        if (stream.rate == 0 || stream.samples == 0)
        {
            error = "the stream record of " + name + " has no rate or no samples";
            return std::nullopt;
        }
    }

    return streams;
}

// A song's segments and its order: each stream of `playlist` once, in the order of first play, and the order of play
// as indices of the segments. Each segment takes its samples and rate from its stream's header in `archive`.
void SetSegments(const sdat::Archive& archive, std::span<const uint32_t> streams, GameStream& stream)
{
    for (const uint32_t played : streams)
    {
        const auto segment = std::ranges::find(stream.segments, played, &GameSegment::stream);
        stream.order.push_back(static_cast<uint32_t>(segment - stream.segments.begin()));
        if (segment != stream.segments.end())
        {
            continue;
        }

        if (!StreamFile(archive, played))
        {
            throw xsflib::FormatError("the sound archive has no file for stream " + std::to_string(played));
        }
        const sdat::Stream header = sdat::StreamOf(archive, played);
        stream.segments.push_back({.stream = played, .samples = header.samples, .rate = header.sample_rate});
    }
}

// The songs of an n-Space game in `rom`, whose sound archive is `found`. Nothing, with the reason in `error`, when
// ntdlib's table has no row whose code the image contains, or when the music bank or its archive isn't the set's sound
// archive. Throws xsflib::FormatError for a song that doesn't read. Each song's title is the name that its hash matches
// in the image (nspace::FindSongNames), or "Song" and its index in the bank. The stub calls PlaySong as the game's menu
// does, and the runner with the time of a frame of the game's row (nspace::Game). A song whose loop is silent
// (nspace::RenderSong) ends after its first pass. A song whose every sample is silent is marked so.
std::optional<GameStreams> FindNspaceSongs(const ntr::Rom& rom, const SoundArchive* found, std::string& error)
{
    const nspace::Game* game = nspace::GameOf(rom);
    if (game == nullptr)
    {
        error = "the game's code differs from ntdlib's table of n-Space's games";
        return std::nullopt;
    }

    const std::optional<nspace::DriverInfo> driver = nspace::FindDriver(rom);
    if (!driver || found == nullptr || driver->sound_archive.data() != rom.FileData(found->file_id).data())
    {
        error = "n-Space's music bank isn't beside the sound archive that the game opens";
        return std::nullopt;
    }

    const sdat::Archive& archive = found->archive;
    const std::vector<std::string> names = nspace::FindSongNames(rom, driver->bank);
    GameStreams streams{
        .play = game->play_song.address,
        .frame = {
            .routine = game->command_runner.address, .argument = Constant(game->frame_time), .calls_update = false}};
    for (std::size_t index = 0; index < driver->bank.songs.size(); index++)
    {
        const nspace::Song& song = driver->bank.songs[index];
        GameStream& stream = streams.streams.emplace_back();
        stream.label = names[index].empty() ? "Song " + std::to_string(index) : names[index];
        stream.arguments = {song.hash, game->menu_fade, 0, game->menu_drop};

        // The first pass and the loop, from the playlist that the game's callback follows.
        const nspace::Playlist playlist = nspace::PlaylistOf(driver->bank, song);
        SetSegments(archive, playlist.streams, stream);
        const nspace::SongAudio audio = nspace::RenderSong(archive, playlist);
        const auto silent = [](const std::vector<int16_t>& channel)
        {
            return std::ranges::all_of(channel, [](int16_t sample) { return sample == 0; });
        };
        stream.silent = std::ranges::all_of(audio.channels, silent);
        if (audio.silent_loop)
        {
            stream.order.resize(playlist.loop);
        }
        else
        {
            stream.loop_entry = playlist.loop;
        }
    }

    return streams;
}

// The words of the game's list once it plays `stream`: its streams, then -1 up to the list's end.
ListWords ListWordsOf(const GameStreams& streams, const GameStream& stream)
{
    constexpr uint32_t kNoStream = 0xFFFFFFFF;
    ListWords list{.address = streams.list.address};
    for (const uint32_t segment : stream.order)
    {
        list.words.push_back(stream.segments[segment].stream);
    }
    list.words.resize(streams.list.entries, kNoStream);

    return list;
}

// The streams of one stream each that a set of `game` plays apart from its songs: every stream of `archive` with a
// file that no song of `songs` plays (the event streams that the game's scripts start, and pieces that nothing is
// known to start), by number.
std::vector<uint32_t> StreamsOutsideSongs(const sdat::Archive& archive, std::span<const inis::Song> songs)
{
    std::set<uint32_t> played;
    for (const inis::Song& song : songs)
    {
        played.insert(song.chain.begin(), song.chain.end());
    }

    std::vector<uint32_t> outside;
    for (uint32_t stream = 0; stream < archive.streams.size(); stream++)
    {
        if (StreamFile(archive, stream) && !played.contains(stream))
        {
            outside.push_back(stream);
        }
    }

    return outside;
}

// The stream of a list `list` of `archive`, labelled `label`, which is `silent` throughout or not: its bytes, its
// segments and order, and the loop's first sample in the chain `loop_start` (inis::ListLoopStart). SongTarget refuses a
// loop in a list of several streams.
GameStream ListStream(const sdat::Archive& archive, const std::string& label, const inis::BgmList& list, bool silent,
                      std::optional<uint64_t> loop_start)
{
    if (list.streams.empty())
    {
        throw xsflib::FormatError("the list of " + label + " plays no stream");
    }

    GameStream stream{.label = label, .list = inis::WriteBgmList(list)};
    SetSegments(archive, list.streams, stream);
    stream.silent = silent;
    if (loop_start)
    {
        stream.loop = true;
        stream.loop_start = static_cast<uint32_t>(*loop_start);
        stream.samples = stream.segments.back().samples;
    }

    return stream;
}

// The time before the players' search for the first sound ends (xsflib::player::kMaxLeadMs) that a stage's silent
// lead may reach: the rest covers the time from the hook to the stream's start.
constexpr uint64_t kLeadMarginMs = 1000;

// Leaves out of `list`, the list of `song`, the silent entries before its first sound but the first, where the first
// sound would come later than the players search for it: when the hook's clock `hook_clock` (in the system's clock)
// and the samples of the entries before the first that sounds, at the first stream's rate, reach kMaxLeadMs less
// kLeadMarginMs. The first entry stays: it sets the level of the chain and the stream player's timer, and the game's
// start names it. A list song's file stays the game's, and so does a chain whose first or second entry sounds or that
// is silent throughout. Leaves the same entries out of `volumes`, the volume of each entry of the list. Returns what it
// leaves out.
LeadLeftOut LeaveOutLongLead(const sdat::Archive& archive, const inis::Song& song, uint64_t hook_clock,
                             inis::BgmList& list, std::vector<uint8_t>& volumes)
{
    if (song.kind == inis::SongKind::kList || list.streams.size() != song.silent.size())
    {
        return {};
    }

    const auto sounds = std::ranges::find(song.silent, false);
    const auto first = static_cast<std::size_t>(sounds - song.silent.begin());
    if (sounds == song.silent.end() || first < 2)
    {
        return {};
    }

    uint64_t lead = 0;
    for (std::size_t entry = 0; entry < first; entry++)
    {
        lead += sdat::StreamOf(archive, list.streams[entry]).samples;
    }
    const uint64_t rate = sdat::StreamOf(archive, list.streams[0]).sample_rate;
    const uint64_t limit_ms = static_cast<uint64_t>(xsflib::player::kMaxLeadMs) - kLeadMarginMs;
    if (rate == 0 ||
        hook_clock * rate * 1000 + lead * ntr::kSystemClockHz * 1000 < limit_ms * ntr::kSystemClockHz * rate)
    {
        return {};
    }

    LeadLeftOut left_out{.entries = static_cast<uint32_t>(first - 1), .rate = static_cast<uint32_t>(rate)};
    for (std::size_t entry = 1; entry < first; entry++)
    {
        left_out.samples += sdat::StreamOf(archive, list.streams[entry]).samples;
    }
    list.streams.erase(list.streams.begin() + 1, list.streams.begin() + static_cast<std::ptrdiff_t>(first));
    volumes.erase(volumes.begin() + 1, volumes.begin() + static_cast<std::ptrdiff_t>(first));

    return left_out;
}

// The levels of the stream's channels for the volumes of a list's entries, `volumes`, in a game of `game`'s row whose
// chain step sets each entry's volume (inis::Game::entry_volume). No levels in another game: the run then checks that
// the level after the start doesn't change. Elite Beat Agents and Osu! Tatakae! Ouendan play a chain at the level of
// its first entry.
std::vector<ChannelLevel> LevelsOf(const inis::Game& game, const std::vector<uint8_t>& volumes)
{
    std::vector<ChannelLevel> levels;
    if (game.entry_volume)
    {
        std::ranges::transform(volumes, std::back_inserter(levels), StreamLevel);
    }

    return levels;
}

// The hook of a game of `game`'s row (GameHook).
GameHook HookOf(const inis::Game& game)
{
    GameHook hook{.address = game.hook.address, .wait = game.frame_wait.address};
    if (game.sound_setup.address != 0)
    {
        hook.restart = SoundRestart{.routine = game.sound_setup.address, .second_argument = game.sequence_heap_bytes};
    }

    return hook;
}

// The songs of an iNiS game in `rom`, whose sound archive is `found` (ntdlib's inis): each song of inis::SongsOf but
// the previews, then each stream that no song plays as a list of that stream. Nothing, with the reason in `error`, when
// ntdlib's table has no row whose code the image contains, or when the game's archive isn't the set's sound archive.
// Throws xsflib::FormatError for a song that doesn't read. A stage's silent lead counts from `hook_clock`
// (LeaveOutLongLead). The stub makes the bgm object (the allocator and the constructor), asks for the row's list file,
// then once a frame calls the bgm list player's frame routine with the object, the update, then the wait, in the order
// of the game's frame: the title scene's frame calls the routine (0x02053F40 in Elite Beat Agents), then the main loop
// calls the update (0x02054400) and the wait (0x02003208). The path that the stub asks for is the game's string where
// the row gives its address in the ARM9 binary (inis::Game::bgm_path), and otherwise a text in the stub: the request
// copies the path into the bgm object, and the loader reads that copy. The fill plays the known bugs of `bugs` where
// the game's code takes the fix of inis::kStreamTimerRemainder (inis::CodeFixesOf), as the set's code does
// (MakeSdatSet). Otherwise it plays the game's timer.
std::optional<GameStreams> FindInisSongs(const ntr::Rom& rom, const SoundArchive* found, std::string& error,
                                         uint64_t hook_clock, xsflib::KnownBugs bugs)
{
    const inis::Game* game = inis::GameOf(rom);
    if (game == nullptr)
    {
        error = "the game's code differs from ntdlib's table of iNiS's games";
        return std::nullopt;
    }

    const auto timer_fix = [](const ntr::CodeFix& fix)
    {
        return fix.bug == &inis::kStreamTimerRemainder;
    };
    const bool fixable = std::ranges::any_of(inis::CodeFixesOf(ntr::Arm9Code(rom)), timer_fix);
    const xsflib::KnownBugs fill_bugs = fixable ? bugs : xsflib::KnownBugs();

    const ntr::RomFile* archive_file = rom.Find(inis::kSoundArchivePath);
    const ntr::RomFile* list_file = rom.Find(std::string(game->bgm_file));
    if (found == nullptr || archive_file == nullptr || found->file_id != archive_file->id || list_file == nullptr)
    {
        error = "the game's sound archive isn't the one that it opens before the hook, or the image has no " +
                std::string(game->bgm_file);
        return std::nullopt;
    }

    // The request (object, path, stop the list, fade, [sp] loop) with the credits' arguments: no fade, no loop. A list
    // of no length never reaches the code that reads the loop.
    const StubArgument path = game->bgm_path ? Constant(*game->bgm_path) : Text();
    GameStreams streams{
        .play = game->bgm_request.address,
        .frame = {.routine = game->bgm_frame.address,
                  .argument = WordOf(game->bgm_object),
                  .calls_update = false,
                  .wait_last = true},
        .calls = {MakeCall(game->allocate.address, {Constant(game->bgm_object_bytes)}),
                  MakeCall(game->bgm_construct.address, {Result()}),
                  MakeCall(game->bgm_request.address, {Result(), path, Constant(1), Constant(0), Constant(0)})},
        .text = game->bgm_path ? std::string() : std::string(game->bgm_file),
        .hook = HookOf(*game),
        .list_file = list_file->id,
        .list_bytes = static_cast<uint32_t>(
            inis::WriteBgmList({.streams = std::vector<uint32_t>(game->list_entries - 1)}).size()),
        .list = {.address = game->list, .entries = game->list_entries},
        .fill = {.step = game->buffer_step, .bugs = fill_bugs}};

    const sdat::Archive& archive = found->archive;
    const std::vector<inis::Song> songs = inis::SongsOf(rom, *game);
    for (const inis::Song& song : songs)
    {
        if (song.kind == inis::SongKind::kPreview)
        {
            continue;
        }

        const bool silent = std::ranges::all_of(song.silent, [](bool entry) { return entry; });
        inis::BgmList list = inis::ListOf(rom, *game, song);
        std::vector<uint8_t> volumes = song.volumes;
        const LeadLeftOut left_out = LeaveOutLongLead(archive, song, hook_clock, list, volumes);
        GameStream& stream =
            streams.streams.emplace_back(ListStream(archive, song.label, list, silent, song.loop_start));
        stream.same = song.same;
        stream.lead_left_out = left_out;
        stream.levels = LevelsOf(*game, volumes);
    }

    for (const uint32_t played : StreamsOutsideSongs(archive, songs))
    {
        const inis::BgmList list{.length_ms = inis::kUntilStopped, .streams = {played}};
        GameStream& stream = streams.streams.emplace_back(ListStream(archive, StreamLabel(archive, played), list,
                                                                     !sdat::StreamAudible(archive, played),
                                                                     inis::ListLoopStart(archive, list)));
        stream.levels = LevelsOf(*game, {archive.streams[played]->volume});
    }

    return streams;
}

// GameStreamTarget for a song of the sound archive's streams.
StreamTarget SongTarget(const ntr::Rom& rom, uint32_t archive_file, const GameStreams& streams,
                        const GameStream& stream, const std::set<uint32_t>& reserved)
{
    const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(archive_file));
    StreamTarget target;
    target.left_out = reserved;
    for (const GameSegment& segment : stream.segments)
    {
        const uint32_t file = StreamFile(archive, segment.stream).value();
        target.segments.push_back(ArchiveStreamSegment(rom, archive_file, archive, file,
                                                       sdat::StreamOf(archive, segment.stream), true, streams.fill));
        target.left_out.erase(file);
    }

    // The levels of the entries. A segment that every entry of the order plays at a volume of 0 is silent, whatever
    // its samples.
    target.levels = stream.levels;
    for (uint32_t segment = 0; segment < target.segments.size() && !stream.levels.empty(); segment++)
    {
        bool played = false;
        bool sounds = false;
        for (std::size_t entry = 0; entry < stream.order.size(); entry++)
        {
            played = played || stream.order[entry] == segment;
            sounds = sounds || (stream.order[entry] == segment && stream.levels[entry].volume != 0);
        }
        target.segments[segment].silent = target.segments[segment].silent || (played && !sounds);
    }

    // A game that plays lists: its list, and the hook that the stub replaces.
    if (PlaysLists(&streams))
    {
        target.list = ListWordsOf(streams, stream);
        target.hook = streams.hook ? std::optional<uint32_t>(streams.hook->address) : std::nullopt;
    }

    // A list of one stream that loops plays the stream with its header's loop.
    if (stream.loop)
    {
        if (stream.order.size() != 1)
        {
            throw xsflib::FormatError("the list of " + stream.label + " loops after several streams");
        }

        target.channels = static_cast<uint32_t>(target.segments.front().heads.size() / 2);
        target.samples = stream.samples * streams.fill.step;
        target.loop_start = stream.loop_start * streams.fill.step;
        target.loop = true;
        target.commands_after_hook = true;
        target.played_head = true;
        return target;
    }

    // A song that ends after its first pass leaves its silent loop out of the order. The loop's stream may have more
    // channels than the streams that the order plays.
    for (const uint32_t segment : stream.order)
    {
        const auto channels = static_cast<uint32_t>(target.segments[segment].heads.size() / 2);
        target.channels = std::max(target.channels, channels);
    }

    // The game's runner starts the song after the hook, and the run follows the chain by the heads that it plays.
    target.commands_after_hook = true;
    target.played_head = true;
    SetChain(target, stream.order, stream.loop_entry);

    return target;
}

} // namespace

std::optional<GameHook> FindGameHook(const ntr::Rom& rom)
{
    const inis::Game* game = inis::GameOf(rom);
    if (game == nullptr)
    {
        return std::nullopt;
    }

    return HookOf(*game);
}

std::optional<std::string> SetGameHook(SdatCode& code, const GameHook& hook)
{
    code.hook = hook.address;
    if (hook.restart)
    {
        code.restart = hook.restart;
    }

    return StubSizeProblem(code);
}

std::optional<GameStreams> FindGameStreams(const ntr::Rom& rom, const SoundArchive* found, std::string& error,
                                           uint64_t hook_clock, xsflib::KnownBugs bugs)
{
    // An n-Space game whose row gives the values of the stub (nspace::Game::frame_time).
    const std::string_view game_code = rom.Header().game_code;
    const std::span<const nspace::Game> nspace_games = nspace::Games();
    if (const auto nspace_game = std::ranges::find(nspace_games, game_code, &nspace::Game::code);
        nspace_game != nspace_games.end() && nspace_game->frame_time != 0)
    {
        try
        {
            return FindNspaceSongs(rom, found, error);
        }
        catch (const xsflib::FormatError& e)
        {
            error = std::string("n-Space's music doesn't read: ") + e.what();
            return std::nullopt;
        }
    }

    // An iNiS game: its row gives the hook and the bgm list player.
    if (std::ranges::find(inis::Games(), game_code, &inis::Game::code) != inis::Games().end())
    {
        try
        {
            return FindInisSongs(rom, found, error, hook_clock, bugs);
        }
        catch (const xsflib::FormatError& e)
        {
            error = std::string("iNiS's music doesn't read: ") + e.what();
            return std::nullopt;
        }
    }

    const auto words_of = [](const GameStreamEntry& row)
    {
        return row.words;
    };
    const ntr::GameRowMatch<GameStreamEntry> match =
        ntr::MatchGameRow(std::span<const GameStreamEntry>(kGameStreamTable), rom, words_of);
    if (!match.row)
    {
        if (match.missing)
        {
            error =
                "the game's play routine differs from the table's at " + xsflib::Hex(match.missing->address, 8, true);
        }
        return std::nullopt;
    }
    const GameStreamEntry* entry = match.row;

    const auto records = std::ranges::find(rom.Files(), entry->records, &ntr::RomFile::path);
    if (records == rom.Files().end())
    {
        error = "the image has no " + std::string(entry->records);
        return std::nullopt;
    }

    std::optional<std::vector<GameStream>> streams =
        ParseRecords(rom, rom.FileData(records->id), entry->first_number, error);
    if (!streams)
    {
        return std::nullopt;
    }

    return GameStreams{.play = entry->play, .frame = {.routine = entry->frame}, .streams = std::move(*streams)};
}

SdatStub BuildGameStreamStub(const SdatCode& code, const GameStreams& streams, const GameStream& stream)
{
    StubCall call{.routine = streams.play, .count = stream.arguments.size()};
    std::ranges::transform(stream.arguments, call.arguments.begin(), Constant);
    const std::span<const StubCall> calls = streams.calls.empty() ? std::span<const StubCall>(&call, 1) : streams.calls;
    SdatStub stub = BuildCallStub(code, calls, streams.frame, streams.text);
    if (stub.bytes.size() > code.stub_end - code.stub)
    {
        throw std::runtime_error("the stub of " + stream.label + " takes " + std::to_string(stub.bytes.size()) +
                                 " bytes, and the decompressor's body has " +
                                 std::to_string(code.stub_end - code.stub));
    }

    return stub;
}

bool PlaysLists(const GameStreams* streams)
{
    return streams != nullptr && streams->list_file.has_value();
}

bool PlaysLists(const std::optional<GameStreams>& streams)
{
    return streams && PlaysLists(&*streams);
}

SdatStub LibraryStub(const SdatCode& code, uint32_t heap, const GameStreams* streams, const LibrarySound& first)
{
    if (first.game_stream != nullptr && (PlaysLists(streams) || !StartsSequences(code)))
    {
        return BuildGameStreamStub(code, *streams, *first.game_stream);
    }

    return StartsSequences(code) ? BuildSdatStub(code, heap, first.sound, SoundKind::kSequence, first.player)
                                 : BuildSdatStub(code, heap, first.sound, SoundKind::kStream);
}

ListBlock ListBlockOf(const ntr::Rom& set, const GameStreams& streams, const GameStream& stream)
{
    const ntr::RomFile& file = set.Files().at(streams.list_file.value());
    if (stream.list.size() > file.end - file.start)
    {
        throw std::runtime_error("the list of " + stream.label + " takes " + std::to_string(stream.list.size()) +
                                 " bytes, more than the set's " + std::to_string(file.end - file.start) + " of " +
                                 file.path);
    }

    return {.offset = file.start, .bytes = stream.list};
}

std::vector<uint32_t> GameStreamFiles(const sdat::Archive& archive, const GameStream& stream)
{
    std::vector<uint32_t> files;
    for (const GameSegment& segment : stream.segments)
    {
        files.push_back(StreamFile(archive, segment.stream).value());
    }

    return files;
}

StreamTarget GameStreamTarget(const ntr::Rom& rom, uint32_t archive_file, const GameStreams& streams,
                              const GameStream& stream, const std::set<uint32_t>& reserved)
{
    if (!stream.segments.empty())
    {
        return SongTarget(rom, archive_file, streams, stream, reserved);
    }

    // The game's channel plays the file as it stores it: the hardware decodes IMA-ADPCM. The play routine loads the
    // whole file, and the channel's setup gives the record's samples and loop. The lists of the driver's commands count
    // from the hook on, where the stub calls the play routine.
    const ntr::RomFile& file = rom.Files().at(stream.file_id);
    const std::span<const uint8_t> head =
        rom.FileData(stream.file_id).first(std::min<std::size_t>(kHeadBytes, rom.FileData(stream.file_id).size()));
    StreamTarget target;
    target.left_out = reserved;
    StreamSegment& segment = target.segments.emplace_back();
    segment.file_start = file.start;
    segment.file_end = file.end;
    segment.heads = {{head.begin(), head.end()}, {head.begin(), head.end()}};
    segment.samples = stream.samples;
    segment.rate = stream.rate;
    target.channels = 1;
    target.samples = stream.samples;
    target.loop_start = stream.loop_start;
    target.loop = stream.loop;
    target.commands_after_hook = true;
    target.loop_in_setup = true;

    return target;
}

} // namespace twosf::rip
