/* MIT License, Copyright (c) 2026 TheM14 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(JOC_BED_STATIC)
#define JOC_IMS_API
#elif !defined(_WIN32)
#define JOC_IMS_API __attribute__((visibility("default")))
#elif defined(JOC_BED_BUILD)
#define JOC_IMS_API __declspec(dllexport)
#else
#define JOC_IMS_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct joc_ims;
struct joc_ims_error { char message[512]; };

/* UTF-8 local paths. A null path selects packet input, a null or empty
 * profile selects the stereo core. Packet input has no known sample count.
 * Offsets and counts refer to presentation samples per channel at 48 kHz. */
JOC_IMS_API struct joc_ims *joc_ims_open(const char *path, const char *profile,
                                         double gain_db, int bands, struct joc_ims_error *error);
JOC_IMS_API void joc_ims_close(struct joc_ims *ims);
JOC_IMS_API uint64_t joc_ims_count(const struct joc_ims *ims);
/* Feed a packet or NULL at EOF. Restart after a seek. Read all available
 * output before feeding the next packet. Offsets are ignored in this mode. */
JOC_IMS_API bool joc_ims_feed(struct joc_ims *ims, const uint8_t *data, size_t size,
                             bool restart, struct joc_ims_error *error);
/* Reads interleaved float pairs. 0 = EOF or more input needed, -1 = error. */
JOC_IMS_API int joc_ims_read(struct joc_ims *ims, uint64_t offset, float *out,
                             int frames, struct joc_ims_error *error);

#ifdef __cplusplus
}
#endif
