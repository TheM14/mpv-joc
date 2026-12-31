#pragma once

#include "joc_bed.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { JOC_MAX_SPEAKERS = 16 };

struct joc_speaker_map {
    char mpv[JOC_MAX_SPEAKERS * 4]; /* speaker codes joined by '-' */
    uint64_t mask;       /* FFmpeg speaker bits, including positions beyond WAVE */
    uint8_t order[JOC_MAX_SPEAKERS]; /* renderer index for each channel in mask order */
};

/* Returns Dekophony's interleaved channel count, or 0 on an invalid map. */
JOC_BED_API unsigned joc_map_speakers(const char *layout, struct joc_speaker_map *out);

#ifdef __cplusplus
}

// The in-process object renderer owns the channel descriptors for A-JOC.
unsigned joc_translate_speakers(const char *const *names, unsigned count, joc_speaker_map *out);
#endif
