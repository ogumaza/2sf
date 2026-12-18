// SPDX-License-Identifier: MIT

// Tests the game streams (rip/game_streams.h) on images that ntdlib's nds_files builds: the table's check of the play
// routine's words, the stream records, the refusals, the target of a stream's run, n-Space's songs, and the library's
// stub.

#include "rip/game_streams.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ntdlib/inis/game.h"
#include "ntdlib/inis/song.h"
#include "ntdlib/nspace/game.h"
#include "ntdlib/nspace/song.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/compact_image.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"
#include "ntdlib/sdat/decode.h"
#include "ntdlib/sdat/files.h"
#include "ntdlib/sdat/formats.h"
#include "ntdlib/sdat/layout.h"
#include "ntdlib/testing/game_words.h"
#include "ntdlib/testing/inis_files.h"
#include "ntdlib/testing/nds_files.h"
#include "ntdlib/testing/nspace_files.h"
#include "ntdlib/testing/sdat_files.h"
#include "ntdlib/wave/adpcm.h"
#include "xsflib/bytes.h"
#include "xsflib/known_bugs.h"
#include "xsflib/player/track_length.h"
#include "xsflib/testing/check.h"

#include "backup_image.h"
#include "rip/game_start_table.h"
#include "sdat_test_code.h"

namespace
{

namespace nds_files = ntdlib::testing::nds_files;
using Bytes = std::vector<uint8_t>;
using xsflib::testing::Check;

// The words that the table expects of KQ9E's play routine and frame routine, by address.
const std::vector<std::pair<uint32_t, uint32_t>> kPlayWords = {{0x0208D248, 0xE59F12A4}, {0x0208D4F4, 0x000001EA},
                                                               {0x0208D32C, 0xE2410FF5}, {0x0208D378, 0xE5D00012},
                                                               {0x0208C534, 0xE92D4070}, {0x0208C55C, 0xEB00CB1F}};

// A record of the records' file: the loop's start, the samples, the rate, whether the second stream object plays, the
// loop and the file's name.
Bytes Record(uint32_t loop_start, uint32_t samples, uint32_t rate, uint8_t second_object, bool loop,
             const std::string& name)
{
    Bytes record(0x30, 0);
    xsflib::StoreLe32(&record[0x00], loop_start);
    xsflib::StoreLe32(&record[0x04], samples);
    xsflib::StoreLe32(&record[0x08], rate);
    record[0x12] = second_object;
    record[0x14] = loop ? 1 : 0;
    const std::string stored = "\\" + name;
    for (std::size_t i = 0; i < stored.size(); i++)
    {
        record[0x15 + i] = static_cast<uint8_t>(stored[i]);
    }
    return record;
}

// The records' file: the magic, the table of 4 sections at 0x10, and section 3 with a pair of records for each stream.
// The second record of a pair differs only in its loop.
Bytes RecordsFile(const std::vector<Bytes>& firsts)
{
    Bytes file(0x30, 0);
    file[0] = 'D';
    file[1] = 't';
    file[2] = 'L';
    file[3] = 'k';
    xsflib::StoreLe32(&file[0x10 + 8 * 3], 0x20);
    xsflib::StoreLe32(&file[0x10 + 8 * 3 + 4], static_cast<uint32_t>(0x60 * firsts.size()));
    for (const Bytes& first : firsts)
    {
        file.insert(file.end(), first.begin(), first.end());
        Bytes second = first;
        second[0x14] = 0;
        file.insert(file.end(), second.begin(), second.end());
    }
    return file;
}

// An image with the game code `game_code`, an ARM9 binary with the play routine's words, `records` as the records'
// file, and two stream files.
Bytes StreamImage(const std::string& game_code, const Bytes& records,
                  const std::vector<std::pair<uint32_t, uint32_t>>& words = kPlayWords)
{
    Bytes arm9(0x8E000, 0);
    for (const auto& [address, value] : words)
    {
        xsflib::StoreLe32(&arm9[address - twosf::testing::kArm9Base], value);
    }

    nds_files::Image spec;
    spec.game_code = game_code;
    spec.arm9 = std::move(arm9);
    spec.arm7 = twosf::testing::Halts();
    spec.files = {{"knife_sound.bin", records}, {"zelda_tit.wave", Bytes(0x100, 1)}, {"tri_gnd.wave", Bytes(0x80, 2)}};
    return nds_files::BuildImage(spec).first;
}

const Bytes kRecords = RecordsFile(
    {Record(0, 0x49A5C, 16384, 0, true, "zelda_tit.wave"), Record(0x2B878, 0xF78D0, 23802, 0, false, "tri_gnd.wave")});

// The table's game gets its streams in the records' order, from 490, with each one's file and record.
void TestStreams()
{
    const Bytes image = StreamImage("KQ9E", kRecords);
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    std::string error;
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, nullptr, error, 0);
    if (!Check(found.has_value() && error.empty(), "KQ9E's streams: " + error) ||
        !Check(found->streams.size() == 2, "two streams"))
    {
        return;
    }

    const twosf::rip::GameStream& first = found->streams[0];
    const twosf::rip::GameStream& second = found->streams[1];
    Check(found->play == 0x0208D240 && found->frame.routine == 0x0208C534 && found->frame.calls_update,
          "the play routine and the frame routine");
    Check(first.label == "zelda_tit" && first.arguments == std::vector<uint32_t>{490} &&
              first.file_id == rom.Find("zelda_tit.wave")->id,
          "the first stream's label, number and file");
    Check(first.rate == 16384 && first.samples == 0x49A5C && first.loop_start == 0 && first.loop,
          "the first stream's record");
    Check(second.label == "tri_gnd" && second.arguments == std::vector<uint32_t>{491} &&
              second.file_id == rom.Find("tri_gnd.wave")->id,
          "the second stream's label, number and file");
    Check(second.rate == 23802 && second.samples == 0xF78D0 && second.loop_start == 0x2B878 && !second.loop,
          "the second stream's record");
}

// A game outside the table has no streams and no error. The table's game is refused when a word of the play routine
// differs, when the records' file has another magic, when a record names a file that the image doesn't have, and when
// a record starts the second stream object.
void TestRefusals()
{
    std::string error;
    const Bytes other = StreamImage("ABCE", kRecords);
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(other), nullptr, error, 0) && error.empty(),
          "a game outside the table");

    std::vector<std::pair<uint32_t, uint32_t>> words = kPlayWords;
    words[1].second = 0x1EB;
    const Bytes changed = StreamImage("KQ9E", kRecords, words);
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(changed), nullptr, error, 0) &&
              error == "the game's play routine differs from the table's at 0x0208D4F4",
          "a changed word: " + error);

    error.clear();
    Bytes other_magic = kRecords;
    other_magic[0] = 'X';
    const Bytes no_table = StreamImage("KQ9E", other_magic);
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(no_table), nullptr, error, 0) &&
              error == "the stream records' file has no section table",
          "another magic: " + error);

    error.clear();
    const Bytes missing = StreamImage("KQ9E", RecordsFile({Record(0, 0x100, 16384, 0, true, "yum_fie.wave")}));
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(missing), nullptr, error, 0) &&
              error == "a stream record names yum_fie.wave, which the image doesn't have",
          "a missing file: " + error);

    error.clear();
    const Bytes stereo = StreamImage("KQ9E", RecordsFile({Record(0, 0x100, 16384, 1, true, "zelda_tit.wave")}));
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(stereo), nullptr, error, 0) &&
              error == "a stream record starts two stream objects",
          "the second stream object: " + error);
}

// A game stream's target for its mini's run: the stream file's bytes in the image, its head of at most 0x200 bytes for
// its one channel, the record's rate, samples and loop, the reserved files, the commands from the hook on, and the
// check of the setup's loop.
void TestTarget()
{
    const Bytes image = StreamImage("KQ9E", kRecords);
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    std::string error;
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, nullptr, error, 0);
    if (!Check(found.has_value() && found->streams.size() == 2, "KQ9E's streams: " + error))
    {
        return;
    }

    const ntdlib::ntr::RomFile& file = *rom.Find("tri_gnd.wave");
    const std::set<uint32_t> reserved = {7, 9};

    const twosf::rip::StreamTarget target = twosf::rip::GameStreamTarget(rom, 0, *found, found->streams[1], reserved);

    const bool one = target.segments.size() == 1 && target.order.empty();
    const twosf::rip::StreamSegment& segment = target.segments.front();
    Check(one && segment.file_start == file.start && segment.file_end == file.end,
          "one segment: the stream file's bytes in the image");
    Check(segment.heads == std::vector<Bytes>{Bytes(0x80, 2), Bytes(0x80, 2)} && target.channels == 1,
          "the head of the one channel");
    Check(segment.rate == 23802.0 && segment.samples == 0xF78D0 && target.samples == 0xF78D0 &&
              target.loop_start == 0x2B878 && !target.loop,
          "the record's rate, samples and loop");
    Check(target.left_out == reserved && target.commands_after_hook, "the reserved files and the commands");
    Check(target.loop_in_setup, "the channel's setup gives the samples and the loop");
}

// A song's target: a segment for each stream, with its file's bytes in the image and its header's samples and rate,
// and the heads of the samples that the SDK's stream player decodes with IMA's step. The chain's order and its loop
// entry come from the song. A song that ends after its first pass leaves its silent stereo loop out of the order, and
// the chain has the channels of the streams that the order plays.
void TestSongTarget()
{
    namespace sdat = ntdlib::sdat;
    // A step down to the clamp in the head: the DS's step gives -0x7FFF, IMA's -0x8000.
    std::vector<int16_t> samples(2048, 0);
    std::fill(samples.begin() + 100, samples.begin() + 300, int16_t{-32768});
    const std::vector<std::vector<int16_t>> mono = {samples};
    const std::vector<std::vector<int16_t>> silent_stereo(2, std::vector<int16_t>(1024, 0));
    sdat::ArchiveModel model;
    model.file_alignment = 4;
    model.files = {sdat::EncodeStream(mono, 16364, sdat::WaveEncoding::kImaAdpcm, std::nullopt),
                   sdat::EncodeStream(silent_stereo, 16364, sdat::WaveEncoding::kImaAdpcm, std::nullopt)};
    model.streams = {sdat::StreamInfo{.file_id = 0, .volume = 127}, sdat::StreamInfo{.file_id = 1, .volume = 127}};
    nds_files::Image spec;
    spec.files = {{"Sounds/Sound_All.sdat", sdat::BuildArchive(model)}, {"other.bin", Bytes(0x40, 3)}};
    const auto [image, ids] = nds_files::BuildImage(spec);
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const sdat::Archive archive = sdat::Archive::Parse(rom.FileData(ids[0]));
    const sdat::Stream parsed = sdat::Stream::Parse(archive.File(0));

    twosf::rip::GameStream song;
    song.label = "Song 0";
    song.segments = {{.stream = 0, .samples = parsed.samples, .rate = parsed.sample_rate},
                     {.stream = 1, .samples = 1024, .rate = parsed.sample_rate}};
    song.order = {0, 0};
    const std::set<uint32_t> reserved = {0, 1, 5};
    const twosf::rip::StreamTarget ends = twosf::rip::GameStreamTarget(rom, ids[0], {}, song, reserved);
    song.order = {0, 1};
    song.loop_entry = 1;
    const twosf::rip::StreamTarget loops = twosf::rip::GameStreamTarget(rom, ids[0], {}, song, reserved);

    // The head starts at the first sample that isn't silence.
    const std::vector<int16_t> ima = sdat::DecodeStream(parsed, 0, ntdlib::wave::ImaAdpcmNext);
    const auto sounds = [](int16_t sample)
    {
        return sample != 0;
    };
    const auto first = static_cast<std::size_t>(std::ranges::find_if(ima, sounds) - ima.begin());
    Bytes head;
    for (std::size_t i = first; i < first + twosf::rip::kStreamHeadSamples; i++)
    {
        xsflib::AppendLe16(head, static_cast<uint16_t>(ima[i]));
    }
    const uint32_t start = rom.Files().at(ids[0]).start;
    Check(sdat::DecodeStream(parsed, 0) != ima, "the steps differ in the head");
    Check(ends.segments.size() == 2 && ends.segments[0].file_start == start + archive.files[0].offset &&
              ends.segments[0].file_end == start + archive.files[0].offset + archive.files[0].size &&
              ends.segments[0].samples == parsed.samples && ends.segments[0].rate == parsed.sample_rate,
          "a segment for each stream: its file's bytes, its samples and its rate");
    Check(ends.segments[0].heads == std::vector<Bytes>{head, head} && ends.segments[0].head_offsets[0] == first,
          "the head of IMA's step, from the first sample that isn't silence");
    Check(ends.order == std::vector<uint32_t>{0, 0} && !ends.loop && ends.samples == 2 * parsed.samples &&
              ends.channels == 1,
          "a song that ends: the order without the silent stereo loop, and one channel");
    Check(loops.loop && loops.loop_start == parsed.samples && loops.channels == 2, "a song that loops");
    Check(ends.left_out == std::set<uint32_t>{5} && ends.played_head && ends.commands_after_hook &&
              !twosf::rip::TargetError(ends),
          "the streams' files stay, and the run follows the chain by its heads");
}

// An image of n-Space's music system: the game code `game_code`, the code of 007: Blood Stone's row, a music bank, its
// sound archive and the songs' names. Stream 0 and stream 1 sound, and stream 2 is stereo silence. THEME loops on
// stream 1, CUE loops on the silent stream, and QUIET plays the silent stream alone.
Bytes NspaceImage(const std::string& game_code, bool changed_code = false)
{
    namespace sdat = ntdlib::sdat;
    namespace nspace = ntdlib::nspace;
    const std::vector<std::vector<int16_t>> zero = {std::vector<int16_t>(64, 1000)};
    const std::vector<std::vector<int16_t>> one = {std::vector<int16_t>(32, -500)};
    const std::vector<std::vector<int16_t>> two(2, std::vector<int16_t>(16, 0));
    sdat::ArchiveModel model;
    model.file_alignment = 4;
    for (const std::vector<std::vector<int16_t>>* channels : {&zero, &one, &two})
    {
        model.streams.push_back(sdat::StreamInfo{.file_id = static_cast<uint32_t>(model.files.size()), .volume = 127});
        model.files.push_back(sdat::EncodeStream(*channels, 16364, sdat::WaveEncoding::kPcm16, std::nullopt));
    }

    const std::vector<nspace::Song> songs = {{nspace::NameHash("THEME"), 0, 2, 1, 127},
                                             {nspace::NameHash("CUE"), 3, 2, 1, 127},
                                             {nspace::NameHash("QUIET"), 2, 1, 0, 127}};
    const std::vector<nspace::SongRef> refs = {{0, 1}, {1, 0}, {2, 0}, {0, 0}, {2, 0}};
    ntdlib::ntr::LoadedCode code = ntdlib::testing::nspace_files::CodeOf(nspace::Games()[1]);
    if (changed_code)
    {
        code.bytes[nspace::Games()[1].callback.address - code.address] ^= 1;
    }
    const std::string names = "THEME CUE QUIET";

    nds_files::Image spec;
    spec.game_code = game_code;
    spec.arm9 = std::move(code.bytes);
    spec.files = {{"Sounds/DigitalMusic.smb", ntdlib::testing::nspace_files::Bank(songs, refs)},
                  {"Sounds/Sound_All.sdat", sdat::BuildArchive(model)},
                  {"names.txt", Bytes(names.begin(), names.end())}};
    return nds_files::BuildImage(spec).first;
}

// n-Space's songs: the routines and the stub's values of the game's row, each song with its name, its hash and the
// menu's arguments of PlaySong, its segments and its order. A song that loops on a silent stream ends after its first
// pass, and a song that is silent throughout is marked so. A row without the stub's values gives no game streams, and
// code that differs from the row, or another sound archive, is refused.
void TestNspaceSongs()
{
    const ntdlib::nspace::Game& row = ntdlib::nspace::Games()[1];
    const Bytes image = NspaceImage("BJBE");
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);
    const Bytes unread_image = NspaceImage("CTWE");
    const Bytes changed_image = NspaceImage("BJBE", true);
    const ntdlib::ntr::Rom unread = ntdlib::ntr::Rom::Parse(unread_image);
    const ntdlib::ntr::Rom changed = ntdlib::ntr::Rom::Parse(changed_image);

    std::string error;
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, &*archive, error, 0);
    std::string unread_error;
    const bool unread_none = !twosf::rip::FindGameStreams(unread, &*archive, unread_error, 0);
    std::string changed_error;
    const bool changed_none = !twosf::rip::FindGameStreams(changed, &*archive, changed_error, 0);
    std::string elsewhere_error;
    const bool elsewhere_none = !twosf::rip::FindGameStreams(rom, nullptr, elsewhere_error, 0);

    if (!Check(found.has_value() && error.empty() && found->streams.size() == 3, "BJBE's songs: " + error))
    {
        return;
    }
    const twosf::rip::GameStream& theme = found->streams[0];
    const twosf::rip::GameStream& cue = found->streams[1];
    const twosf::rip::GameStream& quiet = found->streams[2];
    const auto streams_of = [](const twosf::rip::GameStream& song)
    {
        std::vector<uint32_t> streams;
        for (const twosf::rip::GameSegment& segment : song.segments)
        {
            streams.push_back(segment.stream);
        }
        return streams;
    };
    Check(found->play == row.play_song.address && found->frame.routine == row.command_runner.address &&
              found->frame.argument == twosf::rip::Constant(16715) && !found->frame.calls_update,
          "PlaySong, and the runner with the frame's time before the update");
    Check(theme.label == "THEME" && cue.label == "CUE" && quiet.label == "QUIET", "the songs' names");
    Check(theme.arguments == std::vector<uint32_t>{ntdlib::nspace::NameHash("THEME"), 500000, 0, 0},
          "the hash and the menu's arguments");
    Check(streams_of(theme) == std::vector<uint32_t>{0, 1} && theme.order == std::vector<uint32_t>{0, 1} &&
              theme.loop_entry == 1u && !theme.silent,
          "a song that loops");
    Check(streams_of(cue) == std::vector<uint32_t>{0, 2} && cue.order == std::vector<uint32_t>{0} && !cue.loop_entry &&
              !cue.silent,
          "a song whose loop is silent ends after its first pass");
    Check(quiet.silent, "a song that is silent throughout");
    Check(unread_none && unread_error.empty(), "a row without the stub's values: " + unread_error);
    Check(changed_none && changed_error == "the game's code differs from ntdlib's table of n-Space's games",
          "code that differs: " + changed_error);
    Check(
        elsewhere_none && elsewhere_error == "n-Space's music bank isn't beside the sound archive that the game opens",
        "another sound archive: " + elsewhere_error);
}

// The rate of InisImage's streams.
constexpr uint32_t kInisRate = 16364;

// The row of `game_code` in ntdlib's table of iNiS's games.
const ntdlib::inis::Game& InisRow(std::string_view game_code)
{
    return *std::ranges::find(ntdlib::inis::Games(), game_code, &ntdlib::inis::Game::code);
}

// An image of an iNiS game: the game code `game_code`, the code of its row with `code_words`, a sound archive and the
// files of `files`. Stream 0 is silence, streams 1 to 3 sound, and stream 4 loops from its sample 256. Each stream's
// record has volume 127, or the stream's volume in `volumes`. The streams play at `rate`.
Bytes InisImage(const std::string& game_code, std::vector<std::pair<std::string, Bytes>> files,
                const std::vector<uint8_t>& volumes = {}, uint32_t rate = kInisRate,
                std::span<const ntdlib::ntr::GameWord> code_words = {})
{
    constexpr std::size_t kVolumeAt = 4; // the record's volume, after the file's id
    namespace sdat = ntdlib::sdat;
    namespace sdat_files = ntdlib::testing::sdat_files;
    const std::vector<std::vector<int16_t>> silence = {std::vector<int16_t>(40, 0)};
    const std::vector<std::vector<int16_t>> one = {std::vector<int16_t>(50, 300)};
    const std::vector<std::vector<int16_t>> two = {std::vector<int16_t>(60, -200)};
    const std::vector<std::vector<int16_t>> three = {std::vector<int16_t>(70, 100)};
    const std::vector<std::vector<int16_t>> looped = {std::vector<int16_t>(600, 50)};
    sdat_files::Archive spec;
    for (const std::vector<std::vector<int16_t>>* channels : {&silence, &one, &two, &three, &looped})
    {
        const bool loops = channels == &looped;
        spec.files.push_back(sdat::EncodeStream(*channels, rate, sdat::WaveEncoding::kPcm16,
                                                loops ? std::optional<uint32_t>(256) : std::nullopt));
        spec.items[7].push_back(sdat_files::StreamItem(static_cast<uint32_t>(spec.files.size() - 1)));
        if (spec.items[7].size() <= volumes.size())
        {
            spec.items[7].back().record[kVolumeAt] = volumes[spec.items[7].size() - 1];
        }
    }
    files.insert(files.begin(), {"data/sound_data.sdat", sdat_files::SoundArchive(spec)});

    nds_files::Image image;
    image.game_code = game_code;
    std::vector<ntdlib::ntr::GameWord> words = ntdlib::inis::WordsOf(InisRow(game_code));
    words.insert(words.end(), code_words.begin(), code_words.end());
    image.arm9 = ntdlib::testing::CodeWithWords(words).bytes;
    image.files = std::move(files);
    return nds_files::BuildImage(image).first;
}

std::vector<std::pair<std::string, Bytes>> InisFiles()
{
    using ntdlib::testing::inis_files::BgmList;
    using ntdlib::testing::inis_files::ChainChart;
    return {{"data/seq/SS01_e.seq_", ChainChart({0, 1, 2})},
            {"data/bgm/SS01", BgmList(0, 10000, {1})},
            {"data/bgm/title", BgmList(0, ntdlib::inis::kUntilStopped, {4})}};
}

// An iNiS game's songs: the stub's calls of the row (the allocator, the constructor, the request with the title's path
// and the credits' arguments), the bgm list player's frame routine with the object's word, the wait last, the hook, the
// title's file with room for the longest list, and the game's list. A list's song has its file's bytes and the
// stream's loop. A stage's song has its chain as a list until it ends, with its silent lead-in. A stream that no song
// plays gets a list of its own. The previews are left out. The block of a mini is its list at the list file's offset.
void TestInisSongs()
{
    using twosf::rip::Constant;
    using twosf::rip::Result;
    const ntdlib::inis::Game& row = InisRow("AOSE");
    const Bytes image = InisImage("AOSE", InisFiles());
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);
    std::string error;

    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, &*archive, error, 0);

    if (!Check(found.has_value() && error.empty() && found->streams.size() == 3, "AOSE's songs: " + error))
    {
        return;
    }
    Check(found->calls ==
              std::vector<twosf::rip::StubCall>{
                  twosf::rip::MakeCall(row.allocate.address, {Constant(48)}),
                  twosf::rip::MakeCall(row.bgm_construct.address, {Result()}),
                  twosf::rip::MakeCall(row.bgm_request.address,
                                       {Result(), Constant(0x020B3DAB), Constant(1), Constant(0), Constant(0)})},
          "the allocator, the constructor and the request");
    Check(found->frame.routine == row.bgm_frame.address && found->frame.argument == twosf::rip::WordOf(0x020CD32C) &&
              !found->frame.calls_update && found->frame.wait_last,
          "the frame routine with the object's word, the update, then the wait");
    Check(found->hook && found->hook->address == 0x02028934 && found->hook->wait == row.frame_wait.address,
          "the row's hook and wait");
    Check(found->list_file == rom.Find("data/bgm/title")->id && found->list_bytes == 408 &&
              found->list.address == row.list && found->list.entries == 100,
          "the title's file with room for 99 streams, and the game's list");
    const twosf::rip::GameStream& title = found->streams[0];
    const twosf::rip::GameStream& stage = found->streams[1];
    const twosf::rip::GameStream& outside = found->streams[2];
    Check(title.label == "title" && std::ranges::equal(title.list, rom.FileData(rom.Find("data/bgm/title")->id)) &&
              title.loop && title.loop_start == 256 && title.samples == 600 && title.order == std::vector<uint32_t>{0},
          "the title: its file's bytes and its stream's loop");
    Check(stage.label == "SS01" &&
              stage.list == ntdlib::testing::inis_files::BgmList(0, ntdlib::inis::kUntilStopped, {0, 1, 2}) &&
              !stage.loop && !stage.silent && stage.order == std::vector<uint32_t>{0, 1, 2} && stage.arguments.empty(),
          "the stage: its chain as a list until it ends");
    Check(outside.label == "STRM_3" &&
              outside.list == ntdlib::testing::inis_files::BgmList(0, ntdlib::inis::kUntilStopped, {3}),
          "a stream that no song plays gets a list of its own");

    // The target of the stage: the chain from its first sound, the list and the hook to check. The fill writes two
    // samples to the buffer for each of the stream's, the stream's last: the target counts the buffer's samples.
    Check(found->fill.step == 2, "the row's fill: two samples of the buffer for each of the stream's");
    const twosf::rip::StreamTarget target = twosf::rip::GameStreamTarget(rom, archive->file_id, *found, stage, {});
    std::vector<uint32_t> words = {0, 1, 2};
    words.resize(100, 0xFFFFFFFF);
    Check(target.segments.size() == 3 && target.segments[0].silent && !target.segments[1].silent &&
              target.samples == 220 && !target.loop && !twosf::rip::TargetError(target),
          "the stage's chain: the silent lead-in before the first sound");
    const twosf::rip::StreamSegment& sounding = target.segments[1];
    Check(sounding.head_step == 2 && sounding.samples == 100 &&
              sounding.rate == static_cast<double>(ntdlib::sdat::kTimerClockHz) / 512 &&
              sounding.head_offsets == std::vector<uint32_t>(2, 1) && sounding.heads.size() == 2 &&
              sounding.heads[0].size() == 100,
          "a segment of the fill: the buffer's samples, rate and offsets, and the heads of the stream's samples");
    Check(target.list && target.list->address == row.list && target.list->words == words && target.hook == 0x02028934u,
          "the game's list and the hook to check");
    const twosf::rip::StreamTarget looped = twosf::rip::GameStreamTarget(rom, archive->file_id, *found, title, {});
    Check(looped.order.empty() && looped.loop && looped.loop_start == 512 && looped.samples == 1200 &&
              !twosf::rip::TargetError(looped),
          "the title: one stream with its loop");

    // The block of a mini, in a set whose list file has the room of the longest list (GameStreams::list_bytes). A list
    // that fills the room fits. One byte more doesn't.
    std::vector<std::pair<std::string, Bytes>> set_files = InisFiles();
    for (auto& [path, bytes] : set_files)
    {
        if (path == "data/bgm/title")
        {
            bytes.assign(found->list_bytes, 0);
        }
    }
    const Bytes set_image = InisImage("AOSE", set_files);
    const ntdlib::ntr::Rom set = ntdlib::ntr::Rom::Parse(set_image);
    twosf::rip::GameStream fills = stage;
    fills.list.resize(found->list_bytes);
    twosf::rip::GameStream over = stage;
    over.list.resize(found->list_bytes + 1);

    const twosf::rip::ListBlock block = twosf::rip::ListBlockOf(set, *found, stage);

    Check(block.offset == set.Find("data/bgm/title")->start && block.bytes == stage.list,
          "a mini's block: its list at the list file's offset");
    Check(twosf::rip::ListBlockOf(set, *found, fills).bytes.size() == found->list_bytes, "a list that fills the room");
    Check(xsflib::testing::ErrorOf<std::runtime_error>([&] { twosf::rip::ListBlockOf(set, *found, over); }) ==
              "the list of SS01 takes " + std::to_string(over.list.size()) + " bytes, more than the set's " +
                  std::to_string(found->list_bytes) + " of data/bgm/title",
          "a list larger than the room");

    // The row's hook.
    const std::optional<twosf::rip::GameHook> hook = twosf::rip::FindGameHook(rom);
    Check(hook && hook->address == 0x02028934 && hook->wait == row.frame_wait.address && !hook->restart,
          "FindGameHook");
}

// Ouendan's row gives the hook, a wait in Thumb code, and the restart of the sound before every sequence: the game's
// set-up of its sound with the heap of the tutorial's sequences.
void TestInisRestart()
{
    const ntdlib::inis::Game& row = InisRow("AOSJ");
    const Bytes image = InisImage("AOSJ", InisFiles());
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);

    const std::optional<twosf::rip::GameHook> hook = twosf::rip::FindGameHook(rom);

    Check(row.sound_setup.address != 0 && row.sequence_heap_bytes != 0, "Ouendan's row gives the set-up and its heap");
    Check(hook && hook->address == row.hook.address && hook->wait == row.frame_wait.address, "Ouendan's hook and wait");
    Check(hook && hook->restart && !hook->restart->sequence && hook->restart->routine == row.sound_setup.address &&
              hook->restart->argument == 0 && hook->restart->second_argument == row.sequence_heap_bytes,
          "Ouendan's restart before every sequence: the set-up with the tutorial's heap");
}

// SetGameHook puts a row's hook and restart in the code. A stub that the restart's call takes past the decompressor's
// body is refused.
void TestSetGameHook()
{
    twosf::rip::SdatCode code = twosf::testing::TestCode(true);
    code.stub_end = code.stub + static_cast<uint32_t>(twosf::rip::BuildSdatStub(code, 0, 0).bytes.size());
    const twosf::rip::GameHook plain{.address = twosf::testing::kBase + 0x300, .wait = code.wait};
    twosf::rip::GameHook with_restart = plain;
    with_restart.restart =
        twosf::rip::SoundRestart{.routine = twosf::testing::kBase + 0x310, .second_argument = 0x180000};

    twosf::rip::SdatCode plain_code = code;
    twosf::rip::SdatCode restart_code = code;
    const std::optional<std::string> plain_problem = twosf::rip::SetGameHook(plain_code, plain);
    const std::optional<std::string> restart_problem = twosf::rip::SetGameHook(restart_code, with_restart);

    Check(!plain_problem && plain_code.hook == plain.address && !plain_code.restart,
          "a hook without a restart, in a stub that fills the body");
    Check(restart_code.hook == plain.address && restart_code.restart &&
              restart_code.restart->routine == with_restart.restart->routine,
          "the row's restart in the code");
    Check(restart_problem && restart_problem->starts_with("the stub takes "),
          "a stub that the restart takes past the decompressor's body is refused");
}

// A stream that no song plays loops as a list of its own until it's stopped: on its STRM's loop (inis::ListLoopStart),
// and a stream without a loop ends.
void TestInisOutsideLoop()
{
    using ntdlib::testing::inis_files::BgmList;
    using ntdlib::testing::inis_files::ChainChart;
    const Bytes image = InisImage("AOSE", {{"data/seq/SS01_e.seq_", ChainChart({0, 1, 2})},
                                           {"data/bgm/title", BgmList(0, ntdlib::inis::kUntilStopped, {1})}});
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);
    std::string error;

    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, &*archive, error, 0);

    if (!Check(found.has_value() && found->streams.size() == 4, "the songs and two streams outside them: " + error))
    {
        return;
    }
    const twosf::rip::GameStream& ends = found->streams[2];
    const twosf::rip::GameStream& loops = found->streams[3];
    Check(ends.label == "STRM_3" && !ends.loop, "a stream without a loop ends");
    Check(loops.label == "STRM_4" && loops.loop && loops.loop_start == 256 && loops.samples == 600,
          "a stream with a loop loops");
}

// An iNiS game whose chain fills the game's list, whose code differs from the row, or whose archive isn't the one that
// it opens, gets no songs.
void TestInisRefusals()
{
    std::vector<std::pair<std::string, Bytes>> files = InisFiles();
    std::vector<int32_t> long_chain(100, 1);
    files.emplace_back("data/seq/SS02_e.seq_", ntdlib::testing::inis_files::ChainChart(long_chain));
    const Bytes long_image = InisImage("AOSE", files);
    const ntdlib::ntr::Rom long_rom = ntdlib::ntr::Rom::Parse(long_image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(long_rom, ntdlib::ntr::EveryFile(long_rom), false);
    std::string long_error;
    const bool long_none = !twosf::rip::FindGameStreams(long_rom, &*archive, long_error, 0);
    Check(long_none && long_error ==
                           "iNiS's music doesn't read: a chain of 100 streams leaves no room for the -1 that "
                           "ends the game's list of 100 entries",
          "a chain of 100 streams: " + long_error);

    Bytes changed_image = InisImage("AOSE", InisFiles());
    const ntdlib::ntr::Rom unchanged = ntdlib::ntr::Rom::Parse(changed_image);
    changed_image[unchanged.Header().arm9.rom_offset + (0x02028934 - 0x02000000)] ^= 1;
    const ntdlib::ntr::Rom changed = ntdlib::ntr::Rom::Parse(changed_image);
    std::string changed_error;
    Check(!twosf::rip::FindGameStreams(changed, nullptr, changed_error, 0) &&
              changed_error == "the game's code differs from ntdlib's table of iNiS's games" &&
              !twosf::rip::FindGameHook(changed),
          "code that differs: " + changed_error);

    std::string elsewhere_error;
    Check(!twosf::rip::FindGameStreams(unchanged, nullptr, elsewhere_error, 0) && !elsewhere_error.empty(),
          "another sound archive: " + elsewhere_error);
}

// The first hook clock at which a lead of three silent entries of InisImage's stream 0 (40 samples each) reaches the
// end of the players' search less 1 s (LeaveOutLongLead).
constexpr uint64_t kLongLeadHook = []
{
    constexpr uint64_t kClock = ntdlib::ntr::kSystemClockHz;
    constexpr uint64_t kLimitMs = xsflib::player::kMaxLeadMs - 1000;
    constexpr uint64_t kRate = kInisRate;
    return (kLimitMs * kClock * kRate - 120 * kClock * 1000 + kRate * 1000 - 1) / (kRate * 1000);
}();

// The songs of the iNiS game in `rom`, whose sound archive is `archive`, from a hook at `hook_clock`. A failed check
// names `what` and the error where there are none.
std::optional<twosf::rip::GameStreams> InisSongsAt(const ntdlib::ntr::Rom& rom,
                                                   const std::optional<twosf::rip::SoundArchive>& archive,
                                                   uint64_t hook_clock, const std::string& what)
{
    std::string error;
    std::optional<twosf::rip::GameStreams> found =
        archive ? twosf::rip::FindGameStreams(rom, &*archive, error, hook_clock) : std::nullopt;
    Check(found.has_value() && error.empty(), what + ": " + error);

    return found;
}

// A stage whose first sound would come later than the players search for it keeps its first entry and leaves out the
// other silent entries before its first sound: from a hook whose clock and the lead's samples reach the search's end
// less 1 s. One clock earlier keeps every entry. A silent entry between two that sound stays, a lead of one entry
// stays, and a list song's file keeps its bytes.
void TestInisLongLead()
{
    using ntdlib::testing::inis_files::BgmList;
    using ntdlib::testing::inis_files::ChainChart;
    const Bytes image = InisImage("AOSE", {{"data/seq/SS01_e.seq_", ChainChart({0, 0, 0, 1})},
                                           {"data/seq/SS02_e.seq_", ChainChart({0, 1, 0, 2})},
                                           {"data/seq/SS03_e.seq_", ChainChart({0, 3})},
                                           {"data/bgm/title", BgmList(0, ntdlib::inis::kUntilStopped, {0, 0, 0, 4})}});
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);

    const auto songs = [&](uint64_t hook_clock)
    {
        const std::optional<twosf::rip::GameStreams> found = InisSongsAt(rom, archive, hook_clock, "the songs");
        Check(!found || found->streams.size() >= 4, "the songs: four");
        return found ? found->streams : std::vector<twosf::rip::GameStream>{};
    };
    const std::vector<twosf::rip::GameStream> late = songs(kLongLeadHook);
    const std::vector<twosf::rip::GameStream> early = songs(kLongLeadHook - 1);
    const std::vector<twosf::rip::GameStream> boot = songs(0);
    if (late.size() < 4 || early.size() < 4 || boot.size() < 4)
    {
        return;
    }

    const auto list = [](const std::vector<twosf::rip::GameStream>& streams, const std::string& label)
    {
        const auto stream = std::ranges::find(streams, label, &twosf::rip::GameStream::label);
        return stream == streams.end() ? Bytes() : stream->list;
    };
    const twosf::rip::GameStream& trimmed = *std::ranges::find(late, "SS01", &twosf::rip::GameStream::label);
    Check(list(late, "SS01") == BgmList(0, ntdlib::inis::kUntilStopped, {0, 1}) &&
              trimmed.order == std::vector<uint32_t>{0, 1} && trimmed.lead_left_out.entries == 2 &&
              trimmed.lead_left_out.samples == 80 && trimmed.lead_left_out.rate == kInisRate,
          "a lead past the limit: the first entry stays, the next two go");
    Check(list(early, "SS01") == BgmList(0, ntdlib::inis::kUntilStopped, {0, 0, 0, 1}) &&
              list(boot, "SS01") == list(early, "SS01"),
          "a lead one clock under the limit, and a lead from the boot, keep every entry");
    Check(list(late, "SS02") == BgmList(0, ntdlib::inis::kUntilStopped, {0, 1, 0, 2}) &&
              list(late, "SS03") == BgmList(0, ntdlib::inis::kUntilStopped, {0, 3}),
          "a silent entry between two that sound, and a lead of one entry, stay");
    Check(list(late, "title") == BgmList(0, ntdlib::inis::kUntilStopped, {0, 0, 0, 4}),
          "a list song keeps its file's bytes");
}

// A game whose chain step sets the level of each entry (inis::Game::entry_volume), here with Ouendan 2's row. The row
// gives no path in the ARM9 binary: the stub asks for the list file at the stub's text. Each song gives the level of
// each entry of its list from the record volumes (StreamLevel), and a stream that no song plays gets its level. A
// segment that every entry plays at a volume of 0 is silent, whatever its samples. A long lead's trim leaves the same
// entries out of the levels as out of the list. Elite Beat Agents' row gives no levels.
void TestInisEntryLevels()
{
    using ntdlib::testing::inis_files::BgmList;
    using twosf::rip::Constant;
    using twosf::rip::Result;
    using twosf::rip::StreamLevel;
    const ntdlib::inis::Game& row = InisRow("AO2J");
    const auto chart = [&row](const std::vector<int32_t>& chain)
    {
        return ntdlib::testing::inis_files::ChainChart(chain, row.chart_version, row.chart_sections);
    };
    const Bytes image = InisImage("AO2J",
                                  {{"data/seq/OS01_e.seq_", chart({1, 2, 1})},
                                   {"data/seq/OS02_e.seq_", chart({0, 0, 0, 1})},
                                   {"data/bgm/title", BgmList(0, ntdlib::inis::kUntilStopped, {4})}},
                                  {127, 100, 0, 127, 110});
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::optional<twosf::rip::SoundArchive> archive =
        twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);
    const std::optional<twosf::rip::GameStreams> found = InisSongsAt(rom, archive, 0, "Ouendan 2's songs");
    const std::optional<twosf::rip::GameStreams> late = InisSongsAt(rom, archive, kLongLeadHook, "Ouendan 2's songs");
    if (!found || !late)
    {
        return;
    }
    const auto song = [](const twosf::rip::GameStreams& streams, const std::string& label)
    {
        const auto stream = std::ranges::find(streams.streams, label, &twosf::rip::GameStream::label);
        return stream == streams.streams.end() ? twosf::rip::GameStream() : *stream;
    };

    Check(found->calls.size() == 3 &&
              found->calls[2] ==
                  twosf::rip::MakeCall(row.bgm_request.address,
                                       {Result(), twosf::rip::Text(), Constant(1), Constant(0), Constant(0)}) &&
              found->text == row.bgm_file,
          "the request's path is the stub's text");
    const twosf::rip::GameStream stage = song(*found, "OS01");
    Check(stage.levels == std::vector{StreamLevel(100), StreamLevel(0), StreamLevel(100)},
          "a stage: the level of each entry");
    Check(song(*found, "title").levels == std::vector{StreamLevel(110)}, "a list: its stream's level");
    Check(song(*found, "STRM_3").levels == std::vector{StreamLevel(127)}, "a stream that no song plays: its level");
    const twosf::rip::StreamTarget target = twosf::rip::GameStreamTarget(rom, archive->file_id, *found, stage, {});
    Check(target.levels == stage.levels && target.segments.size() == 2 && !target.segments[0].silent &&
              target.segments[1].silent && !twosf::rip::TargetError(target),
          "the target: the levels, and the samples at volume 0 silent");
    const twosf::rip::GameStream trimmed = song(*late, "OS02");
    Check(song(*found, "OS02").levels.size() == 4 && trimmed.order.size() == 2 &&
              trimmed.levels == std::vector{StreamLevel(127), StreamLevel(100)},
          "a long lead's trim keeps the levels with the list");

    const Bytes eba = InisImage("AOSE", InisFiles(), {127, 100, 0, 127, 110});
    const ntdlib::ntr::Rom eba_rom = ntdlib::ntr::Rom::Parse(eba);
    const std::optional<twosf::rip::SoundArchive> eba_archive =
        twosf::rip::FindSoundArchive(eba_rom, ntdlib::ntr::EveryFile(eba_rom), false);
    std::string eba_error;
    const std::optional<twosf::rip::GameStreams> eba_found =
        twosf::rip::FindGameStreams(eba_rom, &*eba_archive, eba_error, 0);
    Check(eba_found && eba_found->text.empty() &&
              std::ranges::all_of(eba_found->streams, [](const auto& stream) { return stream.levels.empty(); }),
          "Elite Beat Agents: the game's path, and no levels: " + eba_error);
}

// The library's stub: a sequence's where the code starts sequences, or else the whole stub of the first sound, a game
// stream's or a stream's. In a game that plays lists, the first game stream's whole stub, also where the code starts
// sequences.
void TestLibraryStub()
{
    twosf::rip::SdatCode sequences = twosf::testing::TestCode(true);
    twosf::rip::SdatCode streams_only = sequences;
    streams_only.start = 0;
    streams_only.stream_start = twosf::testing::kBase + 0x190;
    twosf::rip::GameStreams game_streams{
        .play = twosf::testing::kBase + 0x200,
        .frame = {
            .routine = twosf::testing::kBase + 0x210, .argument = twosf::rip::Constant(16715), .calls_update = false}};
    twosf::rip::GameStream& song = game_streams.streams.emplace_back();
    song.label = "Song 0";
    song.arguments = {0x1234, 500000, 0, 0};

    const Bytes sequence = twosf::rip::LibraryStub(sequences, 0x02100000, nullptr, {.sound = 5, .player = 2}).bytes;
    const Bytes game_stream = twosf::rip::LibraryStub(streams_only, 0, &game_streams, {.game_stream = &song}).bytes;
    const Bytes stream = twosf::rip::LibraryStub(streams_only, 0, &game_streams, {.sound = 7}).bytes;
    twosf::rip::GameStreams lists = game_streams;
    lists.list_file = 3;
    const Bytes list = twosf::rip::LibraryStub(sequences, 0x02100000, &lists, {.sound = 5, .game_stream = &song}).bytes;
    const Bytes list_sequence = twosf::rip::LibraryStub(sequences, 0x02100000, &lists, {.sound = 5}).bytes;

    Check(sequence == twosf::rip::BuildSdatStub(sequences, 0x02100000, 5, twosf::rip::SoundKind::kSequence, 2).bytes,
          "a sequence's stub");
    Check(game_stream == twosf::rip::BuildGameStreamStub(streams_only, game_streams, song).bytes,
          "a game stream's whole stub");
    Check(stream == twosf::rip::BuildSdatStub(streams_only, 0, 7, twosf::rip::SoundKind::kStream).bytes,
          "a stream's whole stub");
    Check(list == twosf::rip::BuildGameStreamStub(sequences, lists, song).bytes,
          "a game that plays lists: the game stream's whole stub");
    Check(list_sequence == twosf::rip::BuildSdatStub(sequences, 0x02100000, 5, twosf::rip::SoundKind::kSequence).bytes,
          "a game that plays lists, without a game stream: the sequence's stub");
    Check(twosf::rip::PlaysLists(&lists) && !twosf::rip::PlaysLists(&game_streams) &&
              !twosf::rip::PlaysLists(nullptr) && !twosf::rip::PlaysLists(std::optional<twosf::rip::GameStreams>()),
          "PlaysLists: a game stream's list file");
}

// Both forms of ntdlib::inis::kStreamTimerRemainder in a song's segments: streams at 11,141 Hz have the record's timer
// 47, which the fill's step of 2 doesn't divide. By default the segment plays at the game's channel timer 0x2E0. With
// --fix-driver-bugs (StreamFill::bugs), Ouendan 2's code with the words of ntdlib's change plays at 0x2F0, twice the
// stream's rate. Elite Beat Agents' code takes no fix (ntdlib::inis::CodeFixesOf): it halves the timer at 0x02047820,
// and its set plays 0x2E0 under the option too.
void TestInisOddTimer()
{
    using ntdlib::testing::inis_files::kOuendan2TimerWords;
    const ntdlib::inis::Game& second = InisRow("AO2J");
    const Bytes chart = ntdlib::testing::inis_files::ChainChart({0, 1, 2}, second.chart_version, second.chart_sections);
    const Bytes agents = InisImage("AOSE", InisFiles(), {}, 11141);
    const Bytes title = ntdlib::testing::inis_files::BgmList(0, ntdlib::inis::kUntilStopped, {4});
    const Bytes ouendan2 =
        InisImage("AO2J", {{"data/seq/OS01_e.seq_", chart}, {"data/bgm/title", title}}, {}, 11141, kOuendan2TimerWords);
    const xsflib::KnownBugs fix(xsflib::KnownBugSetting::kFix, false);
    const double played = static_cast<double>(ntdlib::sdat::kTimerClockHz) / 0x2E0;
    const double fixed = static_cast<double>(ntdlib::sdat::kTimerClockHz) / 0x2F0;

    // The rate of the second segment of `stage`, stream 1 at the record's timer 47, where the fill plays the known bugs
    // of `fill`.
    const auto rate_of = [](const Bytes& image, const std::string& stage, xsflib::KnownBugs bugs,
                            xsflib::KnownBugs fill) -> std::optional<double>
    {
        const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
        const std::optional<twosf::rip::SoundArchive> archive =
            twosf::rip::FindSoundArchive(rom, ntdlib::ntr::EveryFile(rom), false);
        if (!archive || ntdlib::sdat::StreamOf(archive->archive, 1).timer != 47)
        {
            return std::nullopt;
        }
        std::string error;
        const std::optional<twosf::rip::GameStreams> found =
            twosf::rip::FindGameStreams(rom, &*archive, error, 0, bugs);
        if (!found || found->fill.bugs != fill)
        {
            return std::nullopt;
        }
        const auto song = std::ranges::find(found->streams, stage, &twosf::rip::GameStream::label);
        if (song == found->streams.end())
        {
            return std::nullopt;
        }

        return twosf::rip::GameStreamTarget(rom, archive->file_id, *found, *song, {}).segments[1].rate;
    };

    const std::optional<double> second_played = rate_of(ouendan2, "OS01", {}, {});
    const std::optional<double> second_fixed = rate_of(ouendan2, "OS01", fix, fix);
    const std::optional<double> agents_played = rate_of(agents, "SS01", {}, {});
    const std::optional<double> agents_fixed = rate_of(agents, "SS01", fix, {});

    Check(second_played == played, "Ouendan 2, the game's rate: the timer 0x2E0");
    Check(second_fixed == fixed, "Ouendan 2, the fixed rate: the timer 0x2F0");
    Check(agents_played == played && agents_fixed == played,
          "Elite Beat Agents takes no fix: the timer 0x2E0 under --fix-driver-bugs too");
}

} // namespace

int main()
{
    TestStreams();
    TestRefusals();
    TestTarget();
    TestSongTarget();
    TestNspaceSongs();
    TestLibraryStub();
    TestInisSongs();
    TestInisOutsideLoop();
    TestInisRestart();
    TestSetGameHook();
    TestInisRefusals();
    TestInisLongLead();
    TestInisEntryLevels();
    TestInisOddTimer();
    return xsflib::testing::Summary("game streams");
}
