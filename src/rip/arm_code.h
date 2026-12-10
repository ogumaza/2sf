// SPDX-License-Identifier: MIT

// Changes of a game's ARM9 code that the sets share: patches, branches, calls and the text fields of a stub's data. The
// words that a table expects are ntdlib::ntr::GameWord (ntdlib/ntr/code.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "ntdlib/arm/assembler.h"
#include "ntdlib/ntr/code.h"
#include "xsflib/known_bugs.h"

namespace twosf::rip
{

// A change of the game's code that a set makes: the word or halfword (`bytes`, 4 or 2) at `address` of the ARM9 binary,
// `expected` in the game, becomes `value`. A set patches a game's code only where the game can't reach its music
// otherwise, such as a save check that stops the boot without a backup memory.
struct GamePatch
{
    friend bool operator==(const GamePatch&, const GamePatch&) = default;

    uint32_t address = 0;
    uint32_t expected = 0;
    uint32_t value = 0;
    uint32_t bytes = 4;
};

// Whether `arm9`, the ARM9 binary decompressed, contains `patch.expected` at the patch's address, as a word or a
// halfword at a multiple of its size.
bool PatchMatches(const ntdlib::ntr::LoadedCode& arm9, const GamePatch& patch);

// `patch` as a patch that expects its value. It checks a set's library, where the word is already patched.
inline GamePatch PatchedWord(const GamePatch& patch)
{
    GamePatch patched = patch;
    patched.expected = patch.value;

    return patched;
}

// Writes `patch` into `arm9`, the ARM9 binary decompressed. `arm9` starts at `base`.
void ApplyPatch(std::span<uint8_t> arm9, uint32_t base, const GamePatch& patch);

// Writes into `arm9`, the ARM9 binary decompressed at `base`, the fixed words of each of `fixes` whose bug `bugs`
// doesn't play. Returns those bugs, each once, in the order of `fixes`. `fixes` are fixes whose original words `arm9`
// contains, such as the result of a CodeFixesOf on the same bytes. Throws std::logic_error for a word of an overlay and
// for a word that isn't all in `arm9` (ntdlib::ntr::WordAt).
std::vector<xsflib::KnownBug> ApplyCodeFixes(std::span<uint8_t> arm9, uint32_t base,
                                             std::span<const ntdlib::ntr::CodeFix> fixes, xsflib::KnownBugs bugs);

// Thumb code that goes on in ARM state at the next word: bx pc, then a nop (mov r8, r8). It starts a stub of ARM code
// at a hook in Thumb code, at a multiple of 4.
inline constexpr uint32_t kThumbToArm = 0x46C04778;

// b <target> at `address`, in ARM code.
uint32_t Branch(uint32_t address, uint32_t target);

// bl <target> at `address`, in ARM code.
uint32_t BranchLink(uint32_t address, uint32_t target);

// blx <target> at `address`, in ARM code: a call of the Thumb routine at `target`, a multiple of 2 with bit 0 clear.
uint32_t BranchLinkExchange(uint32_t address, uint32_t target);

// A call of the routine at `address`, in ARM code or, with bit 0 set, in Thumb code. It uses r12.
void Call(ntdlib::arm::ArmAssembler& a, uint32_t address);

// `text` in a field of `size` bytes, padded with zeros. A text of `size` bytes or more keeps its first `size` - 1, so
// that a zero ends it. A stub keeps a name that it passes to the game's code in such a field.
std::vector<uint8_t> TextField(std::string_view text, std::size_t size);

// Writes `bytes` as words. Throws std::logic_error when their number isn't a multiple of 4.
void EmitWords(ntdlib::arm::ArmAssembler& a, std::span<const uint8_t> bytes);

// Call for code that runs only on the ARM9 (ARMv5TE): a Thumb routine takes blx r12, one instruction in place of Call's
// veneer. A stub with room for little more than its calls fits. An ARM routine takes Call's code. Call keeps its
// veneer: the sets that call Thumb routines through it keep their bytes.
void CallOnArm9(ntdlib::arm::ArmAssembler& a, uint32_t address);

// A call of the routine at `address`, in ARM code or, with bit 0 set, in Thumb code, as one bl or blx with an offset.
// The call uses no register and no literal. Throws std::logic_error when `address` is more than 32 MiB away.
void CallDirect(ntdlib::arm::ArmAssembler& a, uint32_t address);

} // namespace twosf::rip
