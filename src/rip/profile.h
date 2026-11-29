// SPDX-License-Identifier: MIT

// The profiles of the games whose stub replaces their main loop: where a game's sound driver and the routines that the
// stub calls are in its ARM9 binary, and which files of the cartridge the music reads. A game matches a profile by its
// game code and by the bytes at the start of each of those routines. Beat City plays its music on Universomo's driver,
// and M&M's Break 'Em on a DS build of Krawall (ntdlib/krawall/ntr.h).

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/krawall/ntr.h"
#include "ntdlib/ntr/rom.h"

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
