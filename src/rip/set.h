// SPDX-License-Identifier: MIT

// The parts of a set for a game whose stub replaces its main loop (rip/profile.h): the library's cartridge image with
// the stub in place, the boots to the main loop, and for Universomo's driver the stub, the minis' blocks and the time
// from the boot to a song's first tick.
//
// The library is the game's cartridge image, cut to the bytes that the set reads: the header, both binaries, the file
// system's tables, the files that the profile names and the files that the set's boots (rip/boots.h) read before the
// main loop. Every other file's bytes are zeros. The stub replaces the game's main loop, and the routine that the set
// doesn't require returns at once. The header and the secure area keep their bytes. Their checksums therefore hold. A
// mini writes its block over the stub's data.
//
// On Universomo's driver, the stub's data are two words: the song's number, and a loop flag. A song that plays once
// stores a loop flag of 0 in the second word.

#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"

#include "rip/boots.h"
#include "rip/profile.h"
#include "twosf/twosf_file.h"

namespace twosf::rip
{

// A stub's code and data, for the address of the game's main loop, and where its data are from its start.
struct Stub
{
    std::vector<uint8_t> bytes;
    uint32_t data_offset = 0;
};

// The library's cartridge image, with the stub in place, and the offset in the image of the stub's data.
struct SetImage
{
    std::vector<uint8_t> image;
    uint32_t data = 0;
};

// A boot to the main loop: whether it reached it, the machine's clock there and the files that the card's reads
// reached.
struct MainLoopBoot
{
    bool reached = false;
    uint64_t clock = 0;
    std::set<uint32_t> files;
};

// Boots `rom` on ntdlib's DS with `backup` in its card until the ARM9 reaches the main loop of `game`, for at most 10
// seconds.
MainLoopBoot BootToMainLoop(const ntdlib::ntr::Rom& rom, const MainLoopGame& game,
                            const ntdlib::ntr::BackupMemory& backup);

// Makes the library's image of `rom` for `game` with `stub`, with the files `boot_files` too. Returns nothing and sets
// `error` when the stub doesn't fit in the main loop or in the ARM9 binary, or a part of the image is past the
// cartridge's used size.
std::optional<SetImage> MakeSetImage(const ntdlib::ntr::Rom& rom, const MainLoopGame& game, const Stub& stub,
                                     const std::set<uint32_t>& boot_files, std::string& error);

// A set's library and the boots that its minis run on.
struct MainLoopSet
{
    SetImage set;
    std::vector<ntdlib::ntr::BackupMemory> backups; // rip::BootBackups of the game, with no backup memory first
};

// The library of `rom` for `game` with `stub`. The game's boot as a set runs it is the set's image with every file. The
// library keeps the files that any of its boots (rip/boots.h) reads before the main loop. On each boot, the library's
// boot must then match that boot exactly (rip::DifferentBoot). The two images differ only in the files that the library
// leaves out. Returns nothing, with `error` set, when an image can't be made, a boot of the full image doesn't reach
// the main loop within 10 seconds, or a boot of the library differs. Counts each boot in `progress` if it isn't null.
std::optional<MainLoopSet> MakeMainLoopSet(const ntdlib::ntr::Rom& rom, const MainLoopGame& game, const Stub& stub,
                                           std::string& error, BootProgress* progress = nullptr);

// `title` as a name for a file (seqlib::SafeFileName). The characters that file systems refuse and the bytes of invalid
// UTF-8 become '_'. A Windows device name before the first dot gets a '_' after it: CON becomes CON_. The dots and
// spaces at the end go. A rip names the minis, the second libraries and the game's files with it.
std::string FileTitle(const std::string& title);

// The offsets of the song's number and of the loop flag in the data of a stub of Universomo's driver. A mini writes
// both words in one block. The loop flag's word therefore follows the song's word.
constexpr uint32_t kSongField = 0;
constexpr uint32_t kLoopField = 4;
static_assert(kLoopField == kSongField + 4, "a mini's block writes the loop flag's word after the song's word");

// Assembles the stub of `profile`. The stub plays songs 0 to 999. Song 0 loops until a mini sets the words.
Stub BuildStub(const UniversomoProfile& profile);

// Writes the words of song `song` into `set.image`, as its mini does.
void SetSong(SetImage& set, uint32_t song, bool loops);

// The block of the mini that starts song `song`: the song's number at the stub's word, and a loop flag of 0 after it
// for a song that plays once. A song that loops keeps the library's loop flag of 1.
Block MiniBlock(const SetImage& set, uint32_t song, bool loops);

// The milliseconds from the boot of `set`'s image, with song `song` and with `backup` in its card, to the driver's
// first update, on ntdlib's model of the DS. Throws std::runtime_error when the update doesn't come within 10 seconds,
// or when no song is loaded then.
double FirstTickMs(const SetImage& set, const UniversomoProfile& profile, uint32_t song, bool loops,
                   const ntdlib::ntr::BackupMemory& backup = {});

} // namespace twosf::rip
