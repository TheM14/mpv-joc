/* MIT License, Copyright (c) 2026 TheM14 */
#pragma once

#include <stdbool.h>
#include "joc_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

struct joc_ac4;
struct joc_ac4_error { char message[512]; };
struct joc_ac4_options {
    const char *profile; /* UTF-8 headphone model, NULL for speakers or IMS stereo */
    const char *layout;
    double gain_db;
    double tail_seconds;
    int mode;
    int filterbank;
    int ims_bands;
    bool dialnorm;
    bool playback; /* allow indexing after the first PCM block */
    bool force_ajoc_mode; /* use mode for all A-JOC objects in binaural output */
};

struct joc_ac4_info {
    uint64_t samples; /* presentation length per channel at 48 kHz */
    unsigned channels;
    bool ajoc;
    struct joc_speaker_map speakers; /* populated for speaker rendering */
};

JOC_BED_API struct joc_ac4 *joc_ac4_open(const char *path, const struct joc_ac4_options *options,
                                         struct joc_ac4_info *info, struct joc_ac4_error *error);
JOC_BED_API void joc_ac4_close(struct joc_ac4 *session);

/* Absolute presentation offset. Returns interleaved frames, 0 at EOF, or a
 * negative status. On cancellation discard the buffer and retry at any offset. */
enum { JOC_AC4_ERROR = -1, JOC_AC4_CANCELLED = -2 };
typedef bool (*joc_ac4_cancel)(void *context);
JOC_BED_API int joc_ac4_read(struct joc_ac4 *session, uint64_t offset, float *out, int frames,
                             joc_ac4_cancel cancel, void *context, struct joc_ac4_error *error);

/* Nonblocking diagnostics. Coverage is [0, returned sample), independent of EOF. */
JOC_BED_API uint64_t joc_ac4_indexed(const struct joc_ac4 *session, bool *complete, int *error);

#ifdef __cplusplus
}
#endif
