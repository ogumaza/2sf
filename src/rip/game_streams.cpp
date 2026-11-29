// SPDX-License-Identifier: MIT

#include "rip/game_streams.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/nspace/driver.h"
#include "ntdlib/nspace/game.h"
#include "ntdlib/nspace/player.h"
#include "ntdlib/nspace/song.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/sdat/formats.h"
#include "xsflib/binary.h"
#include "xsflib/bytes.h"
#include "xsflib/text.h"

#include "rip/arm_code.h"
#include "rip/game_start_table.h"

namespace twosf::rip
{

namespace
{

namespace nspace = ntdlib::nspace;
namespace ntr = ntdlib::ntr;
namespace sdat = ntdlib::sdat;

// A game in the table: its play routine, its frame routine, the number of its first stream, the file of the stream
// records, and the instruction words that FindGameStreams checks before it uses the entry.
struct GameStreamEntry
{
    std::string_view game_code;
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
void SetSegments(const sdat::Archive& archive, const nspace::Playlist& playlist, GameStream& stream)
{
    for (const uint32_t played : playlist.streams)
    {
        const auto segment = std::ranges::find(stream.segments, played, &GameSegment::stream);
        stream.order.push_back(static_cast<uint32_t>(segment - stream.segments.begin()));
        if (segment != stream.segments.end())
        {
            continue;
        }

        const std::optional<uint32_t> file = StreamFile(archive, played);
        if (!file)
        {
            throw xsflib::FormatError("the sound archive has no file for stream " + std::to_string(played));
        }
        const sdat::Stream header = sdat::Stream::Parse(archive.File(*file));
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
        .frame = {.routine = game->command_runner.address, .argument = game->frame_time, .calls_update = false}};
    for (std::size_t index = 0; index < driver->bank.songs.size(); index++)
    {
        const nspace::Song& song = driver->bank.songs[index];
        GameStream& stream = streams.streams.emplace_back();
        stream.label = names[index].empty() ? "Song " + std::to_string(index) : names[index];
        stream.arguments = {song.hash, game->menu_fade, 0, game->menu_drop};

        // The first pass and the loop, from the playlist that the game's callback follows.
        const nspace::Playlist playlist = nspace::PlaylistOf(driver->bank, song);
        SetSegments(archive, playlist, stream);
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

// GameStreamTarget for a song of the sound archive's streams.
StreamTarget SongTarget(const ntr::Rom& rom, uint32_t archive_file, const GameStream& stream,
                        const std::set<uint32_t>& reserved)
{
    const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(archive_file));
    StreamTarget target;
    target.left_out = reserved;
    for (const GameSegment& segment : stream.segments)
    {
        const uint32_t file = StreamFile(archive, segment.stream).value();
        target.segments.push_back(
            ArchiveStreamSegment(rom, archive_file, archive, file, sdat::Stream::Parse(archive.File(file)), true));
        target.left_out.erase(file);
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

std::optional<GameStreams> FindGameStreams(const ntr::Rom& rom, const SoundArchive* found, std::string& error)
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

    const auto entry = std::ranges::find(kGameStreamTable, game_code, &GameStreamEntry::game_code);
    if (entry == kGameStreamTable.end())
    {
        return std::nullopt;
    }

    const ntr::LoadedCode arm9 = ntr::Arm9Code(rom);
    if (const std::optional<ntr::GameWord> missing = ntr::MissingWord(arm9, entry->words))
    {
        error = "the game's play routine differs from the table's at " + xsflib::Hex(missing->address, 8, true);
        return std::nullopt;
    }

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
    SdatStub stub = BuildCallStub(code, call, streams.frame);
    if (stub.bytes.size() > code.stub_end - code.stub)
    {
        throw std::runtime_error("the stub of " + stream.label + " takes " + std::to_string(stub.bytes.size()) +
                                 " bytes, and the decompressor's body has " +
                                 std::to_string(code.stub_end - code.stub));
    }

    return stub;
}

SdatStub LibraryStub(const SdatCode& code, uint32_t heap, const GameStreams* streams, const LibrarySound& first)
{
    if (StartsSequences(code))
    {
        return BuildSdatStub(code, heap, first.sound, SoundKind::kSequence, first.player);
    }

    return first.game_stream != nullptr ? BuildGameStreamStub(code, *streams, *first.game_stream)
                                        : BuildSdatStub(code, heap, first.sound, SoundKind::kStream);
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

StreamTarget GameStreamTarget(const ntr::Rom& rom, uint32_t archive_file, const GameStream& stream,
                              const std::set<uint32_t>& reserved)
{
    if (!stream.segments.empty())
    {
        return SongTarget(rom, archive_file, stream, reserved);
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
