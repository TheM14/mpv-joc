// MIT License, Copyright (c) 2026 TheM14
#include "audio/decode/joc_bed.h"

#include <algorithm>
#include <array>
#include <deque>
#include <vector>

#include <dekophony/eac3_raw.h>
#include <dekophony_core.h>

namespace native = dekophony::eac3;

namespace {
bool valid_carrier(const std::vector<native::Speaker>& speakers, bool core_only) {
    using S = native::Speaker;
    static constexpr std::array surround{S::L, S::R, S::C, S::LFE, S::Ls, S::Rs};
    static constexpr std::array rear{S::L, S::R, S::C, S::LFE, S::Lrs, S::Rrs, S::Ls, S::Rs};
    if (core_only) return std::ranges::equal(speakers, surround);
    if (std::ranges::equal(speakers, rear)) return true;
    // Both 5.1.2 variants put their height pair after the surrounds.
    return speakers.size() == 8 && std::equal(surround.begin(), surround.end(), speakers.begin()) &&
        ((speakers[6] == S::Vhl && speakers[7] == S::Vhr) ||
         (speakers[6] == S::Lts && speakers[7] == S::Rts));
}
}  // namespace

struct joc_bed {
    explicit joc_bed(native::RawOptions options)
        : decoder(options), core_only(options.core_only) {}

    native::RawDecoder decoder;
    const bool core_only;
    native::RawPcm pcm;
    // The decoder can look ahead. Advance the compressed stream only when
    // the corresponding 1536 samples are ready, including the last frame.
    std::deque<std::vector<uint8_t>> pending;
    std::vector<uint8_t> current;
    std::array<float, 8 * DEKOPHONY_FRAME_SAMPLES> samples;
    int64_t position = 0;
    bool finished = false;
    bool warned = false;
    const char* error = "native E-AC-3 decoder failed";
    std::string detail;
};

joc_bed* joc_bed_create(int config, int dialnorm) try {
    if (config < 0 || config > 4) return nullptr;
    native::RawOptions options;
    options.core_only = config == 0 || config == 3;
    options.target_level = dialnorm ? -31 : 0;
    options.drc_scale = 0;
    return new joc_bed(options);
} catch (...) {
    return nullptr;
}

void joc_bed_destroy(joc_bed* bed) {
    delete bed;
}

int joc_bed_push(joc_bed* bed, const uint8_t* bytes, size_t size) try {
    if (!bytes) {
        bed->decoder.finish();
        bed->finished = true;
    } else {
        bed->pending.emplace_back(bytes, bytes + size);
        bed->decoder.push(bed->pending.back());
    }
    return 1;
} catch (...) {
    return 0;
}

int joc_bed_next(joc_bed* bed, joc_bed_frame* frame) try {
    using Result = native::RawDecoder::Result;
    auto& pcm = bed->pcm;
    switch (bed->decoder.next(pcm)) {
    case Result::NeedInput:
        if (!bed->finished) return 0;
        bed->error = "native decoder requested input after EOF";
        return -1;
    case Result::End:
        if (bed->pending.empty()) return 0;
        bed->error = "missing E-AC-3 carrier frame";
        return -1;
    case Result::Error:
        bed->detail = bed->decoder.status().message();
        bed->error = bed->detail.c_str();
        return -1;
    case Result::Frame:
        break;
    }
    if (bed->pending.empty() || pcm.pts_samples != bed->position ||
        pcm.sample_rate != 48000 || pcm.samples != DEKOPHONY_FRAME_SAMPLES ||
        !valid_carrier(pcm.speakers, bed->core_only) ||
        pcm.interleaved.size() != DEKOPHONY_FRAME_SAMPLES * pcm.speakers.size()) {
        bed->error = "expected a matching 48 kHz, 1536-sample JOC carrier frame";
        return -1;
    }
    bed->current = std::move(bed->pending.front());
    bed->pending.pop_front();
    bed->position += pcm.samples;
    std::transform(pcm.interleaved.begin(), pcm.interleaved.end(), bed->samples.begin(),
                   [](double value) { return static_cast<float>(value); });
    *frame = {bed->current.data(), bed->current.size(), bed->samples.data(),
              static_cast<unsigned>(pcm.speakers.size()), nullptr};
    if (!bed->warned && (pcm.concealed || !pcm.warning.empty())) {
        frame->warning = pcm.warning.empty() ? "concealed frame" : pcm.warning.c_str();
        bed->warned = true;
    }
    return 1;
} catch (...) {
    return -1;
}

const char* joc_bed_error(const joc_bed* bed) {
    return bed->error;
}
