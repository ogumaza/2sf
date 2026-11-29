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

#include "rip/sdat_set.h"
#include "rip/stream_set.h"

namespace twosf::rip
{

// A stream of the sound archive that a game stream plays: a segment of a song's chain.
struct GameSegment
{
    uint32_t stream = 0;  // the archive's stream
    uint32_t samples = 0; // from the stream's header
    uint32_t rate = 0;    // in Hz, from the stream's header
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
struct GameStream
{
    std::string label;
    std::vector<uint32_t> arguments; // at most kRegisterArguments

    uint32_t file_id = 0;    // the image's file
    uint32_t rate = 0;       // the samples a second
    uint32_t samples = 0;    // the samples of the file
    uint32_t loop_start = 0; // the loop's first sample
    bool loop = false;

    std::vector<GameSegment> segments;
    std::vector<uint32_t> order;
    std::optional<std::size_t> loop_entry;
    bool silent = false;
};

// The game streams of an image: the play routine, the frame routine and the streams, in the order of the table: Four
// Swords' by their numbers, n-Space's songs in the music bank's order.
struct GameStreams
{
    uint32_t play = 0;
    FrameRoutine frame;
    std::vector<GameStream> streams;
};

// The game streams of `rom`, whose sound archive is `found` (FindSoundArchive), or null where the image has none.
// Nothing for a game outside the table. For a game in the table whose code, records or music bank differ from what the
// table expects, nothing, with the reason in `error`.
std::optional<GameStreams> FindGameStreams(const ntdlib::ntr::Rom& rom, const SoundArchive* found, std::string& error);

// The stub of `stream`'s mini at the stub's address of `code`: the play routine's call with the stream's arguments,
// then the frames, each with a call of the frame routine (BuildCallStub). Throws std::runtime_error when the stub
// doesn't fit in the decompressor's body.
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
// `first`. Where the game's code starts sequences (StartsSequences), the stub of the sequence. Otherwise the whole stub
// of the first sound: a game stream's of `streams` (BuildGameStreamStub), or else a stream's.
SdatStub LibraryStub(const SdatCode& code, uint32_t heap, const GameStreams* streams, const LibrarySound& first);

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
// header's rate.
StreamTarget GameStreamTarget(const ntdlib::ntr::Rom& rom, uint32_t archive_file, const GameStream& stream,
                              const std::set<uint32_t>& reserved);

} // namespace twosf::rip
