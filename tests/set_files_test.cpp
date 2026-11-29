// SPDX-License-Identifier: MIT

// Tests the files that 2sfrip writes for a set (tools/set_files.h) in a temporary folder: the library contains the
// whole image at offset 0 and an empty reserved area, and the mini names its library and its title. Also the game tag
// that an image's name outside ASCII gives, the libraries of a chain's files in the order of first play, minis with
// `_lib3` and `_lib36` that the player's loader loads, and the .txtp files of chains beside the game's files, with no
// '#' in the names.

#include "tools/set_files.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "ntdlib/ntr/rom.h"
#include "ntdlib/testing/nds_files.h"
#include "xsflib/cli/rip.h"
#include "xsflib/files.h"
#include "xsflib/psf/psf.h"
#include "xsflib/testing/check.h"
#include "xsflib/testing/temp_folder.h"

#include "twosf/twosf_file.h"

namespace
{

using xsflib::testing::Check;

// Reads the 2SF file `name` in `folder` into `file`, and its program into `block`. Returns false if it can't.
bool ReadTwosf(const std::filesystem::path& folder, const std::string& name, xsflib::psf::PsfFile& file,
               twosf::Block& block)
{
    xsflib::psf::ParseOptions options;
    options.version = twosf::kTwosfVersion;
    options.decompress = xsflib::psf::InflateProgram;
    std::vector<uint8_t> bytes;

    return xsflib::ReadFile(folder / xsflib::PathFromUtf8(name), bytes) &&
           !xsflib::psf::ParsePsf(bytes, file, options) && !twosf::ParseProgram(file.program, block);
}

// A set of one mini for a game that 2sfrip doesn't know: the library is "NTR-" and the game code, and the mini is
// named "01" and its title.
void TestSet()
{
    const std::vector<uint8_t> image = ntdlib::testing::nds_files::BuildImage({.game_code = "ABCD"}).first;
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    twosf::tools::SetParts parts;
    parts.minis.push_back({"Song 81", {0x40, {81, 0, 0, 0}}, std::nullopt, {}});
    const xsflib::testing::TempFolder folder("twosf_set_files_test");
    xsflib::cli::RipOptions options;
    options.out_dir = xsflib::Utf8(folder.Path());
    xsflib::cli::FileNameRegistries names;

    const int result = twosf::tools::WriteSet("ビート.nds", rom, image, parts, options, names);

    Check(result == 0, "the set is written");

    xsflib::psf::PsfFile file;
    twosf::Block block;
    Check(ReadTwosf(folder.Path(), "NTR-ABCD.2sflib", file, block) && block.offset == 0 && block.data == image,
          "the library holds the whole image at offset 0");
    Check(file.reserved.empty(), "the reserved area is empty");

    Check(ReadTwosf(folder.Path(), "01 Song 81.mini2sf", file, block) && block.offset == 0x40 &&
              block.data == std::vector<uint8_t>{81, 0, 0, 0},
          "the mini holds its block");
    Check(file.tags["_lib"] == "NTR-ABCD.2sflib" && file.tags["title"] == "Song 81", "the mini names its library");
    Check(file.tags["game"] == "ビート", "the game tag is the image's name");
}

// AddFileLibrary gives each file one library, and each mini the libraries of its files in the order of first play: a
// file that a chain plays again adds nothing, and a file of an earlier mini keeps its library.
void TestFileLibraries()
{
    std::vector<twosf::tools::SecondLibrary> libraries;
    std::map<uint32_t, std::size_t> files;
    twosf::tools::MiniSpec first;
    twosf::tools::MiniSpec second;
    int made = 0;
    const auto add = [&](twosf::tools::MiniSpec& mini, uint32_t file)
    {
        const auto make = [&]
        {
            made++;
            return twosf::tools::SecondLibrary{.title = "File " + std::to_string(file)};
        };
        twosf::tools::AddFileLibrary(libraries, files, file, mini, make);
    };

    for (const uint32_t file : {5u, 5u, 7u, 9u, 7u})
    {
        add(first, file);
    }
    for (const uint32_t file : {9u, 5u, 9u})
    {
        add(second, file);
    }

    Check(made == 3 && libraries.size() == 3 && libraries[0].title == "File 5" && libraries[1].title == "File 7" &&
              libraries[2].title == "File 9",
          "one library a file");
    Check(first.libraries == std::vector<std::size_t>{0, 1, 2}, "a chain's libraries in the order of first play");
    Check(second.libraries == std::vector<std::size_t>{2, 0}, "the libraries of files of an earlier mini");
}

// A set whose minis name `_lib2` to `_lib3` and `_lib2` to `_lib36`: twosf::LoadTwosf loads every library after the
// mini, each at its place in the image.
void TestManyLibraries()
{
    constexpr std::size_t kLibraries = 35;
    constexpr uint32_t kFirstPlace = 0x100000;
    const std::vector<uint8_t> image = ntdlib::testing::nds_files::BuildImage({.game_code = "ABCD"}).first;
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    twosf::tools::SetParts parts;
    for (std::size_t i = 0; i < kLibraries; i++)
    {
        const auto place = static_cast<uint32_t>(kFirstPlace + 0x10 * i);
        parts.libraries.push_back(
            {.title = "File " + std::to_string(i), .block = {place, {static_cast<uint8_t>(i + 1)}}});
    }
    twosf::tools::MiniSpec& two = parts.minis.emplace_back();
    two.title = "Two";
    two.block = {0x40, {1, 0, 0, 0}};
    two.libraries = {4, 3};
    twosf::tools::MiniSpec& all = parts.minis.emplace_back();
    all.title = "All";
    all.block = {0x40, {2, 0, 0, 0}};
    for (std::size_t i = 0; i < kLibraries; i++)
    {
        all.libraries.push_back(i);
    }
    const xsflib::testing::TempFolder folder("twosf_set_files_libraries_test");
    xsflib::cli::RipOptions options;
    options.out_dir = xsflib::Utf8(folder.Path());
    xsflib::cli::FileNameRegistries names;
    const auto reader = [&folder](const std::string& path, std::vector<uint8_t>& data)
    {
        return xsflib::ReadFile(folder.Path() / xsflib::PathFromUtf8(path), data);
    };

    const int result = twosf::tools::WriteSet("game.nds", rom, image, parts, options, names);
    twosf::LoadedTwosf two_loaded;
    const std::optional<std::string> two_error = twosf::LoadTwosf("01 Two.mini2sf", reader, "/", two_loaded);
    twosf::LoadedTwosf all_loaded;
    const std::optional<std::string> all_error = twosf::LoadTwosf("02 All.mini2sf", reader, "/", all_loaded);

    Check(result == 0, "the set is written");
    Check(!two_error && two_loaded.sources.size() == 4 && two_loaded.sources[2] == "NTR-ABCD_File_4.2sflib" &&
              two_loaded.sources[3] == "NTR-ABCD_File_3.2sflib" && two_loaded.image.size() == kFirstPlace + 0x41 &&
              two_loaded.image[kFirstPlace + 0x40] == 5 && two_loaded.image[kFirstPlace + 0x30] == 4,
          "_lib2 and _lib3 load after the mini: " + two_error.value_or(""));
    bool placed = !all_error && all_loaded.sources.size() == kLibraries + 2 && all_loaded.image[0x40] == 2;
    for (std::size_t i = 0; placed && i < kLibraries; i++)
    {
        placed = all_loaded.image.size() > kFirstPlace + 0x10 * i &&
                 all_loaded.image[kFirstPlace + 0x10 * i] == static_cast<uint8_t>(i + 1);
    }
    Check(placed && all_loaded.sources.back() == "NTR-ABCD_File_34.2sflib",
          "_lib2 to _lib36 load, each at its place: " + all_error.value_or(""));
}

// A program's minis name the program's libraries after the game's: WriteSet moves their indices past the game's.
void TestProgramLibraries()
{
    const std::vector<uint8_t> image = ntdlib::testing::nds_files::BuildImage({.game_code = "ABCD"}).first;
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    twosf::tools::SetParts parts;
    parts.libraries = {{.title = "Game file", .block = {0x100000, {1}}}};
    parts.minis.push_back({"Song", {0x40, {1, 0, 0, 0}}, std::nullopt, {0}});
    twosf::tools::ProgramParts& program = parts.programs.emplace_back();
    program.name = "p";
    program.image = image;
    program.libraries = {{.title = "Program file", .block = {0x100000, {2}}}};
    program.minis.push_back({"Program song", {0x40, {2, 0, 0, 0}}, std::nullopt, {0}});
    const xsflib::testing::TempFolder folder("twosf_set_files_programs_test");
    xsflib::cli::RipOptions options;
    options.out_dir = xsflib::Utf8(folder.Path());
    xsflib::cli::FileNameRegistries names;

    const int result = twosf::tools::WriteSet("game.nds", rom, image, parts, options, names);
    xsflib::psf::PsfFile game_mini;
    xsflib::psf::PsfFile program_mini;
    twosf::Block block;
    const bool read = ReadTwosf(folder.Path(), "01 Song.mini2sf", game_mini, block) &&
                      ReadTwosf(folder.Path(), "02 Program song.mini2sf", program_mini, block);

    Check(result == 0 && read, "the set is written");
    Check(game_mini.tags["_lib2"] == "NTR-ABCD_Game_file.2sflib", "the game's mini names the game's library");
    Check(program_mini.tags["_lib"] == "NTR-ABCD_p.2sflib" &&
              program_mini.tags["_lib2"] == "NTR-ABCD_Program_file.2sflib",
          "the program's mini names the program's library");
}

// TxtpText lists the files in the order of play, one a line, then the loop's first segment counted from 1. A chain
// without a loop has no loop line. WriteSet writes the game's files, then a .txtp file for each chain with their names.
// The names have no '#' and no space, which TXTP reads as the start of a line's commands or a comment.
void TestTxtp()
{
    const std::vector<std::string> names = {"a b.strm", "a b.strm", "c.strm"};
    const std::vector<uint8_t> image = ntdlib::testing::nds_files::BuildImage({.game_code = "ABCD"}).first;
    const ntdlib::ntr::Rom rom = ntdlib::ntr::Rom::Parse(image);
    const std::vector<uint8_t> first = {1, 2, 3};
    const std::vector<uint8_t> second = {4, 5};
    twosf::tools::SetParts parts;
    parts.files = {{.title = "Song #A", .extension = ".strm", .bytes = first},
                   {.title = "Song#B", .extension = ".strm", .bytes = second}};
    parts.chains = {{.title = "Chain", .files = {0, 0, 1, 0}, .loop_entry = 2}};
    const xsflib::testing::TempFolder folder("twosf_set_files_txtp_test");
    xsflib::cli::RipOptions options;
    options.out_dir = xsflib::Utf8(folder.Path());
    xsflib::cli::FileNameRegistries file_names;

    const std::string looped = twosf::tools::TxtpText(names, 1);
    const std::string ends = twosf::tools::TxtpText(names, std::nullopt);
    const int result = twosf::tools::WriteSet("game.nds", rom, image, parts, options, file_names);
    std::vector<uint8_t> written;
    const bool read = xsflib::ReadFile(folder.Path() / "Chain.txtp", written);

    Check(looped == "a b.strm\na b.strm\nc.strm\nloop_start_segment = 2\n", "the text of a chain with a loop");
    Check(ends == "a b.strm\na b.strm\nc.strm\n", "the text of a chain that ends");
    Check(result == 0 && read &&
              std::string(written.begin(), written.end()) ==
                  "Song__A.strm\nSong__A.strm\nSong_B.strm\nSong__A.strm\nloop_start_segment = 3\n",
          "the .txtp file names the game's files, without '#'");
}

} // namespace

int main()
{
    TestSet();
    TestFileLibraries();
    TestManyLibraries();
    TestProgramLibraries();
    TestTxtp();

    return xsflib::testing::Summary("set_files");
}
