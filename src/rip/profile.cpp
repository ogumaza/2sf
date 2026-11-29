// SPDX-License-Identifier: MIT

#include "rip/profile.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/krawall/ntr.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/sound_routines.h"
#include "xsflib/bytes.h"

#include "rip/library_name.h"

namespace twosf::rip
{

namespace
{

// Beat City (USA), NTR-BEYE. Every address is in the game's ARM9 binary. The cartridge stores the binary uncompressed.
// The game plays song 105 at its title screen.
const UniversomoProfile kBeatCity = {
    .game =
        {
            .game_code = "BEYE",
            .main_loop = {0x020350E0, {0x10, 0x40, 0x2D, 0xE9, 0x20, 0xD0, 0x4D, 0xE2}},
            .main_loop_size = 0x2B0,
            .skipped = {0x020344B4, {0x38, 0x40, 0x2D, 0xE9, 0x28, 0xD0, 0x4D, 0xE2}},
            // The game reads the message for a removed card before its main loop. Without the file's bytes, a set
            // boots in melonDS but plays nothing.
            .kept_suffixes = {".ums", "/samplebank.usb", "/card-removed-message.png"},
        },
    .engine = 0x020E0DBC,
    .load = {0x0202C17C, {0xF0, 0x4F, 0x2D, 0xE9, 0x47, 0xDF, 0x4D, 0xE2}},
    .start = {0x0202CB58, {0xF0, 0x41, 0x2D, 0xE9, 0x00, 0x70, 0xA0, 0xE1}},
    .update = {0x0202CE98, {0xF8, 0x43, 0x2D, 0xE9, 0x00, 0x40, 0xA0, 0xE1}},
    .wait_vblank = {0x02004580, {0x08, 0x40, 0x2D, 0xE9, 0x01, 0x00, 0xA0, 0xE3}},
    .receive_reply = {0x02005124, {0x70, 0x40, 0x2D, 0xE9, 0x00, 0x50, 0xA0, 0xE1}},
    .flush = {0x020052F4, {0xF8, 0x4F, 0x2D, 0xE9, 0x00, 0xA0, 0xA0, 0xE1}},
    .sound_table = "audio",
};

const UniversomoProfile* const kUniversomoProfiles[] = {&kBeatCity};

// M&M's Break 'Em (USA), NTR-A2VE, both versions. ntdlib's rows give the addresses: the main loop starts at 0x020266BC
// in version 0 and 0x0202673C in version 1, with the same bytes. The loop and the code after it that returns run to the
// function's literal pool, 0xC8 bytes on. The music files and the samples are the sound folder's .mus and .sfx files.
// The boot loads every sample, and the play routine loads the samples of its file again.
const MainLoopGame kBreakEm = {
    .game_code = "A2VE",
    .main_loop = {0, {0x8A, 0x92, 0x00, 0xEB, 0x00, 0x10, 0x98, 0xE5}},
    .main_loop_size = 0xC8,
    .kept_suffixes = {".mus", ".sfx"},
};

const MainLoopGame* const kKrawallGames[] = {&kBreakEm};

// The first two words of a decrypted secure area.
constexpr uint32_t kDecryptedMarker = 0xE7FFDEFF;

// Whether the ARM9 binary contains `routine`'s first bytes at its address.
bool Matches(const ntdlib::ntr::Rom& rom, const Routine& routine)
{
    const ntdlib::ntr::Binary& arm9 = rom.Header().arm9;
    const std::span<const uint8_t> binary = rom.Arm9();
    if (binary.size() < routine.start.size() || routine.address < arm9.ram_address ||
        routine.address - arm9.ram_address > binary.size() - routine.start.size())
    {
        return false;
    }

    const std::span<const uint8_t> bytes = binary.subspan(routine.address - arm9.ram_address, routine.start.size());

    return std::equal(bytes.begin(), bytes.end(), routine.start.begin());
}

} // namespace

bool SecureAreaDecrypted(const ntdlib::ntr::Rom& rom)
{
    const std::span<const uint8_t> binary = rom.Arm9();

    return binary.size() >= 8 && xsflib::LoadLe32(binary.data()) == kDecryptedMarker &&
           xsflib::LoadLe32(binary.data() + 4) == kDecryptedMarker;
}

std::string SongLabel(uint32_t song, bool music)
{
    return (music ? "Song " : "Effect ") + std::to_string(song);
}

bool ListsUniversomoGame(std::string_view game_code)
{
    return std::ranges::any_of(kUniversomoProfiles, [game_code](const UniversomoProfile* profile)
                               { return profile->game.game_code == game_code; });
}

const UniversomoProfile* FindUniversomoProfile(const ntdlib::ntr::Rom& rom, std::string& error)
{
    for (const UniversomoProfile* profile : kUniversomoProfiles)
    {
        if (rom.Header().game_code != profile->game.game_code)
        {
            continue;
        }

        for (const Routine* routine :
             {&profile->game.main_loop, &profile->game.skipped, &profile->load, &profile->start, &profile->update,
              &profile->wait_vblank, &profile->receive_reply, &profile->flush})
        {
            if (!Matches(rom, *routine))
            {
                error = "the game's code differs from the profile of " + LibraryBase(profile->game.game_code) +
                        ". Only the first US release is supported.";
                return nullptr;
            }
        }

        return profile;
    }

    error = "2sfrip doesn't support this game (game code " + rom.Header().game_code + ")";
    return nullptr;
}

bool ListsKrawallGame(std::string_view game_code)
{
    return std::ranges::any_of(kKrawallGames,
                               [game_code](const MainLoopGame* game) { return game->game_code == game_code; });
}

std::optional<KrawallProfile> FindKrawallProfile(const ntdlib::ntr::Rom& rom, std::string& error)
{
    const auto listed = std::ranges::find(kKrawallGames, rom.Header().game_code, &MainLoopGame::game_code);
    const std::optional<ntdlib::krawall::NtrGame> row = ntdlib::krawall::FindNtrGame(rom);
    if (listed == std::end(kKrawallGames) || !row)
    {
        error = "the game's code matches no supported version of " + LibraryBase(rom.Header().game_code);
        return std::nullopt;
    }

    KrawallProfile profile{.game = **listed, .row = *row};
    profile.game.main_loop.address = row->main_loop;
    if (!Matches(rom, profile.game.main_loop))
    {
        error = "the game's main loop differs from the profile of " + LibraryBase(profile.game.game_code);
        return std::nullopt;
    }

    // The search of the SDK's routines gives OS_WaitVBlankIntr, a routine without arguments.
    const ntdlib::ntr::SoundRoutines routines =
        ntdlib::ntr::FindSoundRoutines(ntdlib::ntr::Arm9Code(rom), rom.Header().arm9.entry);
    if (routines.waits.size() != 1 || !routines.waits.front().arguments.empty())
    {
        error = "the search of the game's code doesn't find exactly one OS_WaitVBlankIntr";
        return std::nullopt;
    }

    profile.wait_vblank = routines.waits.front().address;

    return profile;
}

} // namespace twosf::rip
