// SPDX-License-Identifier: MIT

// Stream files of Procyon Studio's stream player (rip/sadl.h) for the tests.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "xsflib/bytes.h"

namespace twosf::testing
{

// Where the data of a stream of SadlFile starts.
constexpr uint32_t kSadlDataStart = 0x100;

// A stream of `channels` channels in `coding` whose data contains `frames` frames of each channel: the first frame of
// each channel is `frame`, and the others are silent. With `loop`, the loop runs from the second frame to the end.
inline std::vector<uint8_t> SadlFile(uint8_t coding, uint8_t channels, uint32_t frames,
                                     const std::vector<uint8_t>& frame, bool loop)
{
    const uint32_t end = kSadlDataStart + 16 * channels * frames;
    std::vector<uint8_t> file(end, 0x80);
    std::fill(file.begin(), file.begin() + kSadlDataStart, uint8_t{0});
    std::memcpy(file.data(), "sadl", 4);
    file[0x31] = loop ? 1 : 0;
    file[0x32] = channels;
    file[0x33] = coding;
    xsflib::StoreLe16(&file[0x3A], 16);
    xsflib::StoreLe32(&file[0x40], end);
    xsflib::StoreLe32(&file[0x48], kSadlDataStart);
    xsflib::StoreLe32(&file[0x54], kSadlDataStart + 16 * channels);
    xsflib::StoreLe32(&file[0x58], end);
    for (uint8_t channel = 0; channel < channels; channel++)
    {
        std::copy(frame.begin(), frame.end(), file.begin() + kSadlDataStart + 16 * channel);
    }

    return file;
}

// A stream of SadlFile in IMA-ADPCM (`coding` 0x74 or 0x72), with the filter's cutoff `cutoff` and the decoder's first
// state of each channel in `states`: the sample and the step index. The loop's states are the same.
inline std::vector<uint8_t> SadlImaFile(uint8_t coding, uint32_t frames, const std::vector<uint8_t>& frame, bool loop,
                                        uint32_t cutoff, const std::vector<std::pair<int16_t, uint8_t>>& states)
{
    const auto channels = static_cast<uint8_t>(states.size());
    std::vector<uint8_t> file = SadlFile(coding, channels, frames, frame, loop);
    xsflib::StoreLe32(&file[0x68], cutoff);
    for (uint8_t channel = 0; channel < channels; channel++)
    {
        for (const uint32_t at : {0x80u + 4u * channel, 0x80u + 4u * (channels + channel)})
        {
            xsflib::StoreLe16(&file[at], static_cast<uint16_t>(states[channel].first));
            file[at + 2] = states[channel].second;
        }
    }

    return file;
}

} // namespace twosf::testing
