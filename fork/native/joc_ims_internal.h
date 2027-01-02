/* MIT License, Copyright (c) 2027 TheM14 */
#pragma once

#include "audio/decode/joc_ac4.h"
#include "audio/decode/joc_ims.h"

// Share the player's AC-4 settings without changing the exported joc_ims_open ABI.
joc_ims *open_ims(const char *path, const joc_ac4_options &options, joc_ims_error *error);
