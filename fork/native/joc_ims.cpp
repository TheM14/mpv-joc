/* MIT License, Copyright (c) 2026 TheM14 */
#include "audio/decode/joc_ims.h"
#include <ac4ims/decoder.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
void report(joc_ims_error *error, const char *message) noexcept {
    if (error) std::snprintf(error->message, sizeof(error->message), "%s", message);
}

std::filesystem::path utf8_path(const char *text) {
    std::u8string value(std::strlen(text), u8'\0');
    std::memcpy(value.data(), text, value.size());
    return std::filesystem::path(value);
}

ac4ims::FileOptions options(const char *profile, int bands) {
    ac4ims::FileOptions opts;
    opts.bands = bands;
    if (profile && *profile) opts.headphones = utf8_path(profile);
    return opts;
}
} // namespace

struct joc_ims {
    ac4ims::FileDecoder decoder;
    double gain;
    // A view is valid until FileDecoder::read or seek. Keep the unused part
    // when mpv requests a block that ends inside a decoded frame.
    std::span<const ac4ims::Sample> pending;

    joc_ims(const char *path, const char *profile, double gain_db, int bands)
        : decoder(utf8_path(path), options(profile, bands)),
          gain(std::pow(10.0, gain_db / 20.0)) {
        refill(); // Reject unsupported streams before switching tracks.
    }

    void refill() {
        const auto view = decoder.read();
        pending = view.stereo.empty() ? view.binaural : view.stereo;
        if (pending.empty()) throw std::runtime_error("unexpected end of AC-4 audio");
    }

    int read(uint64_t offset, float *out, int frames) {
        if (offset >= decoder.sample_count() || frames <= 0) return 0;
        if (offset != decoder.position() - pending.size()) {
            pending = {};
            decoder.seek(offset);
        }
        const auto want = std::min<uint64_t>(frames, decoder.sample_count() - offset);
        size_t done = 0;
        while (done < want) {
            if (pending.empty()) refill();
            const auto part = pending.first(std::min<size_t>(pending.size(), want - done));
            for (const auto &pair : part) {
                for (double sample : pair) {
                    const double v = sample * gain;
                    if (!(std::abs(v) <= std::numeric_limits<float>::max()))
                        throw std::runtime_error("AC-4 sample outside float32 range");
                    *out++ = static_cast<float>(v);
                }
            }
            pending = pending.subspan(part.size());
            done += part.size();
        }
        return static_cast<int>(done);
    }
};

joc_ims *joc_ims_open(const char *path, const char *profile, double gain_db, int bands,
                      joc_ims_error *error) {
    try {
        return new joc_ims(path, profile, gain_db, bands);
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "cannot initialize AC-4 IMS decoder");
    }
    return nullptr;
}

void joc_ims_close(joc_ims *ims) { delete ims; }
uint64_t joc_ims_count(const joc_ims *ims) { return ims->decoder.sample_count(); }

int joc_ims_read(joc_ims *ims, uint64_t offset, float *out, int frames, joc_ims_error *error) {
    try {
        return ims->read(offset, out, frames);
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "AC-4 IMS decode failed");
    }
    return -1;
}
