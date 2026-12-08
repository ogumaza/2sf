// SPDX-License-Identifier: MIT

// The streams that a game starts through a play routine in its code, in place of the SDK's start of a stream. The table
// contains two kinds:
// - The Legend of Zelda: Four Swords Anniversary Edition (USA and Europe, KQ9E and KQ9V) plays streams from files of
//   its own, outside the SDK's sound archive. Its play routine takes a number: a sequence from 400, a stream from 490.
//   A table of stream records in a file of the game gives each stream's file, its format and its loop.
// - n-Space's games play each song as a chain of the sound archive's streams (ntdlib/nspace): Call of Duty 4: Modern
//   Warfare (USA, YCOE) and 007: Blood Stone (USA, BJBE). The play routine, PlaySong, takes the song's hash, a fade-out
//   time and two flags, and queues the song's start. The game's command runner starts it and plays the chain through
//   the SDK's stream player with a callback. ntdlib's nspace gives the routines, the music bank and each song's chain.
// - iNiS's rhythm games play each song as a list of the sound archive's streams back to back (ntdlib/inis): Elite Beat
//   Agents (USA, AOSE). The game's bgm list player reads a list from a file of `data/bgm` and plays it through the
//   game's list player. A set keeps one of those files, `inis::Game::bgm_file`, with room for the longest list, and a
//   mini is that file's bytes: the song's list (inis::ListOf). The stub is the same for every mini: it makes the bgm
//   object as the game's scenes do, asks for the file, then calls the bgm list player's frame routine and the update
//   once a frame. The hook is a routine of the game's row that the boot reaches once the archive is open (GameHook):
//   the first update comes before it.
//
// A game stream's mini is a stub that calls the play routine with the stream's arguments, then calls the game's frame
// routine once a frame, in place of the library's stub (BuildCallStub). Four Swords' frame routine updates the game's
// stream objects and calls the update of the SDK's sound library. n-Space's frame routine is the command runner, which
// takes the time of a frame, and the stub calls the update after it, as the game's frame does. Each stream file goes in
// a library of its own at its offset in the image, where the set's library has zeros: a file of the image, or a stream
// file of the sound archive that the library reserves. A file that a boot reads before the hook stays in the set's
// library, and its stream requires no second library.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/ntr/rom.h"
#include "ntdlib/sdat/formats.h"
#include "xsflib/known_bugs.h"

#include "rip/sdat_set.h"
#include "rip/stream_set.h"

namespace twosf::rip
{

// Where a game's row puts the hook (SdatCode::hook), and the game's wait for a frame. Where the row gives the set-up of
// the sound for its sequence chart (inis::Game::sound_setup), the restart before every sequence: the set-up with the
// chart's heap. Ouendan's sound archive contains only the tutorial's sequences.
struct GameHook
{
    uint32_t address = 0;
    uint32_t wait = 0;
    std::optional<SoundRestart> restart;
};

// The hook of `rom`'s game where a row of a game whose music plays through its code gives one (inis::Game::hook), or
// nothing.
std::optional<GameHook> FindGameHook(const ntdlib::ntr::Rom& rom);

// Puts `hook` in `code`: the hook's address, and its restart where it gives one. Why the stub then doesn't fit in the
// start-up decompressor's body (StubSizeProblem), or nothing. A restart adds the call of the game's start-up of its
// sound to the stub.
std::optional<std::string> SetGameHook(SdatCode& code, const GameHook& hook);

// A stream of the sound archive that a game stream plays: a segment of a song's chain.
struct GameSegment
{
    uint32_t stream = 0;  // the archive's stream
    uint32_t samples = 0; // from the stream's header
    uint32_t rate = 0;    // in Hz, from the stream's header
};

// The silent entries that a stage's list leaves out before its first sound, where that sound would come later than the
// players search for it (xsflib::player::kMaxLeadMs): the entries, their samples, and the rate of the chain's first
// stream.
struct LeadLeftOut
{
    uint32_t entries = 0;
    uint64_t samples = 0;
    uint32_t rate = 0;
};

// A stream that the game's play routine starts with `arguments`.
//
// A stream from a file of the image (Four Swords) has no `segments`. Its record gives the file, the rate, the samples
// and the loop.
//
// A song of the sound archive's streams (n-Space) has `segments`, each stream once, in the order of first play. `order`
// gives the segments in the order of play up to the end of the song's first pass, each play once, and play goes back to
// the entry `loop_entry` of the order after the last. A song whose loop is silent ends after its first pass: its order
// leaves out the loop, and it has no loop entry. A song whose every sample is silent is `silent`, and the set leaves it
// out.
//
// A song of a game that plays lists (iNiS) has `list`, the bytes of its list file, and no arguments. Its segments and
// order are the list's streams. A list that loops (inis::Song::loop_start) has `loop`, `loop_start` and `samples` of
// its one stream. `same` names the charts that play the same song (inis::Song::same). A stage whose first sound would
// come later than the players search for it keeps its first entry and leaves out the other silent entries before the
// first sound (`lead_left_out`). In a game whose chain step sets the level of each entry (inis::Game::entry_volume),
// `levels` gives the level of the stream's channels while each entry of the order plays (StreamTarget::levels).
struct GameStream
{
    std::string label;
    std::vector<uint32_t> arguments; // at most kRegisterArguments
    std::vector<uint8_t> list;
    std::vector<std::string> same;

    uint32_t file_id = 0;    // the image's file
    uint32_t rate = 0;       // the samples a second
    uint32_t samples = 0;    // the samples of the file
    uint32_t loop_start = 0; // the loop's first sample
    bool loop = false;

    std::vector<GameSegment> segments;
    std::vector<uint32_t> order;
    std::optional<std::size_t> loop_entry;
    bool silent = false;
    LeadLeftOut lead_left_out;
    std::vector<ChannelLevel> levels;
};

// The list of a game that plays lists, which a mini's run checks once the stream sounds: the game's list at `address`
// must hold the song's streams, then -1 up to `entries` words.
struct ListPlace
{
    uint32_t address = 0;
    uint32_t entries = 0;
};

// The game streams of an image: the play routine, the frame routine and the streams, in the order of the table: Four
// Swords' by their numbers, n-Space's songs in the music bank's order, iNiS's songs in the order of inis::SongsOf and
// then the streams that no song plays, by number.
//
// A game that plays lists (iNiS) has the stub's `calls` in place of the play routine's, the same for every mini, the
// stub's `text` where a call takes a text's address (BuildCallStub), the hook (GameHook), the file of `list_file` whose
// bytes a mini replaces, with room for `list_bytes`, the game's list (ListPlace), and the game's fill of the stream's
// buffers (StreamFill).
struct GameStreams
{
    uint32_t play = 0;
    FrameRoutine frame;
    std::vector<GameStream> streams;

    std::vector<StubCall> calls;
    std::string text;
    std::optional<GameHook> hook;
    std::optional<uint32_t> list_file;
    uint32_t list_bytes = 0;
    ListPlace list;
    StreamFill fill;
};

// The game streams of `rom`, whose sound archive is `found` (FindSoundArchive), or null where the image has none.
// Nothing for a game outside the table. For a game in the table whose code, records or music bank differ from what the
// table expects, nothing, with the reason in `error`. `hook_clock` is the hook's clock on the boot with no backup
// memory, in the system's clock: an iNiS stage's lead counts from there (GameStream::lead_left_out). `bugs` gives the
// known bugs of iNiS's stream player that the set plays (StreamFill::bugs).
std::optional<GameStreams> FindGameStreams(const ntdlib::ntr::Rom& rom, const SoundArchive* found, std::string& error,
                                           uint64_t hook_clock, xsflib::KnownBugs bugs = {});

// Whether the songs of `streams` play through a game's list player (GameStreams::list_file). False without streams. The
// library of such a set contains the stub of a song, and the mini of a sequence the whole stub of the sequence.
bool PlaysLists(const GameStreams* streams);
bool PlaysLists(const std::optional<GameStreams>& streams);

// The stub of `stream`'s mini at the stub's address of `code`: the play routine's call with the stream's arguments, or
// `streams.calls`, then the frames, each with a call of the frame routine (BuildCallStub). Throws std::runtime_error
// when the stub doesn't fit in the decompressor's body.
SdatStub BuildGameStreamStub(const SdatCode& code, const GameStreams& streams, const GameStream& stream);

// The first sound of a set, which the library's stub starts (LibraryStub): a sequence's sound ID with its record's
// player, a stream's number, or a game stream.
struct LibrarySound
{
    uint32_t sound = 0;
    std::optional<uint32_t> player;
    const GameStream* game_stream = nullptr;
};

// The stub of a set's library for `code`, the sound heap at the hook `heap` (0 without one) and the set's first sound
// `first`. For a game stream of a game that plays lists (PlaysLists), its stub (BuildGameStreamStub). Where the game's
// code starts sequences (StartsSequences), the stub of the sequence. Otherwise the whole stub of the first sound: a
// game stream's of `streams`, or else a stream's.
SdatStub LibraryStub(const SdatCode& code, uint32_t heap, const GameStreams* streams, const LibrarySound& first);

// The block of `stream`'s mini in a game that plays lists (PlaysLists): the list's bytes at the list file's
// offset in `set`, the set's image. Throws std::runtime_error for a list larger than that file in the set.
struct ListBlock
{
    uint32_t offset = 0;
    std::vector<uint8_t> bytes;
};

ListBlock ListBlockOf(const ntdlib::ntr::Rom& set, const GameStreams& streams, const GameStream& stream);

// The archive's files that `stream` plays: each segment's stream file, in the order of the segments. Empty for a
// stream from a file of the image.
std::vector<uint32_t> GameStreamFiles(const ntdlib::sdat::Archive& archive, const GameStream& stream);

// The target of `stream`'s mini run (RunStreamMini), in `rom`, the set's image with the stream's files in place, whose
// sound archive is the image's file `archive_file`. The files of `reserved` (CutArchive) other than the stream's are
// left out. Only the lists of the driver's commands after the hook count.
//
// A stream from a file of the image: one channel set up at the record's rate, samples and loop, with data that start
// with the stream file's first 0x200 bytes.
//
// A song: a chain of its segments in its order (SetChain), with its loop entry. The run finds the start and each join
// by the heads that the channels play (StreamTarget::played_head, ArchiveStreamSegment). Each segment gives its
// header's rate. A list of one stream is that stream, with its header's loop. A song of a game that plays lists
// (`streams.list_file`) also has the game's list and the hook to check (StreamTarget::list, StreamTarget::hook).
// Throws xsflib::FormatError for a list of several streams that loops: a chain loops only to an entry's start.
StreamTarget GameStreamTarget(const ntdlib::ntr::Rom& rom, uint32_t archive_file, const GameStreams& streams,
                              const GameStream& stream, const std::set<uint32_t>& reserved);

} // namespace twosf::rip
