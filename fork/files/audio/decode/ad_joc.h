/*
 * MIT License, Copyright (c) 2026 TheM14
 *
 * This file is compiled into mpv, so the resulting player is distributed under
 * mpv's own license (LGPL-2.1-or-later, or GPL-2.0-or-later when built with
 * -Dgpl=true).  mpv's license text is in LICENSE-mpv.
 */

/* --ad-joc-* options, shared by the decoder (audio/decode/ad_joc.c) and the
 * option table (options/options.c).  These are ordinary mpv options, so
 * mpv.conf carries them: "ad-joc-binaural=yes", "ad-joc-hrtf=...". */
#pragma once

#include <stdbool.h>

#include "options/m_option.h"

struct ad_joc_params {
    bool binaural;      /* binaural (stereo) output; off uses the speaker layout */
    bool pcm;           /* also decode ordinary PCM/compressed audio into the renderer */
    bool dialnorm;      /* apply dialogue normalization to E-AC-3 JOC, AC-4 A-JOC and IMS */
    char *hrtf;         /* Rosella .personalized_headphone model */
    char *layout;       /* speaker layout name, e.g. "7.1" or "9.1.6" */
    bool int24;         /* quantise the output to the renderer's int24 rule */
    int ims_bands;      /* number of active AC-4 IMS QMF subbands */
    int binaural_mode;  /* JOC_BINAURAL_NEAR(1) / FAR(2) / MID(3) */
    bool force_ajoc_mode;
    int rosella_filterbank; /* dekophony_rosella_filterbank */
    double gain_db;
};

extern const struct m_sub_options ad_joc_conf;
struct mpv_global;
bool ad_joc_requested(struct mpv_global *global);
bool ad_joc_ac4_packet_source(const char *url);
#define JOC_AC4_PREROLL 2.0
