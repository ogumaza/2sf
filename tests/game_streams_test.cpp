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
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/nspace/game.h"
#include "ntdlib/nspace/song.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/sdat/decode.h"
#include "ntdlib/sdat/files.h"
#include "ntdlib/sdat/formats.h"
#include "ntdlib/sdat/layout.h"
#include "ntdlib/testing/nds_files.h"
#include "ntdlib/testing/nspace_files.h"
#include "ntdlib/wave/adpcm.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "backup_image.h"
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
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, nullptr, error);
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
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(other), nullptr, error) && error.empty(),
          "a game outside the table");

    std::vector<std::pair<uint32_t, uint32_t>> words = kPlayWords;
    words[1].second = 0x1EB;
    const Bytes changed = StreamImage("KQ9E", kRecords, words);
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(changed), nullptr, error) &&
              error == "the game's play routine differs from the table's at 0x0208D4F4",
          "a changed word: " + error);

    error.clear();
    Bytes other_magic = kRecords;
    other_magic[0] = 'X';
    const Bytes no_table = StreamImage("KQ9E", other_magic);
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(no_table), nullptr, error) &&
              error == "the stream records' file has no section table",
          "another magic: " + error);

    error.clear();
    const Bytes missing = StreamImage("KQ9E", RecordsFile({Record(0, 0x100, 16384, 0, true, "yum_fie.wave")}));
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(missing), nullptr, error) &&
              error == "a stream record names yum_fie.wave, which the image doesn't have",
          "a missing file: " + error);

    error.clear();
    const Bytes stereo = StreamImage("KQ9E", RecordsFile({Record(0, 0x100, 16384, 1, true, "zelda_tit.wave")}));
    Check(!twosf::rip::FindGameStreams(ntdlib::ntr::Rom::Parse(stereo), nullptr, error) &&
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
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, nullptr, error);
    if (!Check(found.has_value() && found->streams.size() == 2, "KQ9E's streams: " + error))
    {
        return;
    }

    const ntdlib::ntr::RomFile& file = *rom.Find("tri_gnd.wave");
    const std::set<uint32_t> reserved = {7, 9};

    const twosf::rip::StreamTarget target = twosf::rip::GameStreamTarget(rom, 0, found->streams[1], reserved);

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
    const twosf::rip::StreamTarget ends = twosf::rip::GameStreamTarget(rom, ids[0], song, reserved);
    song.order = {0, 1};
    song.loop_entry = 1;
    const twosf::rip::StreamTarget loops = twosf::rip::GameStreamTarget(rom, ids[0], song, reserved);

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
        twosf::rip::FindSoundArchive(rom, twosf::rip::EveryFile(rom), false);
    const Bytes unread_image = NspaceImage("CTWE");
    const Bytes changed_image = NspaceImage("BJBE", true);
    const ntdlib::ntr::Rom unread = ntdlib::ntr::Rom::Parse(unread_image);
    const ntdlib::ntr::Rom changed = ntdlib::ntr::Rom::Parse(changed_image);

    std::string error;
    const std::optional<twosf::rip::GameStreams> found = twosf::rip::FindGameStreams(rom, &*archive, error);
    std::string unread_error;
    const bool unread_none = !twosf::rip::FindGameStreams(unread, &*archive, unread_error);
    std::string changed_error;
    const bool changed_none = !twosf::rip::FindGameStreams(changed, &*archive, changed_error);
    std::string elsewhere_error;
    const bool elsewhere_none = !twosf::rip::FindGameStreams(rom, nullptr, elsewhere_error);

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
              found->frame.argument == 16715u && !found->frame.calls_update,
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

// The library's stub: a sequence's where the code starts sequences, or else the whole stub of the first sound, a game
// stream's or a stream's.
void TestLibraryStub()
{
    twosf::rip::SdatCode sequences = twosf::testing::TestCode(true);
    twosf::rip::SdatCode streams_only = sequences;
    streams_only.start = 0;
    streams_only.stream_start = twosf::testing::kBase + 0x190;
    twosf::rip::GameStreams game_streams{
        .play = twosf::testing::kBase + 0x200,
        .frame = {.routine = twosf::testing::kBase + 0x210, .argument = 16715, .calls_update = false}};
    twosf::rip::GameStream& song = game_streams.streams.emplace_back();
    song.label = "Song 0";
    song.arguments = {0x1234, 500000, 0, 0};

    const Bytes sequence = twosf::rip::LibraryStub(sequences, 0x02100000, nullptr, {.sound = 5, .player = 2}).bytes;
    const Bytes game_stream = twosf::rip::LibraryStub(streams_only, 0, &game_streams, {.game_stream = &song}).bytes;
    const Bytes stream = twosf::rip::LibraryStub(streams_only, 0, &game_streams, {.sound = 7}).bytes;

    Check(sequence == twosf::rip::BuildSdatStub(sequences, 0x02100000, 5, twosf::rip::SoundKind::kSequence, 2).bytes,
          "a sequence's stub");
    Check(game_stream == twosf::rip::BuildGameStreamStub(streams_only, game_streams, song).bytes,
          "a game stream's whole stub");
    Check(stream == twosf::rip::BuildSdatStub(streams_only, 0, 7, twosf::rip::SoundKind::kStream).bytes,
          "a stream's whole stub");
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
    return xsflib::testing::Summary("game streams");
}
