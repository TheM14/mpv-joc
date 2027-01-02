/* MIT License, Copyright (c) 2026 TheM14 */
#include "joc_ims_internal.h"
#include <ac4ims/decoder.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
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
} // namespace

struct joc_ims {
    std::optional<ac4ims::FileDecoder> file;
    std::optional<ac4ims::Decoder> stream;
    double gain;
    size_t skip = 0;
    // Both decoders lend us the block until the next decode, seek or reset.
    std::span<const ac4ims::Sample> pending;

    joc_ims(const char *path, const joc_ac4_options &options)
        : gain(std::pow(10.0, options.gain_db / 20.0)) {
        ac4ims::FileOptions opts;
        opts.bands = options.ims_bands;
        opts.target_level = options.dialnorm ? -31 : 0;
        if (options.profile && *options.profile) opts.headphones = utf8_path(options.profile);
        if (path) {
            file.emplace(utf8_path(path), opts);
            refill(); // Reject unsupported files before switching tracks.
        } else {
            stream.emplace(opts);
            skip = stream->delay_samples();
        }
    }

    void refill() {
        const auto view = file->read();
        pending = view.stereo.empty() ? view.binaural : view.stereo;
        if (pending.empty()) throw std::runtime_error("unexpected end of AC-4 audio");
    }

    void feed(const uint8_t *data, size_t size, bool restart) {
        if (!stream) throw std::runtime_error("expected IMS packet input");
        if (restart) {
            pending = {};
            stream->reset();
            skip = stream->delay_samples();
        }
        if (!pending.empty()) throw std::runtime_error("unread IMS audio");
        // FileDecoder handles delay internally. For packets, discard the
        // initial delay once and recover the same number of samples at EOF.
        const auto view = data ? stream->decode_view({data, size}) : stream->drain_view();
        pending = view.stereo.empty() ? view.binaural : view.stereo;
        const auto drop = std::min(skip, pending.size());
        pending = pending.subspan(drop);
        skip -= drop;
    }

    int read(uint64_t offset, float *out, int frames) {
        if (frames <= 0) return 0;
        size_t want = std::min<size_t>(frames, pending.size());
        if (file) {
            if (offset >= file->sample_count()) return 0;
            if (offset != file->position() - pending.size()) {
                pending = {};
                file->seek(offset);
            }
            want = std::min<uint64_t>(frames, file->sample_count() - offset);
        }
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

joc_ims *open_ims(const char *path, const joc_ac4_options &options, joc_ims_error *error) {
    try {
        return new joc_ims(path, options);
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "cannot initialize AC-4 IMS decoder");
    }
    return nullptr;
}

joc_ims *joc_ims_open(const char *path, const char *profile, double gain_db, int bands,
                      joc_ims_error *error) {
    joc_ac4_options options{};
    options.profile = profile;
    options.gain_db = gain_db;
    options.ims_bands = bands;
    return open_ims(path, options, error);
}

void joc_ims_close(joc_ims *ims) { delete ims; }
uint64_t joc_ims_count(const joc_ims *ims) { return ims->file ? ims->file->sample_count() : 0; }

bool joc_ims_feed(joc_ims *ims, const uint8_t *data, size_t size, bool restart, joc_ims_error *error) {
    try {
        ims->feed(data, size, restart);
        return true;
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "AC-4 IMS packet decode failed");
    }
    return false;
}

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
