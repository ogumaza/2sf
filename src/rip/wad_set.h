// SPDX-License-Identifier: MIT

// The set of a game that plays its music as streams from the file container ROM.TOC and ROM.WAD, on its stream manager
// (rip/profile.h, WadStreamProfile): the stub, the library's image, the minis' blocks, the radio stations and the
// streams that the game plays at the music's volume.
//
// The library is the game's image cut down to the files that the boots read before the hook. ROM.WAD stays at its size
// with the ranges that the boots read, and zeros elsewhere: the stream file is zeros there. Each stream goes in a
// second library of its own, at the stream's place in the library's image. A stream's mini names the set's library as
// `_lib` and the stream's library as `_lib2`. Its block writes the stub's data: the stream's number, the addresses of
// the stream's words in the three arrays that the stub sets (WadStreamProfile::played_ms), and a stream other than
// its stream for the word of the stream that played last (WadStreamProfile::last_stream).

#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/rom.h"

#include "rip/profile.h"

namespace twosf::rip
{

// A stub's code and data, from the hook, and where its data are from its start.
struct WadStub
{
    std::vector<uint8_t> bytes;
    uint32_t data_offset = 0;
};

// Assembles the stub of `profile`, with `wait_vblank`, the game's OS_WaitVBlankIntr. The stub sets a new game's state,
// the stream's words in the three arrays and the stream that played last. It requests the stream, then runs the
// sound's part of the game's frame for ever: the sound's work before the sound's frame, the frame and the work after
// it, then WaitVBlankIntr once for each vertical blank of the game's frame. The stub starts stream 0 until a mini sets
// its data.
WadStub BuildWadStub(const WadStreamProfile& profile, uint32_t wait_vblank);

// The stub's data for `stream`, as a mini writes them.
std::vector<uint8_t> WadStartWords(const WadStreamProfile& profile, uint32_t stream);

// A library's image, and the offset in the image of the stub's data.
struct WadSet
{
    std::vector<uint8_t> image;
    uint32_t start_word = 0;
};

// The library of `rom` with `stub` at the profile's hook and the files `files` by ID (ntdlib::ntr::WriteCompactImage).
// Throws std::runtime_error when the stub doesn't fit in WadStreamProfile::hook_size.
WadSet MakeWadSet(const ntdlib::ntr::Rom& rom, const WadStreamProfile& profile, const WadStub& stub,
                  const std::map<uint32_t, std::vector<uint8_t>>& files);

// The streams of the radio stations, in the order of the game's table (WadStreamProfile::stations), read from `arm9`,
// the ARM9 binary decompressed. Throws std::runtime_error when the table has no end within 64 words, or a word that
// isn't a stream of `streams`.
std::vector<uint32_t> StationStreams(const ntdlib::ntr::LoadedCode& arm9, const WadStreamProfile& profile,
                                     uint32_t streams);

// For each of `streams` streams, whether the game plays it at the music's volume: the game's predicate
// (WadStreamProfile::music_volume) on ntdlib's DS, in the boot of `image`, a library, at the hook. Throws
// std::runtime_error when the boot doesn't reach the hook within 30 s.
std::vector<bool> MusicVolumeStreams(std::span<const uint8_t> image, const WadStreamProfile& profile, uint32_t streams);

} // namespace twosf::rip
