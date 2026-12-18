// SPDX-License-Identifier: MIT

#include "rip/amaze_set.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ntdlib/amaze/game.h"
#include "ntdlib/amaze/run.h"
#include "ntdlib/ntr/code.h"
#include "ntdlib/ntr/compact_image.h"
#include "ntdlib/ntr/machine.h"
#include "ntdlib/ntr/rom.h"
#include "ntdlib/ntr/sound.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/bytes.h"

#include "rip/boots.h"
#include "rip/library_name.h"
#include "twosf/twosf_file.h"

namespace twosf::rip
{

namespace
{

namespace amaze = ntdlib::amaze;
namespace ntr = ntdlib::ntr;

// How long a mini's run plays its piece after the first tick: long enough for the piece's first notes to sound.
constexpr double kSoundCheckSeconds = 3.0;

// The stub's three data words, in their order.
std::array<uint32_t, 3> WordsOf(const amaze::StubWords& words)
{
    return {words.number, words.section, words.level};
}

} // namespace

bool ListsAmazeGame(std::string_view game_code)
{
    return std::ranges::any_of(amaze::Games(), [&](const amaze::Game& game) { return game.code == game_code; });
}

std::optional<AmazeProfile> FindAmazeProfile(const ntr::Rom& rom, std::string& error)
{
    try
    {
        AmazeProfile profile{.game = amaze::GameOf(rom)};
        if (profile.game == nullptr)
        {
            error = "the game's code matches no supported version of " + LibraryBase(rom.Header().game_code);
            return std::nullopt;
        }

        profile.sdk = amaze::SdkRoutinesOf(ntr::Arm9Code(rom), rom.Header().arm9.entry);

        return profile;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return std::nullopt;
    }
}

std::vector<uint8_t> AmazeBootImage(const ntr::Rom& rom, const AmazeProfile& profile)
{
    // The first of the run's patches is the save set-up's return. The others are the stub's.
    const std::vector<ntr::GamePatch> patches = amaze::PlayPatches(ntr::Arm9Code(rom), *profile.game, profile.sdk);

    return ntr::PatchedImage(rom, std::span(patches.data(), 1));
}

AmazeSet MakeAmazeSet(const ntr::Rom& boot_rom, const AmazeProfile& profile, const amaze::StubWords& words,
                      const std::map<uint32_t, std::vector<uint8_t>>& files)
{
    const ntr::LoadedCode arm9 = ntr::Arm9Code(boot_rom);
    ntr::CompactParts parts{.arm9 = ntr::UncompressedArm9(boot_rom), .files = files};
    for (const ntr::GamePatch& patch : amaze::PlayPatches(arm9, *profile.game, profile.sdk, words))
    {
        ntr::ApplyPatch(parts.arm9, arm9.address, patch);
    }

    AmazeSet set{.image = ntr::WriteCompactImage(boot_rom, parts), .library_words = words};
    const amaze::Stub stub = amaze::StubOf(*profile.game, profile.sdk, words);
    set.words = ntr::Rom::Parse(set.image).Header().arm9.rom_offset + (stub.number_word - arm9.address);

    return set;
}

Block AmazeMiniBlock(const AmazeSet& set, const amaze::StubWords& words)
{
    const std::array<uint32_t, 3> library = WordsOf(set.library_words);
    const std::array<uint32_t, 3> mini = WordsOf(words);
    std::optional<std::size_t> first;
    std::size_t last = 0;
    for (std::size_t i = 0; i < mini.size(); i++)
    {
        if (mini[i] != library[i])
        {
            first = first.value_or(i);
            last = i;
        }
    }

    Block block{.offset = set.words};
    if (!first)
    {
        return block;
    }

    block.offset += static_cast<uint32_t>(4 * *first);
    for (std::size_t i = *first; i <= last; i++)
    {
        xsflib::AppendLe32(block.data, mini[i]);
    }

    return block;
}

AmazeMiniRun RunAmazeMini(std::span<const uint8_t> image, const AmazeProfile& profile, const SetBoot& boot,
                          const amaze::StubWords& words, std::span<const std::pair<uint32_t, uint32_t>> kept)
{
    AmazeMiniRun result;
    const auto fail = [&result](std::string error)
    {
        if (!result.boot.error)
        {
            result.boot.error = std::move(error);
        }
    };

    // The image's stub has the mini's words: the run boots it as it is.
    const ntr::Rom rom = ntr::Rom::Parse(image);
    amaze::Run run(rom, *profile.game, std::nullopt, boot.backup, true);
    ntr::Machine& machine = run.Machine();
    machine.on_card_read = [&](uint32_t address, uint32_t bytes)
    {
        if (machine.Clock() >= boot.hook_clock && !xsflib::Reaches(kept, address, bytes))
        {
            fail(ReadOutsideSetError(address));
        }
    };

    // The stub plays the mini's number from its section: the game's play routine records each call.
    std::vector<std::array<uint32_t, 2>> plays;
    const amaze::Routine& play = profile.game->play;
    const auto on_play = [&plays](const std::array<uint32_t, 4>& args)
    {
        plays.push_back({args[0], args[1]});
    };
    run.Hook(play.address, play.words[0], on_play);

    const std::optional<amaze::Tick> first = run.Next(static_cast<uint64_t>(boot.seconds * kVBlankHz));
    if (!first)
    {
        fail("the piece doesn't start within " + std::to_string(static_cast<int>(boot.seconds)) + " s of the boot");
        return result;
    }

    result.first_tick_ms = ClockMs(first->clock);
    const std::array<uint32_t, 2> wanted = {words.number, words.section};
    if (plays.size() != 1 || plays.front() != wanted)
    {
        fail("the stub doesn't play number " + std::to_string(words.number) + " from section " +
             std::to_string(words.section) + " once before the first tick");
    }

    if (first->volume != words.level)
    {
        fail("the first tick plays at the player volume " + std::to_string(first->volume) + ", not " +
             std::to_string(words.level));
    }

    // The piece plays on. Its output from the first tick must change.
    const std::size_t start = run.Output().size();
    const auto end = run.SoundWorks() + static_cast<uint64_t>(kSoundCheckSeconds * kVBlankHz);
    while (run.Next(end))
    {
    }

    OutputWatch watch;
    watch.Add(std::span(run.Output()).subspan(start));
    result.boot.sounded = watch.Sounded();
    if (!result.boot.sounded)
    {
        fail("the piece makes no sound within " + std::to_string(static_cast<int>(kSoundCheckSeconds)) +
             " s of its first tick");
    }

    return result;
}

} // namespace twosf::rip
