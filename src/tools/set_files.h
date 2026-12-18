// SPDX-License-Identifier: MIT

// The files that 2sfrip writes for a set of a game on the SDK's sound archive player or on DSE: the library, the
// libraries that some minis load after it, a mini for each sound, the playlist, and the game's files that a rip writes
// beside the set, with a .txtp file for each chained song among them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/ntr/rom.h"
#include "xsflib/cli/rip.h"
#include "xsflib/psf/psf.h"
#include "xsflib/rip/length.h"

#include "rip/set.h"
#include "twosf/twosf_file.h"

namespace twosf::tools
{

// A library that some minis load after the set's library, as `_lib2` and on, such as a stream's file. Its name is the
// base of the set's library, "_" and the title. `block` gives its place in the image.
struct SecondLibrary
{
    std::string title;
    Block block;
};

// A mini of a set: its title, the block that it writes over the library's image, the timing that gives its length tags
// (xsflib::rip::TagsOfTiming), and the indices in SetParts::libraries of the libraries that it loads after the set's,
// as `_lib2` to `_libN` in that order.
struct MiniSpec
{
    std::string title;
    Block block;
    std::optional<xsflib::rip::Timing> timing;
    std::vector<std::size_t> libraries;
};

// A file of the game that a rip writes beside the set as the game stores it, such as a stream file (--stream-files):
// its title, its extension and its bytes.
struct GameFile
{
    std::string title;
    std::string extension;
    std::span<const uint8_t> bytes;
};

// A chained song whose stream files a rip writes beside the set (--stream-files): its title, the indices of its files
// in SetParts::files in the order of play, each as often as it plays, and the entry of that order that play goes back
// to after the last. A chain without a loop ends after the last.
struct GameChain
{
    std::string title;
    std::vector<std::size_t> files;
    std::optional<std::size_t> loop_entry;
};

// The set of a download-play program of the game (rip/program_set.h), or of a second program of a game on DSE, written
// beside the game's set: its library, named after the game's library and `name`, its second libraries, named as the
// game's are, and its minis. The minis name that library. A mini's second libraries are indices into `libraries`.
struct ProgramParts
{
    std::string name;
    std::vector<uint8_t> image;
    std::vector<MiniSpec> minis;
    std::vector<SecondLibrary> libraries;
};

// What a set contains beside its library, and the sets of the game's programs.
struct SetParts
{
    std::vector<SecondLibrary> libraries;
    std::vector<MiniSpec> minis;
    std::vector<GameFile> files;
    std::vector<GameChain> chains;
    std::vector<ProgramParts> programs;
};

// The minis of `jobs`, in their order: each titled with the job's label, with the block `block_of(job)`, and with
// `lengths` the job's timing. A job has a `label` and an optional `timing`.
template <typename Job, typename BlockOf>
std::vector<MiniSpec> MinisOf(const std::vector<Job>& jobs, bool lengths, const BlockOf& block_of)
{
    std::vector<MiniSpec> minis;
    for (const Job& job : jobs)
    {
        MiniSpec& mini = minis.emplace_back();
        mini.title = job.label;
        mini.block = block_of(job);
        if (lengths)
        {
            mini.timing = job.timing;
        }
    }

    return minis;
}

// Gives `mini` the library of the stream file `file`, after its other libraries, unless it has it already. `files`
// keeps the library of each file that has one, as an index into `libraries`, and `make` makes the library of a file
// that has none yet. Called for each file of a mini in the order of play, it gives every file one library, and each
// mini its libraries in the order of first play: a file that a chain plays again adds nothing. Songs that share a
// stream file then share its library, and the set stores each file once.
void AddFileLibrary(std::vector<SecondLibrary>& libraries, std::map<uint32_t, std::size_t>& files, uint32_t file,
                    MiniSpec& mini, const std::function<SecondLibrary()>& make);

// The text of a .txtp file, vgmstream's form of a song made of segments: `names`, the files' names in the order of
// play, one a line, then the loop's first segment, `loop_entry` counted from 1, where play goes back to it after the
// last. No volume goes in the file: the stream files beside a set play at full scale. TXTP has no escape and no quoting:
// a '#' after a name starts the line's commands, with or without a space before it ("song#2" plays subsong 2), and "# "
// starts a comment. The names that WriteSet gives the game's files contain no '#' and no space: xsflib's registry
// replaces every ASCII character but letters, digits, '_', '-' and '.' with '_'.
std::string TxtpText(std::span<const std::string> names, std::optional<std::size_t> loop_entry);

// Writes the set into the folder that the options give or a folder next to `input`: the library `image`, the second
// libraries, a mini for each of `parts.minis`, then each program's library, second libraries and minis
// (`parts.programs`), all named "NN Title" in their order, the playlist of the minis, the game's files, and a .txtp
// file for each chain of `parts.chains` (TxtpText). A library is written only with minis that name it. The library's
// name is the product code of a game that 2sfrip has been checked on, or "NTR-" and the game code. The minis take the
// options' tags, with the image's name for a game that no option names. The names of the libraries, the minis and the
// game's files go through `names`. Returns 1 if a file can't be written, or 0.
int WriteSet(const std::string& input, const ntdlib::ntr::Rom& rom, const std::vector<uint8_t>& image,
             const SetParts& parts, const xsflib::cli::RipOptions& o, xsflib::cli::FileNameRegistries& names);

} // namespace twosf::tools
