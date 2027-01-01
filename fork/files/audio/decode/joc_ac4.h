/* MIT License, Copyright (c) 2026 TheM14 */
#pragma once

#include <stdbool.h>
#include "joc_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

struct joc_ac4;
struct joc_ac4_error {
    char message[512];
    bool ims_packet; /* IMS rejected a packet, possibly missing pre-roll */
};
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

/* Local file with a directly readable UTF-8 path. */
JOC_BED_API struct joc_ac4 *joc_ac4_open(const char *path, const struct joc_ac4_options *options,
                                         struct joc_ac4_info *info, struct joc_ac4_error *error);
/* Probe and consume the first raw_ac4_frame. mpv owns the stream. */
JOC_BED_API struct joc_ac4 *joc_ac4_open_packets(const uint8_t *data, size_t size,
                                                 const struct joc_ac4_options *options,
                                                 struct joc_ac4_info *info,
                                                 struct joc_ac4_error *error);
JOC_BED_API void joc_ac4_close(struct joc_ac4 *session);

/* Feed another raw_ac4_frame, or NULL at EOF. Set restart on the first packet
 * after a seek. Drain available PCM before supplying another packet. */
JOC_BED_API bool joc_ac4_feed(struct joc_ac4 *session, const uint8_t *data, size_t size,
                             bool restart, struct joc_ac4_error *error);

/* Files use absolute presentation offsets. Packet input reads sequentially
 * from zero after each restart. Zero frames means more input is needed or
 * EOF was drained. A negative result indicates cancellation or failure. */
enum { JOC_AC4_ERROR = -1, JOC_AC4_CANCELLED = -2 };
typedef bool (*joc_ac4_cancel)(void *context);
JOC_BED_API int joc_ac4_read(struct joc_ac4 *session, uint64_t offset, float *out, int frames,
                             joc_ac4_cancel cancel, void *context, struct joc_ac4_error *error);

/* Nonblocking diagnostics. Coverage is [0, returned sample), independent of EOF. */
JOC_BED_API uint64_t joc_ac4_indexed(const struct joc_ac4 *session, bool *complete, int *error);

#ifdef __cplusplus
}
#endif
