// SPDX-License-Identifier: MIT

// The profiles of the games whose stub replaces their main loop: where a game's sound driver and the routines that the
// stub calls are in its ARM9 binary, and which files of the cartridge the music reads. A game matches a profile by its
// game code and by the bytes at the start of each of those routines. Beat City plays its music on Universomo's driver,
// and M&M's Break 'Em on a DS build of Krawall (ntdlib/krawall/ntr.h). A last profile names the stream manager of Grand
// Theft Auto: Chinatown Wars, whose stub replaces the end of the game's start-up (WadStreamProfile).

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/krawall/ntr.h"
#include "ntdlib/ntr/rom.h"

#include "rip/arm_code.h"

namespace twosf::rip
{

// A routine of the game that a profile names, with the first 8 bytes that the game has there.
struct Routine
{
    uint32_t address = 0;
    std::array<uint8_t, 8> start = {};
};

// A game whose stub replaces its main loop: the game's main function calls the loop once the SDK, the file system and
// the sound are set up. The stub goes over the loop. It starts one piece, then plays on frame by frame as the loop
// does. The set keeps the files that the music reads (rip/set.h).
struct MainLoopGame
{
    std::string_view game_code; // such as "BEYE"

    // The game's main loop, and the bytes that the stub may take there.
    Routine main_loop;
    uint32_t main_loop_size = 0;

    // A routine that the main function calls before the main loop. The set doesn't require it, and it returns at once
    // in the set. An address of 0 names none.
    Routine skipped;

    // The files that the set reads, by the end of their paths.
    std::vector<std::string_view> kept_suffixes;
};

// A game whose music plays on Universomo's sound driver. The stub loads one song with the game's loader, starts it,
// then calls the driver's update once a frame as the main loop does.
struct UniversomoProfile
{
    MainLoopGame game;

    // The driver's object, whose address each of the driver's routines takes first.
    uint32_t engine = 0;

    // The driver's loader (engine, path, number), its start (engine, index, loop, first channel), and its update
    // (engine).
    Routine load;
    Routine start;
    Routine update;

    // The SDK's routines that the main loop calls each frame: OS_WaitVBlankIntr, SND_RecvCommandReply and
    // SND_FlushCommand.
    Routine wait_vblank;
    Routine receive_reply;
    Routine flush;

    // The path of the table of sounds.
    std::string_view sound_table;
};

// A game whose music plays on a DS build of Krawall. ntdlib's row of the game (krawall::NtrGame), one for each version,
// gives the main loop, the routine that plays a music file and the stream's callback. The stub calls that routine with
// the name of one music file and a loop of 1, as the game does for every piece. Then it waits for each frame
// (OS_WaitVBlankIntr). The SDK's stream calls the mixer: no work of the main loop plays the music.
struct KrawallProfile
{
    MainLoopGame game;
    ntdlib::krawall::NtrGame row;
    uint32_t wait_vblank = 0; // OS_WaitVBlankIntr, from ntdlib's search of the SDK's routines
};

// A game that plays its music as streams from the file container ROM.TOC and ROM.WAD (ntdlib/rockstar/wad.h), on its
// stream manager (ntdlib/rockstar/streams.h). The stub replaces the rest of the game's start-up from the hook on, where
// the game would set up its save. In place of the save, it sets a new game's state. It starts one stream with the
// manager's request, then plays on frame by frame as the game's frame does. Every address is in the game's ARM9 binary.
// A routine in Thumb code has bit 0 set in its address.
struct WadStreamProfile
{
    std::string_view game_code; // such as "YGXE"

    // The hook, an instruction of Thumb code at a multiple of 4, and the bytes that the stub may take from it.
    Routine hook;
    uint32_t hook_size = 0;

    // The changes of the game's code that let the stub run the game's frame. The ripper boots the game with them and
    // makes the set from that image (PatchedImage).
    std::span<const ntdlib::ntr::GamePatch> patches = {};

    // The stream manager's object, the object of the game's sound, and the object of the sound's frame.
    uint32_t manager = 0;
    uint32_t sound = 0;
    uint32_t frame = 0;

    // The request of a stream (manager, stream), and the sound's work in each frame of the game: before (sound), the
    // frame (frame), which sets the streams' volumes and calls the manager's update last, and after (sound). The last
    // sends the driver's commands.
    Routine request;
    Routine sound_before;
    Routine sound_frame;
    Routine sound_after;

    // The predicate of the streams that the game plays at the music's volume: it reads the current stream from
    // `current_stream`, and returns 0 for such a stream.
    Routine music_volume;
    uint32_t current_stream = 0;

    // The arrays of a word for each stream that the request leaves as they are for a station: the milliseconds played,
    // the place in the stream's file, and the clock of the stream's start. A stub sets them as the request does for any
    // other stream: 0, 0 and -1. The stream then plays from its head.
    uint32_t played_ms = 0;
    uint32_t place = 0;
    uint32_t start_clock = 0;

    // The game's reset of its state to a new game's (state), which sets the options' defaults: the volumes of the music
    // and of the effects, which the sound's work reads each frame. The save's set-up calls it, and a stub calls it in
    // its place.
    Routine new_game;
    uint32_t state = 0;

    // The byte that counts down the frames after the sound's set-up. While it isn't 0, the manager holds every stream's
    // level at 0. A stub sets it to 0: the game requests its music long after the count ends.
    uint32_t mute_frames = 0;

    // The word of the stream that played last. The manager's first update adds the time since the boot to that stream's
    // milliseconds played: a stub sets it to another stream than its stream.
    uint32_t last_stream = 0;

    // The table of the radio stations' streams, words up to -1.
    uint32_t stations = 0;

    // The vertical blanks of a frame of the game.
    uint32_t frame_blanks = 0;
};

// Whether a profile of a stream manager lists the game whose header gives `game_code`.
bool ListsWadStreamGame(std::string_view game_code);

// The profile of `rom`'s stream manager, or null with `error` set when 2sfrip supports no such game with its code, or
// when its code differs from the profile's.
const WadStreamProfile* FindWadStreamProfile(const ntdlib::ntr::Rom& rom, std::string& error);

// The label of song `song`, for its title tag and its file's name: "Song N" for music and "Effect N" for a sound
// effect.
std::string SongLabel(uint32_t song, bool music);

// Whether a profile of Universomo's driver lists the game whose header gives `game_code`.
bool ListsUniversomoGame(std::string_view game_code);

// The profile of `rom`, or null with `error` set when 2sfrip supports no game on Universomo's driver with its code, or
// when its code differs from the profile's. The caller has checked that the secure area is decrypted
// (SecureAreaDecrypted).
const UniversomoProfile* FindUniversomoProfile(const ntdlib::ntr::Rom& rom, std::string& error);

// Whether a profile of Krawall lists the game whose header gives `game_code`.
bool ListsKrawallGame(std::string_view game_code);

// The profile of `rom` on Krawall, from ntdlib's row of its version. Returns nothing, with `error` set, when ntdlib has
// no row of the game's version and code, when the main loop's first bytes differ from the profile's, or when the search
// of the SDK's routines doesn't find exactly one OS_WaitVBlankIntr.
std::optional<KrawallProfile> FindKrawallProfile(const ntdlib::ntr::Rom& rom, std::string& error);

// Whether the ARM9 binary starts with 0xE7FFDEFF twice. It does once the secure area is decrypted. A set runs the
// game's start-up, and the encrypted area would crash it.
bool SecureAreaDecrypted(const ntdlib::ntr::Rom& rom);

} // namespace twosf::rip
