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

// Grand Theft Auto: Chinatown Wars (USA), NTR-YGXE. The binary is stored uncompressed. NitroMain (0x02000C34) calls the
// system's set-up, which sets up ROM.TOC and ROM.WAD (0x02002C98), then the game's set-up 0x0201DEB0. That calls the
// sound's set-up 0x0200F338, which sets up the stream manager (0x02014FB0), then the game's other parts, then the save's
// set-up 0x020FA6B8 at the hook. The save's set-up and the parts after it read the backup memory, and the boot stops
// there without one (0x020FA452, 0x0201BA68). The hook is therefore the first read. The stub replaces the call and the
// rest of the game's set-up, up to its literal pool at 0x0201E0C8. The set-up reads that pool before the hook. Nothing
// else calls or points into the range. The game's frame (0x0201E8D0) calls 0x0200F4A4, then 0x02010AE0, then
// 0x0200F4F8. The game runs at 30 frames a second.
//
// 0x02010AE0 calls 0x02011AEC (at 0x02010BA2), the radio of the player's vehicle, which reads the game's world. The set
// of the world comes after the hook (0x0205EB78 on 0x021E1110), and the call takes an undefined instruction without it.
// The first patch turns the call into two nops. The stub requests the station itself.
//
// At a stream's start, the update sets the level that the stream fades in to (0x02015E84, 0x02015D20). The level of
// every stream is 0 while the byte 0x02184524 counts down 30 frames from the sound's set-up. A stream requested in the
// game comes after that, and the stub sets the byte to 0: without it, a song that starts sooner than a station waits
// about 0.67 s at level 0. For a station,
// the level has three sources, tested in this order. It is 0x14 when the player object (0x027E06F4, 0x027E06F8) sets
// its byte at +0xDF1. It is the word at manager+0x74 when the manager sets its byte at +0x7D and the word isn't -1. It
// is 0x3C when the player object sets its byte at +0xDF3, else 0x7F. Without the world's set-up, the player object
// reads as a lowered radio (0x14). The second patch branches from the station's case to the level of 0x7F
// (0x02015DB2), past all three sources: the level that a station fades in to when the game requests it before a game
// starts.
constexpr ntdlib::ntr::GamePatch kChinatownWarsPatches[] = {
    {.address = 0x02010BA2, .expected = 0xF000, .value = 0x46C0, .bytes = 2},
    {.address = 0x02010BA4, .expected = 0xFFA3, .value = 0x46C0, .bytes = 2},
    {.address = 0x02015D7A, .expected = 0x492D, .value = 0xE01A, .bytes = 2},
};

const WadStreamProfile kChinatownWars = {
    .game_code = "YGXE",
    .hook = {0x0201E000, {0xDC, 0xF0, 0x5A, 0xFB, 0xFC, 0xF7, 0x58, 0xFB}},
    .hook_size = 0xC8,
    .patches = kChinatownWarsPatches,
    .manager = 0x021842BC,
    .sound = 0x0217BE40,
    .frame = 0x021818E4,
    .request = {0x02016381, {0x38, 0xB5, 0x04, 0x1C, 0x61, 0x84, 0xFF, 0xF7}},
    .sound_before = {0x0200F4A5, {0x38, 0xB5, 0x05, 0x1C, 0x29, 0x78, 0x00, 0x29}},
    // The manager's update 0x020151C8 is its last call (0x02010C18).
    .sound_frame = {0x02010AE1, {0x70, 0xB5, 0x05, 0x1C, 0x01, 0xF0, 0x52, 0xFF}},
    .sound_after = {0x0200F4F9, {0x38, 0xB5, 0x04, 0x1C, 0x00, 0x25, 0x28, 0x1C}},
    // 0x0200FE70 sets the stream channel's volume: a stream for which the predicate returns 0 takes the factor of the
    // music's option, the stations' factor. Another takes the factor of the effects' option.
    .music_volume = {0x02016331, {0x09, 0x48, 0x80, 0x6E, 0x00, 0x28, 0x0B, 0xD0}},
    .current_stream = 0x02171508,
    .played_ms = 0x02171E5C,
    .place = 0x02171D6C,
    .start_clock = 0x02171F4C,
    // The save's set-up calls it with the save's object first (0x020FA6BE). With a new save, the option word 0x021F114C
    // then gives the music and the effects a volume of 10 (bits 3 to 6 and 7 to 10).
    .new_game = {0x020FB0F1, {0xF8, 0xB5, 0xB0, 0xB0, 0x51, 0x4A, 0x01, 0x91}},
    .state = 0x021F034C,
    .mute_frames = 0x02184524,
    // 0x020157A8, the stop of the stream that played last, which the first update calls.
    .last_stream = 0x021714F0,
    .stations = 0x02158A38,
    .frame_blanks = 2,
};

const WadStreamProfile* const kWadStreamProfiles[] = {&kChinatownWars};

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

bool ListsWadStreamGame(std::string_view game_code)
{
    return std::ranges::any_of(kWadStreamProfiles, [game_code](const WadStreamProfile* profile)
                               { return profile->game_code == game_code; });
}

const WadStreamProfile* FindWadStreamProfile(const ntdlib::ntr::Rom& rom, std::string& error)
{
    const auto listed = std::ranges::find(kWadStreamProfiles, rom.Header().game_code, &WadStreamProfile::game_code);
    if (listed == std::end(kWadStreamProfiles))
    {
        error = "2sfrip doesn't support this game (game code " + rom.Header().game_code + ")";
        return nullptr;
    }

    const WadStreamProfile& profile = **listed;
    for (const Routine* routine : {&profile.hook, &profile.request, &profile.sound_before, &profile.sound_frame,
                                   &profile.sound_after, &profile.music_volume, &profile.new_game})
    {
        // A routine's first byte: the address without the Thumb bit.
        Routine at = *routine;
        at.address &= ~uint32_t{1};
        if (!Matches(rom, at))
        {
            error = "the game's code differs from the profile of " + LibraryBase(profile.game_code) +
                    ". Only the first US release is supported.";
            return nullptr;
        }
    }

    const ntdlib::ntr::LoadedCode arm9 = ntdlib::ntr::Arm9Code(rom);
    for (const ntdlib::ntr::GamePatch& patch : profile.patches)
    {
        if (!ntdlib::ntr::PatchMatches(arm9, patch))
        {
            error = "the game's code differs from the profile of " + LibraryBase(profile.game_code) +
                    ". Only the first US release is supported.";
            return nullptr;
        }
    }

    return &profile;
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
