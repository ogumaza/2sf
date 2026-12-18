// SPDX-License-Identifier: MIT

// The set of a game on Amaze Entertainment's module player (ntdlib/amaze/game.h), such as LEGO Star Wars II: The
// Original Trilogy: the profile, the library's image, the minis' blocks and a mini's run on ntdlib's DS.
//
// The set runs the game's code. ntdlib's stub (ntdlib/amaze/run.h) takes the place of the main loop's first routine,
// and the save set-up returns at once. The stub sets the two options from the game's defaults, plays a music number
// from a section, sets the player volume to a level and waits for each frame. Its three data words are the number, the
// section and the level. A mini writes the words that differ from the library's. The library keeps the files that the
// boots read before the hook. SoundData.rom stays at its size with the card pages that the boots and the minis' runs
// read, and zeros elsewhere.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ntdlib/amaze/game.h"
#include "ntdlib/amaze/run.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"

#include "rip/boots.h"
#include "twosf/twosf_file.h"

namespace twosf::rip
{

// The DS's rate of vertical blanks, the step of the walks and the runs (ntdlib/amaze/run.h).
constexpr double kVBlankHz =
    static_cast<double>(ntdlib::ntr::kSystemClockHz) / static_cast<double>(ntdlib::ntr::kFrameCycles);

// A game on Amaze Entertainment's module player: ntdlib's row of the game and the SDK's routines that the stub calls
// and the run hooks. The hook is the main loop's first routine, where the stub goes.
struct AmazeProfile
{
    const ntdlib::amaze::Game* game = nullptr;
    ntdlib::amaze::SdkRoutines sdk;
};

// Whether ntdlib has a row of Amaze Entertainment's module player for the game whose header gives `game_code`.
bool ListsAmazeGame(std::string_view game_code);

// The profile of `rom`, or nothing with `error` set when ntdlib has no row of the game's code and version, when the
// game's code differs from the row's, or when the search of the SDK's routines fails.
std::optional<AmazeProfile> FindAmazeProfile(const ntdlib::ntr::Rom& rom, std::string& error);

// The image of the game's boots: `rom` with its ARM9 binary decompressed, the save set-up returning at once, and every
// file kept whole. Without a backup memory, the save set-up calls the game's fatal error routine.
std::vector<uint8_t> AmazeBootImage(const ntdlib::ntr::Rom& rom, const AmazeProfile& profile);

// A library's image, and the offset in the image of the stub's first data word, the music number's.
struct AmazeSet
{
    std::vector<uint8_t> image;
    uint32_t words = 0;
    ntdlib::amaze::StubWords library_words;
};

// The library of `boot_rom`, an image of AmazeBootImage, with the stub and its data words `words` in place, and the
// files `files` by ID (ntdlib::ntr::WriteCompactImage).
AmazeSet MakeAmazeSet(const ntdlib::ntr::Rom& boot_rom, const AmazeProfile& profile,
                      const ntdlib::amaze::StubWords& words, const std::map<uint32_t, std::vector<uint8_t>>& files);

// The block of the mini that plays with `words`: the stub's data words from the first that differs from the library's
// to the last that does. An empty block at the words' offset when none differs.
Block AmazeMiniBlock(const AmazeSet& set, const ntdlib::amaze::StubWords& words);

// What a mini's run on one boot gives.
struct AmazeMiniRun
{
    BootRun boot;
    double first_tick_ms = 0; // from the boot to the start of the piece's first tick
};

// Boots `image`, a set's image with a mini in place, on `boot`, and plays the mini's piece for a few seconds from its
// first tick. The run fails when the first tick doesn't come within the boot's seconds, when the stub doesn't call the
// game's play routine once with the number and the section of `words` before it, when the first tick plays at another
// player volume than the level of `words`, when the piece makes no sound in those seconds, and when a card read after
// the hook reaches no range of `kept` (ReadOutsideSetError).
AmazeMiniRun RunAmazeMini(std::span<const uint8_t> image, const AmazeProfile& profile, const SetBoot& boot,
                          const ntdlib::amaze::StubWords& words, std::span<const std::pair<uint32_t, uint32_t>> kept);

} // namespace twosf::rip
