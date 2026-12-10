// SPDX-License-Identifier: MIT

#include "rip/arm_code.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/ntr/code.h"
#include "xsflib/bytes.h"
#include "xsflib/known_bugs.h"
#include "xsflib/text.h"

namespace twosf::rip
{

namespace
{

// The register that a call uses for the routine's address.
constexpr int kScratch = 12;

} // namespace

bool PatchMatches(const ntdlib::ntr::LoadedCode& arm9, const GamePatch& patch)
{
    const std::optional<uint32_t> word = ntdlib::ntr::WordAt(arm9, patch.address & ~3u);
    const uint32_t shift = 8 * (patch.address & 3);
    const uint32_t mask = patch.bytes == 4 ? 0xFFFFFFFF : 0xFFFFu;

    return word && (patch.bytes == 4 || patch.bytes == 2) && (patch.address % patch.bytes) == 0 &&
           ((*word >> shift) & mask) == patch.expected;
}

void ApplyPatch(std::span<uint8_t> arm9, uint32_t base, const GamePatch& patch)
{
    uint8_t* at = &arm9[patch.address - base];
    if (patch.bytes == 2)
    {
        xsflib::StoreLe16(at, static_cast<uint16_t>(patch.value));
    }
    else
    {
        xsflib::StoreLe32(at, patch.value);
    }
}

std::vector<xsflib::KnownBug> ApplyCodeFixes(std::span<uint8_t> arm9, uint32_t base,
                                             std::span<const ntdlib::ntr::CodeFix> fixes, xsflib::KnownBugs bugs)
{
    std::vector<xsflib::KnownBug> fixed;
    for (const ntdlib::ntr::CodeFix& fix : fixes)
    {
        if (bugs.Plays(*fix.bug))
        {
            continue;
        }

        for (const ntdlib::ntr::GameWord& word : fix.fixed)
        {
            if (word.overlay >= 0)
            {
                throw std::logic_error("a fix of a known bug changes an overlay's code");
            }
            if (!ntdlib::ntr::WordAt(arm9, base, word.address))
            {
                throw std::logic_error("a fix of a known bug changes a word outside the ARM9 binary");
            }
            xsflib::StoreLe32(&arm9[word.address - base], word.value);
        }
        const auto same = [&fix](const xsflib::KnownBug& bug)
        {
            return bug.id == fix.bug->id;
        };
        if (std::ranges::none_of(fixed, same))
        {
            fixed.push_back(*fix.bug);
        }
    }

    return fixed;
}

uint32_t Branch(uint32_t address, uint32_t target)
{
    constexpr uint32_t kB = 0xEA000000;
    constexpr uint32_t kOffsetBits = 0x00FFFFFF;
    return kB | (((target - (address + 8)) >> 2) & kOffsetBits);
}

uint32_t BranchLink(uint32_t address, uint32_t target)
{
    constexpr uint32_t kLinkBit = 0x01000000;
    return Branch(address, target) | kLinkBit;
}

uint32_t BranchLinkExchange(uint32_t address, uint32_t target)
{
    constexpr uint32_t kBlx = 0xFA000000;
    constexpr uint32_t kHalfwordBit = 0x01000000;
    constexpr uint32_t kOffsetBits = 0x00FFFFFF;
    const uint32_t offset = target - (address + 8);
    return kBlx | ((offset & 2) != 0 ? kHalfwordBit : 0) | ((offset >> 2) & kOffsetBits);
}

void Call(ntdlib::arm::ArmAssembler& a, uint32_t address)
{
    a.LoadConstant(kScratch, address);
    if ((address & 1) != 0)
    {
        a.CallThumb(kScratch);
    }
    else
    {
        a.CallRegister(kScratch);
    }
}

std::vector<uint8_t> TextField(std::string_view text, std::size_t size)
{
    std::vector<uint8_t> bytes(size, 0);
    std::ranges::copy(text.substr(0, size == 0 ? 0 : size - 1), bytes.begin());

    return bytes;
}

void EmitWords(ntdlib::arm::ArmAssembler& a, std::span<const uint8_t> bytes)
{
    if (bytes.size() % 4 != 0)
    {
        throw std::logic_error("the stub's data have " + std::to_string(bytes.size()) + " bytes, not whole words");
    }

    for (std::size_t i = 0; i + 4 <= bytes.size(); i += 4)
    {
        a.Word(xsflib::LoadLe32(&bytes[i]));
    }
}

void CallOnArm9(ntdlib::arm::ArmAssembler& a, uint32_t address)
{
    if ((address & 1) == 0)
    {
        Call(a, address);
        return;
    }

    constexpr uint32_t kBlxScratch = 0xE12FFF30 | kScratch; // blx r12
    a.LoadConstant(kScratch, address);
    a.Word(kBlxScratch);
}

void CallDirect(ntdlib::arm::ArmAssembler& a, uint32_t address)
{
    constexpr int64_t kReach = int64_t{1} << 25;
    const uint32_t here = a.Here();
    const uint32_t target = address & ~1u;
    const int64_t offset = int64_t{target} - (int64_t{here} + 8);
    if (offset < -kReach || offset >= kReach)
    {
        throw std::logic_error("a call from " + xsflib::Hex(here, 8, true) + " can't reach " +
                               xsflib::Hex(address, 8, true));
    }

    a.Word((address & 1) != 0 ? BranchLinkExchange(here, target) : BranchLink(here, target));
}

} // namespace twosf::rip
