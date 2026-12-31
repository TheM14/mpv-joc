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
#ifdef JOC_HAS_IMS
    if (settings.ims) {
        joc_ims_error detail{};
        const char *profile = settings.output == joc_decode::Output::kBinaural
                                  ? settings.hrtf_file.c_str() : nullptr;
        ims_ = joc_ims_open(path.c_str(), profile, settings.gain_db, settings.ims_bands, &detail);
        if (!ims_) {
            if (error) *error = detail.message;
            return false;
        }
        channels_ = 2;
        total_samples_ = joc_ims_count(ims_);
        duration_ = static_cast<double>(total_samples_) / 48000.0;
    } else
#endif
    {
        if (!open_dekophony(path, settings, error)) return false;
    }
    mask_ = 3; // FL, FR for stereo, binaural and IMS
    if (channels_ > 2) {
        joc_speaker_map map{};
        if (joc_map_speakers(settings.speaker_layout.c_str(), &map) != channels_) {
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
#ifdef JOC_HAS_IMS
    joc_ims_close(ims_);
    ims_ = nullptr;
#endif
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
                         std::string* error) {
    std::lock_guard<std::mutex> guard(mutex_);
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
        if (pcm_mode_) {
            if (!pcm_.seek(static_cast<double>(sample) / 48000.0, duration_, error)) return 0;
        } else if (!is_ims() && !engine_.seek(static_cast<double>(sample) / 48000.0, duration_, error)) {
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
#ifdef JOC_HAS_IMS
        if (ims_) {
            joc_ims_error detail{};
            const int n = joc_ims_read(ims_, produced_bytes_ / frame_bytes, block_.data(),
                                       static_cast<int>(want), &detail);
            if (n < 0) {
                if (error) *error = detail.message;
                break;
            }
            got = static_cast<std::size_t>(n);
        } else
#endif
        {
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
