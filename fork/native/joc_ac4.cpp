/* MIT License, Copyright (c) 2026 TheM14 */
#include "audio/decode/joc_ac4.h"
#ifdef JOC_HAS_IMS
#include "audio/decode/joc_ims.h"
#endif

#include <dekophony/ac4_ajoc_decoder.h>
#include <dekophony/dolby_equal_power_speaker.h>
#include <dekophony/rosella_binaural.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using namespace dekophony;

void check(const Status &status) {
    if (!status.ok()) throw std::runtime_error(status.stage() + ": " + status.message());
}

void report(joc_ac4_error *error, const char *message) noexcept {
    if (error) std::snprintf(error->message, sizeof(error->message), "%s", message);
}

class ObjectSession {
    ac4::Decoder decoder_;
    dolby_equal_power::Renderer speakers_;
    std::unique_ptr<binaural::Renderer> phones_;
    audio::ObjectAudioFrame frame_;
    std::vector<double> block_;
    uint64_t start_ = 0, length_ = 0, next_ = 0;
    unsigned channels_ = 0;
    double gain_;
    bool force_mode_ = false;
    bool drained_ = false;
    bool index_pending_;
    bool packets_ = false;
    bool finished_ = false;
    ac4::Options decode_options_;
    int index_error_ = 0;

    uint64_t end() const { return start_ + block_.size() / channels_; }

    void render_frame(bool eof) {
        start_ = end();
        block_.clear();
        if (eof) {
            drained_ = true;
            // Rosella can hold programme audio at EOF. Discard any extra room tail in read().
            if (phones_) check(phones_->finish(block_));
        } else {
            if (gain_ != 1.0)
                for (auto &v : frame_.pcm_planar) v = static_cast<float>(v * gain_);
            // Rosella falls back to the selected profile when there are no mode
            // commands. Filter these on every frame, including seek pre-roll.
            if (force_mode_ && frame_.metadata) {
                for (auto &object : frame_.metadata->objects)
                    for (auto &block : object.blocks)
                        block.render.binaural_mode.reset();
            }
            check(phones_ ? phones_->render_view(frame_.view(), block_)
                          : speakers_.render_view(frame_.view(), block_));
        }
        if (block_.size() % channels_) throw std::runtime_error("invalid A-JOC output block");
    }

    void render() {
        if (drained_) throw std::runtime_error("short A-JOC presentation");
        bool eof = false;
        check(decoder_.read(frame_, eof));
        render_frame(eof);
    }

    int pull(float *out, int frames) {
        // Rosella buffers multiple input frames, then returns a large block.
        // Consume that block completely before asking mpv for another packet.
        while (next_ == end()) {
            if (decoder_.ready()) {
                check(decoder_.pull(frame_));
                render_frame(false);
            } else if (finished_ && !drained_) {
                render_frame(true);
                // Only buffered programme samples belong to the track.
                const auto samples = decoder_.stats().samples;
                if (end() < samples || start_ > samples)
                    throw std::runtime_error("invalid A-JOC stream length");
                block_.resize((samples - start_) * channels_);
            } else {
                return 0;
            }
        }
        const auto n = std::min<uint64_t>(frames, end() - next_);
        const double *src = block_.data() + (next_ - start_) * channels_;
        std::transform(src, src + n * channels_, out, [](double x) { return static_cast<float>(x); });
        next_ += n;
        return static_cast<int>(n);
    }

public:
    explicit ObjectSession(const joc_ac4_options &opts)
        : gain_(std::pow(10.0, opts.gain_db / 20.0)), index_pending_(opts.playback) {}

    Status open(const char *path, std::span<const uint8_t> first, bool dialnorm) {
        decode_options_.target_level = dialnorm ? -31 : 0;
        packets_ = !path;
        if (packets_) {
            check(decoder_.open_stream(decode_options_));
            return decoder_.push_packet(first);
        }
        ac4::DecodeRequest request;
        request.path = path;
        request.options = decode_options_;
        return decoder_.open(request);
    }

    void feed(const uint8_t *data, size_t size, bool restart) {
        if (!packets_) throw std::runtime_error("expected A-JOC packet input");
        if (restart && (decoder_.stats().coded_frames || finished_)) {
            check(decoder_.open_stream(decode_options_));
            check(phones_ ? phones_->reset() : speakers_.reset());
            block_.clear();
            next_ = start_ = 0;
            finished_ = drained_ = false;
        }
        if (data) {
            check(decoder_.push_packet({data, size}));
        } else {
            check(decoder_.finish());
            finished_ = true;
        }
    }

    void configure(const joc_ac4_options &opts, joc_ac4_info &info) {
        if (!packets_) {
            length_ = decoder_.sample_count();
            if (!length_) throw std::runtime_error("A-JOC presentation length unavailable");
        }

        if (opts.profile && *opts.profile) {
            rosella::Options options;
            options.model_path = opts.profile;
            options.profile = static_cast<rosella::Profile>(opts.mode);
            if (opts.filterbank) options.filterbank = static_cast<rosella::Filterbank>(opts.filterbank);
            options.tail_seconds = opts.tail_seconds;
            check(rosella::create(options, phones_));
            force_mode_ = opts.force_ajoc_mode;
            channels_ = 2;
        } else {
            speaker::Options options;
            options.layout = opts.layout ? opts.layout : "";
            check(speakers_.open(options));
            const auto *layout = speakers_.layout();
            channels_ = speakers_.output_channels();
            if (!layout || !channels_ || layout->channels.size() != channels_ ||
                !joc_translate_speakers(layout->channels.data(), channels_, &info.speakers))
                throw std::runtime_error("cannot map A-JOC speaker layout " + options.layout);
        }
        info.samples = length_;
        info.channels = channels_;
        info.ajoc = true;
    }

    ~ObjectSession() { decoder_.cancel_background_index(); }

    uint64_t indexed(bool *complete, int *error) const {
        const auto progress = decoder_.index_progress();
        if (complete) *complete = progress.state == ac4::IndexState::Complete;
        if (error) *error = index_error_ ? index_error_ : static_cast<int>(progress.error);
        return progress.indexed_samples;
    }

    int read(uint64_t offset, float *out, int frames, joc_ac4_cancel cancel, void *context) {
        if (frames <= 0) return 0;
        if (packets_) return pull(out, frames);
        if (offset >= length_) return 0;
        auto cancelled = [&] { return cancel && cancel(context); };
        if (cancelled()) return JOC_AC4_CANCELLED;

        // Match foo_input_joc's renderer pre-roll in addition to the decoder's
        // internal warm-up. Keep the 512-sample Rosella and 32-sample speaker
        // block phases, and retain the live renderer for short forward skips.
        const uint64_t history = phones_ ? 81920 : 16384;
        uint64_t base = offset > history ? offset - history : 0;
        base -= base % 512;
        if (offset < start_ || base > end()) {
            const auto status = decoder_.seek(base, cancelled);
            if (status.code() == DEKOPHONY_ERR_CANCELLED) return JOC_AC4_CANCELLED;
            check(status);
            // Object PTS restarts at zero only on success. The output cursor
            // always addresses the edited presentation, including after a seek.
            check(phones_ ? phones_->reset() : speakers_.reset());
            start_ = base;
            block_.clear();
            drained_ = false;
        }

        const auto count = std::min<uint64_t>(frames, length_ - offset);
        const uint64_t stop = offset + count;
        if (phones_ && offset != next_ && offset >= end()) {
            // Rosella renders in large bursts. A seek can leave only a short
            // suffix of the first block. If it would run out before another
            // block can be rendered, prime that block before resuming playback.
            // Keep the existing pre-roll and the exact samples at the cut.
            using Clock = std::chrono::steady_clock;
            const auto begin = Clock::now();
            while (offset >= end()) {
                if (cancelled()) return JOC_AC4_CANCELLED;
                render();
            }
            const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
            if (!drained_ && end() < length_ && end() - offset < seconds * 48000) {
                std::vector<double> suffix(block_.begin() + (offset - start_) * channels_,
                                           block_.end());
                do {
                    if (cancelled()) return JOC_AC4_CANCELLED;
                    render();
                } while (block_.empty() && !drained_);
                block_.insert(block_.begin(), suffix.begin(), suffix.end());
                start_ = offset;
            }
        }
        while (offset < stop) {
            if (cancelled()) return JOC_AC4_CANCELLED;
            if (offset >= end()) {
                render(); // A renderer can consume several frames before returning PCM.
                continue;
            }
            const auto next = std::min(stop, end());
            const double *src = block_.data() + (offset - start_) * channels_;
            out = std::transform(src, src + (next - offset) * channels_, out,
                                 [](double x) { return static_cast<float>(x); });
            offset = next;
        }
        next_ = stop;
        if (index_pending_) {
            index_pending_ = false;
            // Optional and non-blocking. The foreground decoder can always seek on demand.
            index_error_ = static_cast<int>(decoder_.start_background_index().code());
        }
        return static_cast<int>(count);
    }
};
} // namespace

struct joc_ac4 {
    std::unique_ptr<ObjectSession> objects;
#ifdef JOC_HAS_IMS
    std::unique_ptr<joc_ims, decltype(&joc_ims_close)> ims{nullptr, joc_ims_close};
#endif
};

static joc_ac4 *open_session(const char *path, std::span<const uint8_t> first,
                             const joc_ac4_options *options, joc_ac4_info *info,
                             joc_ac4_error *error) {
    try {
        auto session = std::make_unique<joc_ac4>();
        *info = {};
        // open_stream alone accepts any input. Probe before selecting the
        // speaker map or loading a renderer, then keep the accepted decoder.
        session->objects = std::make_unique<ObjectSession>(*options);
        const auto status = session->objects->open(path, first, options->dialnorm);
        if (status.ok()) {
            session->objects->configure(*options, *info);
            return session.release();
        }
#ifdef JOC_HAS_IMS
        session->objects.reset();
        joc_ims_error ims_error{};
        session->ims.reset(joc_ims_open(path, options->profile, options->gain_db,
                                        options->ims_bands, &ims_error));
        if (session->ims) {
            if (path || joc_ims_feed(session->ims.get(), first.data(), first.size(), false, &ims_error)) {
                info->channels = 2;
                info->samples = joc_ims_count(session->ims.get());
                return session.release();
            }
            if (error) error->ims_packet = true;
        }
        if (error) std::snprintf(error->message, sizeof(error->message), "A-JOC: %s; IMS: %s",
                                 status.message().c_str(), ims_error.message);
#else
        check(status);
#endif
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "cannot initialize AC-4 decoder");
    }
    return nullptr;
}

joc_ac4 *joc_ac4_open(const char *path, const joc_ac4_options *options,
                       joc_ac4_info *info, joc_ac4_error *error) {
    if (!path) {
        report(error, "missing AC-4 file path");
        return nullptr;
    }
    return open_session(path, {}, options, info, error);
}

joc_ac4 *joc_ac4_open_packets(const uint8_t *data, size_t size, const joc_ac4_options *options,
                               joc_ac4_info *info, joc_ac4_error *error) {
    if (!data || !size) {
        report(error, "missing first AC-4 packet");
        return nullptr;
    }
    return open_session(nullptr, {data, size}, options, info, error);
}

void joc_ac4_close(joc_ac4 *session) { delete session; }

bool joc_ac4_feed(joc_ac4 *session, const uint8_t *data, size_t size,
                  bool restart, joc_ac4_error *error) {
    try {
#ifdef JOC_HAS_IMS
        if (session->ims) {
            joc_ims_error detail{};
            bool ok = joc_ims_feed(session->ims.get(), data, size, restart, &detail);
            if (!ok) {
                report(error, detail.message);
                if (error) error->ims_packet = true;
            }
            return ok;
        }
#endif
        session->objects->feed(data, size, restart);
        return true;
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "AC-4 packet decode failed");
    }
    return false;
}

uint64_t joc_ac4_indexed(const joc_ac4 *session, bool *complete, int *error) {
    if (complete) *complete = false;
    if (error) *error = 0;
    return session->objects ? session->objects->indexed(complete, error) : 0;
}

int joc_ac4_read(joc_ac4 *session, uint64_t offset, float *out, int frames,
                 joc_ac4_cancel cancel, void *context, joc_ac4_error *error) {
    try {
#ifdef JOC_HAS_IMS
        if (session->ims) {
            joc_ims_error detail{};
            int count = joc_ims_read(session->ims.get(), offset, out, frames, &detail);
            if (count < 0) report(error, detail.message);
            return count;
        }
#endif
        return session->objects->read(offset, out, frames, cancel, context);
    } catch (const std::exception &e) {
        report(error, e.what());
    } catch (...) {
        report(error, "AC-4 decode failed");
    }
    return JOC_AC4_ERROR;
}
