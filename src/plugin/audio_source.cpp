#include "audio_source.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "audio/decode/joc_layout.h"
#include "log.h"

namespace joc_mpv {
namespace {
constexpr std::size_t kBlockFrames = 1536;  // one E-AC-3 frame
}

Source::Source() = default;

Source::~Source() { close(); }

bool Source::open(const std::string& path, const joc_decode::Settings& settings,
                  double duration_seconds, bool attach, std::string* error) {
    close();
    std::lock_guard<std::mutex> guard(mutex_);
    int24_ = settings.force_int24;
    duration_ = duration_seconds;
    pcm_mode_ = settings.pcm_takeover;
    if (settings.ac4) {
        joc_ac4_options opts{};
        if (settings.output == joc_decode::Output::kBinaural)
            opts.profile = settings.hrtf_file.c_str();
        opts.layout = settings.speaker_layout.c_str();
        opts.gain_db = settings.gain_db;
        opts.tail_seconds = settings.tail_seconds;
        opts.mode = static_cast<int>(settings.binaural_mode);
        opts.filterbank = static_cast<int>(settings.rosella_filterbank);
        opts.ims_bands = settings.ims_bands;
        opts.dialnorm = settings.dialnorm;
        opts.playback = attach;
        opts.force_ajoc_mode = settings.force_ajoc_mode;
        joc_ac4_error detail{};
        ac4_ = joc_ac4_open(path.c_str(), &opts, &ac4_info_, &detail);
        if (!ac4_) {
            if (error) *error = detail.message;
            return false;
        }
        if (settings.dialnorm)
            joc_log::line("AC-4 %s: Dialnorm target -31 dBFS", ac4_info_.ajoc ? "A-JOC" : "IMS");
        channels_ = ac4_info_.channels;
        total_samples_ = ac4_info_.samples;
        duration_ = static_cast<double>(total_samples_) / 48000.0;
    } else {
        if (!open_dekophony(path, settings, error)) return false;
    }
    mask_ = 3; // FL, FR for stereo, binaural and IMS
    if (channels_ > 2) {
        joc_speaker_map map = ac4_info_.speakers;
        if (!ac4_ && joc_map_speakers(settings.speaker_layout.c_str(), &map) != channels_) {
            if (error) *error = "cannot map Dekophony speaker layout " + settings.speaker_layout;
            engine_.stop();
            return false;
        }
        mask_ = map.mask;
        for (unsigned i = 0; i < channels_; ++i) {
            if (map.order[i] == i) continue;
            // Manual WAV captures always retain the renderer's original order.
            if (attach) order_.assign(map.order, map.order + channels_);
            else mask_ = 0;
            break;
        }
        joc_log::line("speaker map: %s, output mask 0x%llx", map.mpv,
                      static_cast<unsigned long long>(mask_));
    }
    produced_bytes_ = 0;
    carry_.clear();
    skip_bytes_ = 0;
    block_.assign(kBlockFrames * channels_, 0.0f);
    if (int24_) packed_.assign(kBlockFrames * channels_ * 3u, 0);
    open_ = true;
    return true;
}

bool Source::open_dekophony(const std::string& path, const joc_decode::Settings& settings,
                            std::string* error) {
    if (!(duration_ > 0.0) && !pcm_mode_) {
        if (error != nullptr) *error = "the input duration is unknown";
        return false;
    }
    if (pcm_mode_) {
        if (!pcm_.start(path, settings, error)) {
            pcm_.stop();
            return false;
        }
    } else if (!engine_.start(path, settings, error)) {
        engine_.stop();
        return false;
    }
    if (pcm_mode_ && !(duration_ > 0.0)) duration_ = pcm_.length_seconds();
    channels_ = pcm_mode_ ? 2u : engine_.channels();
    if (channels_ == 0) {
        if (error != nullptr) *error = "the renderer produced no output channels";
        engine_.stop();
        return false;
    }
    total_samples_ = static_cast<std::uint64_t>(std::llround(duration_ * 48000.0));
    return true;
}

void Source::close() {
    std::lock_guard<std::mutex> guard(mutex_);
    joc_ac4_close(ac4_);
    ac4_ = nullptr;
    ac4_info_ = {};
    if (open_) {
        engine_.stop();
        pcm_.stop();
    }
    open_ = false;
    order_.clear();
    pcm_mode_ = false;
    channels_ = 0;
    total_samples_ = 0;
    produced_bytes_ = 0;
    carry_.clear();
    skip_bytes_ = 0;
}

std::size_t Source::read(std::uint64_t data_byte_offset, std::uint8_t* out, std::size_t count,
                         std::string* error, std::function<bool()> cancelled) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (cancelled()) return 0;
    if (!open_) {
        if (error != nullptr) *error = "the renderer is not running";
        return 0;
    }
    const std::uint64_t total = data_bytes();
    if (data_byte_offset >= total) return 0;
    count = static_cast<std::size_t>(std::min<std::uint64_t>(count, total - data_byte_offset));

    const unsigned frame_bytes = bytes_per_frame();
    // What the renderer has produced but the caller has not taken yet.
    const std::uint64_t deliverable = produced_bytes_ - carry_.size();
    if (data_byte_offset != deliverable) {
        const std::uint64_t sample = data_byte_offset / frame_bytes;
        const std::size_t intra = static_cast<std::size_t>(data_byte_offset % frame_bytes);
        joc_log::line("source: reposition to sample %llu (was byte %llu, byte %llu)",
                      static_cast<unsigned long long>(sample),
                      static_cast<unsigned long long>(deliverable),
                      static_cast<unsigned long long>(data_byte_offset));
        if (is_ajoc()) {
            bool complete;
            int index_error;
            const auto covered = joc_ac4_indexed(ac4_, &complete, &index_error);
            joc_log::line("A-JOC: indexed %llu samples, complete=%d error=%d",
                          static_cast<unsigned long long>(covered), complete, index_error);
        } else if (pcm_mode_) {
            if (!pcm_.seek(static_cast<double>(sample) / 48000.0, duration_, error)) return 0;
        } else if (!ac4_ && !engine_.seek(static_cast<double>(sample) / 48000.0, duration_, error)) {
            return 0;
        }
        produced_bytes_ = sample * frame_bytes;
        carry_.clear();
        skip_bytes_ = intra;
    }

    std::size_t written = 0;
    // Leftovers from an earlier block come first: a block is a whole number of
    // frames and the caller may have asked for a smaller piece.
    if (!carry_.empty()) {
        const std::size_t take = std::min(count, carry_.size());
        std::memcpy(out, carry_.data(), take);
        carry_.erase(carry_.begin(), carry_.begin() + static_cast<std::ptrdiff_t>(take));
        written += take;
    }
    while (written < count) {
        const std::uint64_t remaining_samples = total_samples_ - produced_bytes_ / frame_bytes;
        if (remaining_samples == 0) break;
        const std::size_t want =
            static_cast<std::size_t>(std::min<std::uint64_t>(kBlockFrames, remaining_samples));
        std::size_t got;
        if (ac4_) {
            joc_ac4_error detail{};
            auto abort = [](void* ctx) { return (*static_cast<std::function<bool()>*>(ctx))(); };
            const int n = joc_ac4_read(ac4_, produced_bytes_ / frame_bytes, block_.data(),
                                       static_cast<int>(want), abort, &cancelled, &detail);
            if (n == JOC_AC4_CANCELLED) {
                // Any byte offset within this frame belonged to the old range.
                skip_bytes_ = 0;
                return 0;
            }
            if (n < 0) {
                if (error) *error = detail.message;
                break;
            }
            got = static_cast<std::size_t>(n);
        } else {
            got = pcm_mode_ ? pcm_.read(block_.data(), want, error)
                            : engine_.read(block_.data(), want, error);
        }
        if (got == 0) break;
        if (!order_.empty()) {
            for (std::size_t i = 0; i < got; ++i) {
                float* frame = block_.data() + i * channels_;
                float reordered[JOC_MAX_SPEAKERS];
                for (unsigned ch = 0; ch < channels_; ++ch) reordered[ch] = frame[order_[ch]];
                std::copy_n(reordered, channels_, frame);
            }
        }
        produced_bytes_ += static_cast<std::uint64_t>(got) * frame_bytes;

        std::size_t produced = 0;
        const std::uint8_t* source = nullptr;
        if (int24_) {
            joc_decode::pack_int24(block_.data(), got * channels_, packed_.data());
            produced = got * channels_ * 3u;
            source = packed_.data();
        } else {
            produced = got * channels_ * sizeof(float);
            source = reinterpret_cast<const std::uint8_t*>(block_.data());
        }
        std::size_t skip = 0;
        if (skip_bytes_ != 0) {
            skip = std::min(skip_bytes_, produced);
            skip_bytes_ -= skip;
        }
        const std::size_t available = produced - skip;
        const std::size_t take = std::min(count - written, available);
        std::memcpy(out + written, source + skip, take);
        written += take;
        if (take < available) {
            carry_.assign(source + skip + take, source + produced);
        }
    }
    return written;
}

}  // namespace joc_mpv
