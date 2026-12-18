/* MIT License, Copyright (c) 2026 TheM14 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* The Windows player uses MinGW and the decoder uses MSVC. Keep allocation,
 * C++ exceptions and the lifetime of the borrowed buffers inside the decoder. */
#if defined(JOC_BED_STATIC)
#define JOC_BED_API
#elif defined(_WIN32)
#ifdef JOC_BED_BUILD
#define JOC_BED_API __declspec(dllexport)
#else
#define JOC_BED_API __declspec(dllimport)
#endif
#else
#define JOC_BED_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct joc_bed;
struct joc_bed_frame {
    const uint8_t *bytes;
    size_t size;
    const float *pcm;
    unsigned channels;
    const char *warning;
};

JOC_BED_API struct joc_bed *joc_bed_create(int config, int dialnorm);
JOC_BED_API void joc_bed_destroy(struct joc_bed *bed);
/* Push one complete audio frame including dependents, or NULL at EOF. */
JOC_BED_API int joc_bed_push(struct joc_bed *bed, const uint8_t *bytes, size_t size);
/* 1 = paired frame valid until the next call, 0 = drained, -1 = error. */
JOC_BED_API int joc_bed_next(struct joc_bed *bed, struct joc_bed_frame *frame);
JOC_BED_API const char *joc_bed_error(const struct joc_bed *bed);

#ifdef __cplusplus
}
#endif
