// MIT License, Copyright (c) 2026 TheM14
// Container I/O adapted from foo_input_joc. The same native decoder and
// complete audio frame boundaries are used by the plugin and ad_joc.
#include "eac3_input.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <span>
#include <system_error>
#include <thread>
#include <vector>

#include <dekophony/eac3_demux.h>

#include "audio/decode/joc_eac3.h"
#include "log.h"
#include "win_path.h"

namespace joc_decode {
namespace {

namespace demux = dekophony::eac3::demux;
using Bytes = std::vector<std::uint8_t>;
using dekophony::Status;
constexpr std::size_t kFrameSamples = DEKOPHONY_FRAME_SAMPLES;
constexpr std::size_t kChunk = 64u * 1024u;

bool fail(std::string* error, const std::string& detail) {
    if (error) *error = detail;
    return false;
}

class InputFile {
public:
    InputFile() = default;
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    ~InputFile() { close(); }
    bool open(const std::string& path) {
        handle_ = CreateFileW(joc_path::to_wide_extended(path).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        return handle_ != INVALID_HANDLE_VALUE;
    }
    std::size_t read(void* destination, std::size_t bytes) {
        if (handle_ == INVALID_HANDLE_VALUE) return 0;
        DWORD got = 0;
        if (ReadFile(handle_, destination, static_cast<DWORD>(bytes), &got, nullptr) == FALSE) {
            return 0;
        }
        return got;
    }
    bool seek(std::uint64_t offset) {
        if (handle_ == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER value{};
        value.QuadPart = static_cast<LONGLONG>(offset);
        return SetFilePointerEx(handle_, value, nullptr, FILE_BEGIN) != FALSE;
    }
    std::uint64_t size() const {
        LARGE_INTEGER value{};
        if (handle_ == INVALID_HANDLE_VALUE || GetFileSizeEx(handle_, &value) == FALSE) return 0;
        return static_cast<std::uint64_t>(value.QuadPart);
    }
    void close() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

// read_at keeps Unicode and extended-length paths in the same Win32 reader.
// Cancellation is checked even while the demuxer is walking container headers.
Status demux_track(InputFile& file, std::uint64_t id, const AbortCheck& check,
                   demux::Report& report, const demux::Sink& sink) {
    if (!id) return Status::fail(DEKOPHONY_ERR_INPUT_FORMAT, "demux", "missing container track ID");
    demux::Options options;
    options.track = id;
    return demux::read_at(file.size(), [&](std::uint64_t offset, std::span<std::uint8_t> dest) {
        if ((check && !check()) || !file.seek(offset)) return std::size_t{};
        return file.read(dest.data(), dest.size());
    }, options, report, sink);
}

Status cancelled() {
    return Status::fail(DEKOPHONY_ERR_CANCELLED, "demux", "read cancelled");
}

// Dekophony delivers packets via a synchronous callback. Keep a bounded window
// so the player can pause or stop without reading the whole track. Only the
// worker touches the file until it is joined. It never calls into mpv.
class ContainerReader {
public:
    ContainerReader(InputFile& file, std::uint64_t id)
        : worker_([this, &file, id](std::stop_token stop) {
            try {
                demux::Report report;
                const auto status = demux_track(file, id, [&] { return !stop.stop_requested(); }, report,
                    [&](demux::Packet&& packet) {
                        std::span<const std::uint8_t> data(packet.payload);
                        while (!data.empty()) {
                            std::unique_lock lock(mutex_);
                            if (!changed_.wait(lock, stop, [&] { return ready_.size() < kChunk; }) ||
                                stop.stop_requested()) return cancelled();
                            const auto n = std::min(data.size(), kChunk - ready_.size());
                            ready_.insert(ready_.end(), data.begin(), data.begin() + n);
                            data = data.subspan(n);
                            lock.unlock();
                            changed_.notify_all();
                        }
                        return Status::success();
                    });
                std::lock_guard lock(mutex_);
                if (!status.ok()) error_ = "E-AC-3 demux: " + status.message();
                done_ = true;
            } catch (...) {
                std::lock_guard lock(mutex_);
                failed_ = done_ = true;
            }
            changed_.notify_all();
        }) {}

    bool read(Bytes& chunk, std::string* error, const AbortCheck& check) {
        std::unique_lock lock(mutex_);
        while (ready_.empty() && !done_) {
            if (check && !check()) return fail(error, "container read cancelled");
            changed_.wait_for(lock, std::chrono::milliseconds(25));
        }
        if (failed_) return fail(error, "native container reader failed");
        if (!error_.empty()) return fail(error, error_);
        chunk.clear();
        chunk.swap(ready_);
        lock.unlock();
        changed_.notify_all();
        return true;
    }

private:
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Bytes ready_;
    bool done_ = false;
    bool failed_ = false;
    std::string error_;
    // Destroyed first. request_stop wakes a producer blocked on a full window.
    std::jthread worker_;
};

}  // namespace

FileProbe probe_file(const std::string& core_path, const std::string& path,
                     std::size_t max_scan_bytes,
                     std::uint64_t start_offset) {
    FileProbe probe;
    InputFile file;
    if (!file.open(path)) {
        probe.detail = "cannot open";
        return probe;
    }
    const std::uint64_t size = file.size();
    if (start_offset >= size) {
        probe.detail = "file too small to be E-AC-3";
        return probe;
    }
    if (start_offset != 0 && !file.seek(start_offset)) {
        probe.detail = "cannot skip the leading tag area";
        return probe;
    }
    const std::uint64_t stream_bytes = size - start_offset;

    // Count small streams exactly and estimate larger ones from a prefix.
    const std::uint64_t kFullWalkLimit = 16u * 1024u * 1024u;
    const std::size_t window =
        (max_scan_bytes != 0) ? max_scan_bytes : 256u * 1024u;
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(
        (stream_bytes < kFullWalkLimit && stream_bytes > 0) ? stream_bytes : window));
    const std::size_t got = file.read(buffer.data(), buffer.size());
    if (got < 8) {
        probe.detail = "file too small to be E-AC-3";
        return probe;
    }

    if (!joc_eac3_frame_header_at(buffer.data(), got, 0, nullptr)) {
        probe.detail = "not a bare E-AC-3 stream";
        return probe;
    }
    probe.joc_config = probe_config(core_path, buffer.data(), got, &probe.detail);
    if (probe.joc_config < 0) return probe;

    // The renderer pairs one audio frame with exactly 1536 bed samples, so the
    // stream length is counted in audio frames: a 7-channel program interleaves an
    // independent and a dependent substream, and one audio frame is two syncframes.
    const bool whole_file = (buffer.size() == stream_bytes);
    std::size_t offset = 0;
    std::size_t first_audio_frame = 0;
    bool same_audio_frame_size = true;
    std::uint64_t seen = 0;
    while (true) {
        const std::size_t bytes =
            joc_eac3_audio_frame_bytes(buffer.data(), got, offset, whole_file);
        if (bytes == 0 || offset + bytes > got) break;
        if (seen == 0) {
            first_audio_frame = bytes;
        } else if (bytes != first_audio_frame) {
            same_audio_frame_size = false;
        }
        offset += bytes;
        ++seen;
    }

    std::uint64_t frames = 0;
    if (whole_file) {
        frames = seen;
        probe.detail = "frame count walked over the whole file";
    } else if (seen != 0 && same_audio_frame_size) {
        frames = stream_bytes / first_audio_frame;
        probe.detail = "frame count extrapolated from a constant frame size";
    } else if (offset != 0) {
        // Variable frame size: count in the window and scale by the byte ratio.
        frames = static_cast<std::uint64_t>(
            (static_cast<double>(stream_bytes) / static_cast<double>(offset)) *
            static_cast<double>(seen));
        probe.detail = "frame count estimated from a variable frame size";
    }

    probe.frames = frames;
    probe.duration_seconds =
        static_cast<double>(frames) * static_cast<double>(kFrameSamples) / 48000.0;
    return probe;
}

FileProbe probe_container(const std::string& core_path, const std::string& path,
                          std::uint64_t track_id, bool matroska) {
    FileProbe probe;
    InputFile file;
    if (!file.open(path)) {
        probe.detail = "cannot open container";
        return probe;
    }
    // Short Matroska tracks can be counted exactly. For all other inputs
    // stop as soon as the first eight syncframes fit in the probe window.
    const bool count = matroska && file.size() <= (16u << 20);
    Bytes prefix;
    demux::Report report;
    const auto status = demux_track(file, track_id, {}, report, [&](demux::Packet&& packet) {
        const auto n = std::min(kChunk - prefix.size(), packet.payload.size());
        prefix.insert(prefix.end(), packet.payload.begin(), packet.payload.begin() + n);
        return !count && prefix.size() == kChunk ? cancelled() : Status::success();
    });
    if (!status.ok() && status.code() != DEKOPHONY_ERR_CANCELLED) {
        probe.detail = status.message();
        return probe;
    }
    probe.joc_config = probe_config(core_path, prefix.data(), prefix.size(), &probe.detail);
    if (count && probe.joc_config >= 0 && report.sample_rate) {
        probe.frames = report.audio_frames;
        probe.duration_seconds = static_cast<double>(report.samples) / report.sample_rate;
    }
    return probe;
}

struct Eac3Input::Impl {
    InputFile file;
    std::unique_ptr<ContainerReader> container;
    std::unique_ptr<joc_bed, decltype(&joc_bed_destroy)> decoder{nullptr, joc_bed_destroy};
    std::uint64_t track_id = 0;
    int config = -1;
    bool dialnorm = false;
    std::uint64_t limit = 0;
    std::uint64_t pushed = 0;
    std::vector<std::uint64_t> offsets;
    std::uint64_t position = 0;
    Bytes buffer, chunk;
    std::size_t offset = 0;
    bool eof = false;
    bool finished = false;

    // Demux packet boundaries need not match audio frame boundaries. Keep
    // the partial group across reads, including any dependent syncframes.
    bool group(std::span<const std::uint8_t>& frame, std::string* error, const AbortCheck& check) {
        frame = {};
        for (;;) {
            if (check && !check()) return fail(error, "E-AC-3 read cancelled");
            const auto size = joc_eac3_audio_frame_bytes(buffer.data(), buffer.size(), offset, eof);
            if (size) {
                frame = {buffer.data() + offset, size};
                offset += size;
                ++position;
                if (!container && position == offsets.size())
                    offsets.push_back(offsets.back() + size);
                return true;
            }
            if (eof) return true;
            if (buffer.size() - offset > kChunk) return fail(error, "invalid E-AC-3 audio frame");
            buffer.erase(buffer.begin(), buffer.begin() + offset);
            offset = 0;
            if (container) {
                if (!container->read(chunk, error, check)) return false;
            } else {
                chunk.resize(kChunk);
                chunk.resize(file.read(chunk.data(), chunk.size()));
            }
            eof = chunk.empty();
            buffer.insert(buffer.end(), chunk.begin(), chunk.end());
        }
    }

    bool restart(std::uint64_t frame, std::string* error, const AbortCheck& check) {
        container.reset();
        buffer.clear();
        offset = 0;
        eof = finished = false;
        pushed = 0;
        decoder.reset(joc_bed_create(config, dialnorm));
        if (!decoder) return fail(error, "cannot create native E-AC-3 decoder");
        if (track_id) {
            // Discard complete groups before pre-roll. An MP4 edit list must
            // never trim the PCM independently from the compressed metadata.
            position = 0;
            try {
                container = std::make_unique<ContainerReader>(file, track_id);
            } catch (const std::system_error& e) {
                return fail(error, e.what());
            }
        } else {
            position = std::min<std::uint64_t>(frame, offsets.size() - 1);
            if (!file.seek(offsets[static_cast<std::size_t>(position)]))
                return fail(error, "cannot seek E-AC-3 file");
        }
        while (position < frame) {
            std::span<const std::uint8_t> discard;
            if (!group(discard, error, check)) return false;
            if (discard.empty()) break;
        }
        return true;
    }
};

Eac3Input::Eac3Input() = default;
Eac3Input::~Eac3Input() = default;

bool Eac3Input::open(const std::string& path, const Settings& settings, std::string* error) {
    auto input = std::make_unique<Impl>();
    if (!input->file.open(path)) return fail(error, "cannot open the input file");
    input->track_id = settings.track_id;
    input->config = settings.joc_config;
    input->dialnorm = settings.dialnorm;
    input->limit = settings.input_frame_limit;
    input->offsets.push_back(settings.stream_start_bytes);
    if (!input->restart(0, error, {})) return false;
    impl_ = std::move(input);
    joc_log::line("core: joc_dmx_config_idx=%d, native E-AC-3, track ID=%llu",
                  settings.joc_config, static_cast<unsigned long long>(settings.track_id));
    if (settings.dialnorm) joc_log::line("bed: Dialnorm target -31 dBFS");
    return true;
}

bool Eac3Input::seek(std::uint64_t frame, std::string* error, const AbortCheck& check) {
    return impl_->restart(frame, error, check);
}

bool Eac3Input::next(joc_bed_frame& frame, std::string* error, const AbortCheck& check) {
    frame = {};
    auto* bed = impl_->decoder.get();
    for (;;) {
        const int result = joc_bed_next(bed, &frame);
        if (result < 0) return fail(error, joc_bed_error(bed));
        if (result || impl_->finished) return true;
        std::span<const std::uint8_t> bytes;
        if ((!impl_->limit || impl_->pushed < impl_->limit) &&
            !impl_->group(bytes, error, check)) return false;
        if (!joc_bed_push(bed, bytes.data(), bytes.size())) return fail(error, joc_bed_error(bed));
        if (bytes.empty()) impl_->finished = true;
        else ++impl_->pushed;
    }
}

void Eac3Input::close() { impl_.reset(); }

}  // namespace joc_decode
