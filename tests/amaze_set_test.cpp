// SPDX-License-Identifier: MIT

// Tests the block that a mini of a set on Amaze Entertainment's module player writes (rip/amaze_set.h): the stub's
// data words from the first that differs from the library's to the last that does.

#include "rip/amaze_set.h"

#include <cstdint>
#include <initializer_list>
#include <vector>

#include "ntdlib/amaze/run.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "twosf/twosf_file.h"

namespace
{

using twosf::Block;
using twosf::rip::AmazeMiniBlock;
using twosf::rip::AmazeSet;
using xsflib::testing::Check;

// A set whose stub's words are at 0x4000: number 0, the table's section and full level.
AmazeSet TestSet()
{
    return {.words = 0x4000, .library_words = {.number = 0, .section = 0xFF, .level = 128}};
}

// The words as a mini's block writes them.
std::vector<uint8_t> Words(std::initializer_list<uint32_t> words)
{
    std::vector<uint8_t> bytes;
    for (const uint32_t word : words)
    {
        xsflib::AppendLe32(bytes, word);
    }

    return bytes;
}

// The library's words give an empty block at the words. One word that differs gives that word alone.
void TestOneWord()
{
    const AmazeSet set = TestSet();

    const Block same = AmazeMiniBlock(set, set.library_words);
    const Block number = AmazeMiniBlock(set, {.number = 10, .section = 0xFF, .level = 128});
    const Block level = AmazeMiniBlock(set, {.number = 0, .section = 0xFF, .level = 95});

    Check(same.offset == 0x4000 && same.data.empty(), "the library's words: an empty block");
    Check(number.offset == 0x4000 && number.data == Words({10}), "the number alone");
    Check(level.offset == 0x4008 && level.data == Words({95}), "the level alone");
}

// Two words that differ give every word between them, the ones that don't differ included.
void TestSpan()
{
    const AmazeSet set = TestSet();

    const Block section = AmazeMiniBlock(set, {.number = 11, .section = 1, .level = 128});
    const Block level = AmazeMiniBlock(set, {.number = 1, .section = 0xFF, .level = 95});

    Check(section.offset == 0x4000 && section.data == Words({11, 1}), "the number and the section");
    Check(level.offset == 0x4000 && level.data == Words({1, 0xFF, 95}), "the number to the level, the section between");
}

} // namespace

int main()
{
    TestOneWord();
    TestSpan();

    return xsflib::testing::Summary("amaze_set");
}
