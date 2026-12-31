#include "audio/decode/joc_layout.h"

#include <dekophony_equal_power.h>
#include <bit>
#include <cstring>

#ifdef JOC_BED_STATIC
#include <windows.h>
#endif

namespace {
// Translate individual speaker names. Only the renderer knows their PCM order.
struct Speaker {
    const char* name;
    const char* mpv;
    unsigned bit; // mp_speaker_id / AVChannel
};
constexpr Speaker speakers[] = {
    {"L", "fl", 0},    {"R", "fr", 1},
    {"C", "fc", 2},    {"LFE", "lfe", 3},
    {"Lrs", "bl", 4},  {"Rrs", "br", 5},
    {"Ls", "sl", 9},   {"Rs", "sr", 10},
    {"Ltf", "tfl", 12}, {"Rtf", "tfr", 14},
    {"Ltr", "tbl", 15}, {"Rtr", "tbr", 17},
    {"Lw", "wl", 31},   {"Rw", "wr", 32},
    {"Ltm", "tsl", 36}, {"Rtm", "tsr", 37},
};
} // namespace

unsigned joc_map_speakers(const char* layout, joc_speaker_map* out) {
#ifdef JOC_BED_STATIC
    // The plugin loads the user's core at runtime. Its import keeps this
    // module loaded for the lifetime of the render stream.
    HMODULE module = GetModuleHandleW(L"dekophony_equal_power.dll");
    if (!module) return 0;
    auto abi = reinterpret_cast<decltype(&dekophony_equal_power_abi_version)>(
        GetProcAddress(module, "dekophony_equal_power_abi_version"));
    auto query = reinterpret_cast<decltype(&dekophony_equal_power_layout)>(
        GetProcAddress(module, "dekophony_equal_power_layout"));
    if (!abi || !query) return 0;
#else
    auto abi = dekophony_equal_power_abi_version;
    auto query = dekophony_equal_power_layout;
#endif
    if (!layout || !out || abi() != DEKOPHONY_EQUAL_POWER_ABI_VERSION) return 0;
    const char* const* names = nullptr;
    const unsigned count = query(layout, &names);
    return joc_translate_speakers(names, count, out);
}

unsigned joc_translate_speakers(const char* const* names, unsigned count, joc_speaker_map* out) {
    if (!out || !names || !count || count > JOC_MAX_SPEAKERS) return 0;

    *out = {};
    size_t pos = 0;
    uint64_t bits[JOC_MAX_SPEAKERS]{};
    for (unsigned i = 0; i < count; ++i) {
        if (!names[i]) return 0;
        const Speaker* match = nullptr;
        for (const auto& speaker : speakers) {
            if (std::strcmp(names[i], speaker.name) == 0) {
                match = &speaker;
                break;
            }
        }
        if (!match) return 0;
        if (i) out->mpv[pos++] = '-';
        const size_t length = std::strlen(match->mpv);
        if (pos + length >= sizeof(out->mpv)) return 0;
        std::memcpy(out->mpv + pos, match->mpv, length);
        pos += length;
        bits[i] = uint64_t{1} << match->bit;
        if (out->mask & bits[i]) return 0;
        out->mask |= bits[i];
    }
    // A mask always implies ascending bit order. The native decoder can
    // pass the original order directly, while a masked stream must follow it.
    for (unsigned i = 0; i < count; ++i)
        out->order[std::popcount(out->mask & (bits[i] - 1))] = static_cast<uint8_t>(i);
    return count;
}
