#pragma once

#include <cstdint>
#include <string>

namespace joc_mpv {

// 68-byte WAVE_FORMAT_EXTENSIBLE header, or a 104-byte RF64 header when the data
// chunk would not fit a 32-bit size.
std::string wav_header(unsigned channels, unsigned bits_per_sample, std::uint32_t mask,
                       std::uint64_t data_bytes);

}  // namespace joc_mpv
