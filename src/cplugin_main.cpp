// mpv C plugin: E-AC-3 JOC, AC-4 A-JOC and optional AC-4 IMS playback.
//
// mpv decodes the file's video and its E-AC-3 bed normally; this plugin adds a
// second audio track that carries the object-audio rendering.  The rendering
// itself is the same kernel, the same engine and the same settings as the
// upstream frontends, so the delivered samples match them bit for bit.
//
// The track is served over a loopback HTTP range endpoint backed by the
// renderer. Use a WAV header when possible and a 64-bit channel mask with
// mpv's libavformat PCM demuxer for top middle and wide speakers.

#include <winsock2.h>
#include <windows.h>

// Every mpv_* call goes through the host's exported symbol table: a cplugin
// must not link against libmpv.
#ifndef MPV_CPLUGIN_DYNAMIC_SYM
#define MPV_CPLUGIN_DYNAMIC_SYM
#endif
#include <mpv/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>

#include "container_scan.h"
#include "joc_decode.h"
#include "log.h"
#include "win_path.h"
#include "plugin/audio_source.h"
#include "plugin/config.h"
#include "plugin/http_server.h"
#include "plugin/wav.h"

namespace {

constexpr const char* kResource = "/joc.wav";
constexpr const char* kRawResource = "/joc.pcm";

std::string plugin_directory() { return joc_decode::component_directory(); }

bool file_exists(const std::string& path) {
    std::wstring wide;
    const int needed = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (needed <= 1) return false;
    wide.resize(static_cast<std::size_t>(needed));
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), needed);
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// The default HRTF lives next to the plugin, or one level up when the plugin
// sits in <mpv>\scripts and the data in <mpv> itself.
std::string default_hrtf_file() {
    const char* name = "binaural.personalized_headphone";
    const std::string directory = plugin_directory();
    const std::string candidates[] = {directory + "\\HRTF\\" + name,
                                      directory + "\\..\\HRTF\\" + name};
    for (const std::string& candidate : candidates) {
        if (file_exists(candidate)) return candidate;
    }
    return {};
}

// Sent as a node array rather than a command string: an error message carries
// backslashes and non-ASCII text, which the command parser would mangle.
void osd(mpv_handle* mpv, const std::string& text) {
    mpv_node values[3];
    values[0].format = MPV_FORMAT_STRING;
    values[0].u.string = const_cast<char*>("show-text");
    values[1].format = MPV_FORMAT_STRING;
    values[1].u.string = const_cast<char*>(text.c_str());
    values[2].format = MPV_FORMAT_STRING;
    values[2].u.string = const_cast<char*>("3000");
    mpv_node_list list{};
    list.num = 3;
    list.values = values;
    mpv_node command{};
    command.format = MPV_FORMAT_NODE_ARRAY;
    command.u.list = &list;
    mpv_command_node(mpv, &command, nullptr);
}

// Byte offset of the first syncframe.  A bare stream may start with an ID3v2
// tag, which the renderer refuses to parse as audio.
std::uint64_t leading_tag_bytes(const std::string& path) {
    FILE* file = _wfopen(joc_path::to_wide_extended(path).c_str(), L"rb");
    if (file == nullptr) return 0;
    unsigned char header[10] = {};
    const std::size_t got = std::fread(header, 1, sizeof(header), file);
    std::fclose(file);
    if (got != sizeof(header) || std::memcmp(header, "ID3", 3) != 0) return 0;
    auto synchsafe = [](unsigned char a, unsigned char b, unsigned char c, unsigned char d) {
        return (static_cast<std::uint64_t>(a & 0x7F) << 21) |
               (static_cast<std::uint64_t>(b & 0x7F) << 14) |
               (static_cast<std::uint64_t>(c & 0x7F) << 7) |
               static_cast<std::uint64_t>(d & 0x7F);
    };
    const std::uint64_t size = synchsafe(header[6], header[7], header[8], header[9]);
    // The footer flag (0x10) adds another 10 bytes after the tag body.
    const std::uint64_t footer = (header[5] & 0x10) != 0 ? 10u : 0u;
    return 10u + size + footer;
}

// An empty header denotes the raw PCM transport for extended layouts.
struct Stream {
    std::shared_ptr<joc_mpv::Source> source;
    std::string header;
    std::string output_label;
    std::string codec_label;
    bool bare_ajoc = false;

    std::string format_channels() const {
        return output_label + " " + std::to_string(source->channels()) + "ch";
    }

    std::size_t write_bytes = 65536;
    bool verbose = false;
    // Only the newest request may read from the renderer: a request that mpv
    // replaces (a seek closes the old stream and opens a new one) has to stop
    // instead of pulling the renderer back to its own position.
    std::atomic<unsigned> generation{0};
};

// Streams the requested part of the file until the client closes the
// connection or the audio ends.  mpv seeks by reopening the URL with a new
// Range, which becomes a renderer seek.
void serve_request(const std::shared_ptr<Stream>& stream, const joc_mpv::HttpRequest& request,
                   joc_mpv::HttpResponse* response) {
    if (request.method != "GET") {
        response->status = 400;
        return;
    }
    const bool raw = stream->header.empty();
    if (request.target != (raw ? kRawResource : kResource)) {
        response->status = 404;
        return;
    }
    const std::uint64_t header_size = stream->header.size();
    const std::uint64_t total = header_size + stream->source->data_bytes();
    const std::uint64_t start = request.has_range ? request.range_start : 0;
    if (start >= total) {
        response->status = 416;
        response->headers = "Content-Range: bytes */" + std::to_string(total) + "\r\n";
        return;
    }
    const std::uint64_t last = request.has_range && request.has_range_end
        ? std::min<std::uint64_t>(request.range_end, total - 1) : total - 1;
    if (last < start) {
        response->status = 416;
        response->headers = "Content-Range: bytes */" + std::to_string(total) + "\r\n";
        return;
    }
    response->status = request.has_range ? 206 : 200;
    response->headers = raw ? "Content-Type: application/octet-stream\r\n" : "Content-Type: audio/wav\r\n";
    response->headers += "Accept-Ranges: bytes\r\n";
    if (request.has_range) {
        response->headers += "Content-Range: bytes " + std::to_string(start) + "-" +
                             std::to_string(last) + "/" + std::to_string(total) + "\r\n";
    }
    if (stream->verbose) {
        joc_log::line("http: %s %s from %llu of %llu", request.method.c_str(),
                      request.target.c_str(), static_cast<unsigned long long>(start),
                      static_cast<unsigned long long>(total));
    }
    const unsigned generation = stream->generation.fetch_add(1) + 1;
    response->stream = [stream, start, last, header_size, generation](
                           joc_mpv::ResponseWriter& writer) {
        std::vector<std::uint8_t> buffer(stream->write_bytes);
        std::uint64_t offset = start;
        // The WAV header is one chunk of its own: from the first data byte on,
        // every offset is a whole number of frames, so the renderer never has to
        // reposition just because a write did not end on a frame boundary.
        if (offset < header_size) {
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(header_size - offset, last + 1 - offset));
            if (!writer.write(stream->header.data() + offset, take)) return;
            offset += take;
        }
        auto cancelled = [&] { return stream->generation.load() != generation; };
        while (offset <= last) {
            if (cancelled()) break;
            std::size_t want = static_cast<std::size_t>(
                std::min<std::uint64_t>(buffer.size(), last + 1 - offset));
            if (want == 0) break;
            std::string error;
            const std::size_t got =
                stream->source->read(offset - header_size, buffer.data(), want, &error, cancelled);
            if (cancelled()) break;
            if (got == 0) {
                if (stream->verbose) {
                    joc_log::line("http: stream ended at %llu: %s",
                                  static_cast<unsigned long long>(offset), error.c_str());
                }
                break;
            }
            if (!writer.write(buffer.data(), got)) break;
            offset += got;
        }
    };
}

// Keep demuxer overrides only while mpv opens the PCM stream. audio-add is
// synchronous. A bare A-JOC input instead spans on_load to on_preloaded.
class PcmOptions {
    struct Saved {
        const char* name;
        mpv_node value{};
    };
    mpv_handle* mpv_;
    std::vector<Saved> saved_;

    int set(const char* name, const char* value) {
        Saved entry{name};
        int result = mpv_get_property(mpv_, name, MPV_FORMAT_NODE, &entry.value);
        if (result < 0) return result;
        saved_.push_back(entry);
        return mpv_set_property_string(mpv_, name, value);
    }

public:
    explicit PcmOptions(mpv_handle* mpv) : mpv_(mpv) {}
    PcmOptions(const PcmOptions&) = delete;
    PcmOptions& operator=(const PcmOptions&) = delete;

    ~PcmOptions() {
        for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
            int result = mpv_set_property(mpv_, it->name, MPV_FORMAT_NODE, &it->value);
            if (result < 0)
                joc_log::line("attach: cannot restore %s: %s", it->name, mpv_error_string(result));
            mpv_free_node_contents(&it->value);
        }
    }

    int apply(const Stream& stream, bool main_input) {
        const bool wave = !stream.header.empty();
        if (wave && !stream.source->is_ajoc()) return 0;
        // WAV packet timestamps spaced 1/32 s apart are exactly representable.
        // This avoids one-sample truncation at common seek and trim boundaries.
        const std::string params = wave
            ? "max_size=" + std::to_string((48000u / 32) * stream.source->bytes_per_frame())
            : "sample_rate=48000,ch_layout=" + std::to_string(stream.source->channel_mask());
        int result = set("options/demuxer-lavf-o", params.c_str());
        if (result < 0) return result;
        if (!wave) {
            result = set("options/demuxer-lavf-format",
                         stream.source->bits_per_sample() == 24 ? "s24le" : "f32le");
            if (result < 0) return result;
            result = set(main_input ? "options/demuxer" : "options/audio-demuxer", "lavf");
            if (result < 0) return result;
            if (stream.source->is_ajoc()) {
                // Raw PCM is sample-addressable. mpv's packet-aligned PCM
                // seek workaround can leave the clip point one sample early.
                result = set("options/demuxer-lavf-hacks", "no");
                if (result < 0) return result;
            }
        }
        if (stream.source->is_ajoc()) {
            // The format is known. Probing megabytes of rendered audio can take
            // seconds with Rosella. Keep long seeks off the main filter graph.
            result = set("options/demuxer-lavf-probe-info", "no");
            if (result < 0) return result;
            // This option is live, unlike the format parameters above. Treat
            // loopback like a local file for the rest of playback. Resuming a
            // short cached fragment can underrun while seeking to the next gap.
            if (char* cache = mpv_get_property_string(mpv_, "options/demuxer-seekable-cache")) {
                if (std::strcmp(cache, "auto") == 0)
                    mpv_set_property_string(mpv_, "file-local-options/demuxer-seekable-cache", "no");
                mpv_free(cache);
            }
            int queue = mpv_set_property_string(mpv_, "file-local-options/ad-queue-enable", "yes");
            if (queue < 0) joc_log::line("attach: cannot enable audio queue: %s", mpv_error_string(queue));
        }
        return 0;
    }
};

int add_audio(mpv_handle* mpv, const Stream& stream, const char* url, const char* title) {
    // audio-add select can leave aid pointing at this external track on
    // the next file. Back up the current selection in mpv's file scope.
    if (char* aid = mpv_get_property_string(mpv, "options/aid")) {
        const int result = mpv_set_property_string(mpv, "file-local-options/aid", aid);
        mpv_free(aid);
        if (result < 0) joc_log::line("attach: cannot scope aid: %s", mpv_error_string(result));
    }
    PcmOptions options(mpv);
    const int result = options.apply(stream, false);
    if (result < 0) return result;
    const char* arguments[] = {"audio-add", url, "select", title, nullptr};
    return mpv_command(mpv, arguments);
}

struct Plugin {
    mpv_handle* mpv = nullptr;
    joc_mpv::Config config;
    std::unique_ptr<joc_mpv::HttpServer> server;
    std::shared_ptr<Stream> stream;
    std::unique_ptr<PcmOptions> opening_pcm;
    std::string current_path;   // the file a stream was prepared for
    std::string url;
    // The last file a probe answered for, so a rejected input is not probed a
    // second time at file-loaded.
    std::string probed_path;
    bool probed_joc = false;
    bool attach_attempted = false;
    std::string config_dir;
    // The file's own audio is muted (when the configuration asks for it) from
    // the first sample until the rendered track takes over, so the opening of a
    // JOC file is never the plain bed.  The player's own mute state is restored.
    bool muted_by_us = false;
    bool saved_mute = false;

    void stop_stream() {
        opening_pcm.reset();
        if (stream) stream->generation.fetch_add(1);
        if (server) server->stop();
        if (stream && stream->source) stream->source->close();
        stream.reset();
        server.reset();
        current_path.clear();
        url.clear();
    }

    bool muted_state() {
        int flag = 0;
        if (mpv_get_property(mpv, "mute", MPV_FORMAT_FLAG, &flag) < 0) return false;
        return flag != 0;
    }

    void set_muted(bool muted) {
        int flag = muted ? 1 : 0;
        mpv_set_property(mpv, "mute", MPV_FORMAT_FLAG, &flag);
    }

    void suppress_bed() {
        if (!config.mute_until_ready || muted_by_us) return;
        saved_mute = muted_state();
        if (saved_mute) return;  // the player is already silent; nothing to restore
        set_muted(true);
        muted_by_us = true;
    }

    void restore_bed() {
        if (!muted_by_us) return;
        set_muted(saved_mute);
        muted_by_us = false;
    }

    // Only inputs that can carry E-AC-3 JOC are worth silencing before the
    // probe answers; anything else would lose its first moments to a mute.
    static bool candidate(const std::string& path) {
        const std::size_t dot = path.find_last_of('.');
        if (dot == std::string::npos) return false;
        std::string extension = path.substr(dot + 1);
        for (char& ch : extension) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        static const char* const kExtensions[] = {"eac3", "ec3", "ac3", "mp4", "m4a", "m4b",
                                                  "mov",  "mkv", "mka", "webm", "wav", "flac",
                                                  "mp3",  "aac", "ogg", "opus", "wma", "aif",
                                                  "aiff", "thd", "mlp", "truehd", "dts", "dtshd",
                                                  "dtsma", "wv", "ape", "tta", "mpc", "au", "snd",
                                                  "caf", "ac4"};
        for (const char* known : kExtensions) {
            if (extension == known) return true;
        }
        return false;
    }

    static bool pcm_extension(const std::string& path) {
        const std::size_t dot = path.find_last_of('.');
        if (dot == std::string::npos) return false;
        std::string extension = path.substr(dot + 1);
        for (char& ch : extension) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        static const char* const kExtensions[] = {"wav", "flac", "mp3", "aac", "ogg",
                                                  "opus", "wma", "aif", "aiff", "ac3", "dts",
                                                  "dtshd", "dtsma", "wv", "ape", "tta", "mpc",
                                                  "au", "snd", "caf", "thd", "mlp", "truehd"};
        for (const char* known : kExtensions) {
            if (extension == known) return true;
        }
        return false;
    }

    bool probe(const std::string& path, joc_decode::Settings* settings, double* duration,
               bool* bare_ac4) {
        const std::uint64_t tag_bytes = leading_tag_bytes(path);
        const joc_decode::FileProbe bare = joc_decode::probe_file(config.core_dll, path, 0, tag_bytes);
        if (bare.joc_config >= 0) {
            settings->joc_config = bare.joc_config;
            settings->stream_start_bytes = tag_bytes;
            *duration = bare.duration_seconds;
            joc_log::line("probe: %s is a JOC stream (%llu frames, %.3f s)", path.c_str(),
                          static_cast<unsigned long long>(bare.frames), *duration);
            return true;
        }
        const joc_container::Result container = joc_container::scan(path);
        if (container.ac4 && !container.eac3) {
            settings->ac4 = true;
            *bare_ac4 = container.kind == joc_container::Kind::kNone;
            joc_log::line("probe: %s carries AC-4 (%s)", path.c_str(), container.detail.c_str());
            return true;
        }
        if (container.kind == joc_container::Kind::kNone || !container.eac3) {
            if (config.pcm && (pcm_extension(path) || container.kind != joc_container::Kind::kNone)) {
                settings->pcm_takeover = true;
                *duration = container.duration_seconds;
                joc_log::line("probe: %s is an ordinary PCM/TrueHD source (ffmpeg takeover)",
                              path.c_str());
                return true;
            }
            joc_log::line("probe: %s is not an E-AC-3 JOC input (%s)", path.c_str(),
                          container.detail.c_str());
            return false;
        }
        const auto track = joc_decode::probe_container(
            config.core_dll, path, container.track_id, container.kind == joc_container::Kind::kMatroska);
        if (track.joc_config < 0) {
            joc_log::line("probe: container %s track %u is not JOC (%s)", path.c_str(),
                          container.audio_index, track.detail.c_str());
            return false;
        }
        settings->track_id = container.track_id;
        settings->joc_config = track.joc_config;
        *duration = track.duration_seconds > 0 ? track.duration_seconds : container.duration_seconds;
        joc_log::line("probe: %s carries JOC in audio track %u (%.3f s)", path.c_str(),
                      container.audio_index, *duration);
        return true;
    }

    // Starts the renderer and its endpoint for a file, without touching the
    // player yet: at start-file the entry is not loaded, so audio-add could only
    // be applied to the previous one.  Returns true when a stream is ready.
    bool prepare(const std::string& path) {
        stop_stream();
        probed_path = path;
        probed_joc = false;
        attach_attempted = false;
        if (!config.enabled) return false;

        joc_decode::Settings settings;
        settings.output = (config.output == 0) ? joc_decode::Output::kBinaural
                                               : joc_decode::Output::kSpeaker;
        settings.speaker_layout = config.layout;
        settings.rosella_filterbank =
            static_cast<std::uint32_t>(config.rosella_filterbank);
        settings.hrtf_file = config.hrtf_file;
        settings.binaural_mode = static_cast<std::uint32_t>(config.binaural_mode);
        settings.force_ajoc_mode = config.force_ajoc_mode;
        settings.dialnorm = config.dialnorm;
        settings.gain_db = config.gain_db;
        settings.tail_seconds = config.tail_seconds;
        settings.force_int24 = config.force_int24;
        settings.ims_bands = config.ims_bands;
        settings.object_delay_samples = config.object_delay_samples;
        settings.native_threads = config.native_threads;
        settings.core_path = config.core_dll;
        settings.pipeline_delay_samples = joc_decode::kJocSeekPipelineDelaySamples;
        settings.seek_preroll_frames = joc_decode::kJocSeekPrerollFrames;

        double duration = 0.0;
        bool bare_ac4 = false;
        if (!probe(path, &settings, &duration, &bare_ac4)) return false;

        // The cplugin's PCM renderer always produces binaural stereo.
        if (settings.pcm_takeover) {
            settings.output = joc_decode::Output::kBinaural;
            settings.ffmpeg_path = config.ffmpeg;
        }
        if (settings.hrtf_file.empty() && settings.output == joc_decode::Output::kBinaural) {
            settings.hrtf_file = default_hrtf_file();
        }

        if (settings.ac4 && settings.output == joc_decode::Output::kBinaural &&
            settings.hrtf_file.empty()) {
            settings.output = joc_decode::Output::kSpeaker;
            joc_log::line("AC-4: no HRTF found, using speaker output or IMS stereo");
        }
        // Both AC-4 decoders count presentation samples, including MP4 edits.
        if (!(duration > 0.0) && !settings.ac4) {
            double from_player = 0.0;
            if (mpv_get_property(mpv, "duration", MPV_FORMAT_DOUBLE, &from_player) >= 0) {
                duration = from_player;
            }
        }
        if (!(duration > 0.0) && !settings.pcm_takeover && !settings.ac4) {
            joc_log::line("start: no duration for %s, leaving the input to mpv", path.c_str());
            osd(mpv, "JOC: unknown duration, plugin skipped");
            return false;
        }
        settings.length_seconds = duration;

        auto source = std::make_shared<joc_mpv::Source>();
        std::string error;
        if (!source->open(path, settings, duration, config.attach, &error)) {
            joc_log::line("start: renderer failed for %s: %s", path.c_str(), error.c_str());
            osd(mpv, (settings.ac4 ? "AC-4: " : "JOC: ") + error);
            return false;
        }

        auto created = std::make_shared<Stream>();
        created->source = source;
        created->bare_ajoc = bare_ac4 && source->is_ajoc();
        const bool ims = settings.ac4 && !source->is_ajoc();
        created->codec_label = source->is_ajoc() ? "AC-4 A-JOC" : ims ? "AC-4 IMS" : "JOC";
        created->output_label = settings.output == joc_decode::Output::kBinaural
                                    ? "binaural" : ims ? "stereo" : settings.speaker_layout;
        const auto mask = source->channel_mask();
        if (mask <= 0x3ffff || !config.attach) {
            // WAVE defines speaker positions only up to TOP_BACK_RIGHT.
            const auto wave_mask = mask <= 0x3ffff ? static_cast<std::uint32_t>(mask) : 0u;
            created->header = joc_mpv::wav_header(
                source->channels(), source->bits_per_sample(), wave_mask, source->data_bytes());
        }
        const double per_write = config.chunk_seconds * 48000.0 *
                                 static_cast<double>(source->bytes_per_frame());
        created->write_bytes = static_cast<std::size_t>(
            std::min(4.0 * 1024.0 * 1024.0, std::max(16.0 * 1024.0, per_write)));
        // Deliver one AC-4 block promptly even for large Rosella scenes.
        if (source->is_ajoc())
            created->write_bytes = std::min<std::size_t>(created->write_bytes,
                                                         2048u * source->bytes_per_frame());
        created->verbose = config.verbose;

        auto http = std::make_unique<joc_mpv::HttpServer>();
        unsigned short port = 0;
        const std::shared_ptr<Stream> captured = created;
        if (!http->start(
                [captured](const joc_mpv::HttpRequest& request, joc_mpv::HttpResponse* response) {
                    serve_request(captured, request, response);
                },
                &port, &error)) {
            joc_log::line("start: %s", error.c_str());
            osd(mpv, created->codec_label + ": " + error);
            source->close();
            return false;
        }

        stream = created;
        server = std::move(http);
        current_path = path;
        url = "http://127.0.0.1:" + std::to_string(port) +
              (stream->header.empty() ? kRawResource : kResource);
        probed_joc = true;
        joc_log::line("prepare: %s -> %s (%s, %s)", path.c_str(), url.c_str(),
                      stream->format_channels().c_str(),
                      settings.pcm_takeover ? config.ffmpeg.c_str() :
                      source->is_ajoc() ? "native AC-4 A-JOC" : ims ? "native AC-4 IMS" : "native E-AC-3");
        return true;
    }

    // Some stock demuxers cannot seek a bare AC-4 stream or report its
    // duration. With no other tracks to preserve, use our seekable PCM as
    // the main input. Leave the playlist path and resume identity intact.
    void open_bare_ajoc() {
        if (!config.attach || !stream->bare_ajoc || attach_attempted) return;
        auto options = std::make_unique<PcmOptions>(mpv);
        int result = options->apply(*stream, true);
        if (result >= 0)
            result = mpv_set_property_string(mpv, "stream-open-filename", url.c_str());
        if (result < 0) {
            joc_log::line("AC-4 A-JOC: cannot open PCM directly: %s", mpv_error_string(result));
            return; // Fall back to audio-add at on_preloaded.
        }
        opening_pcm = std::move(options);
        attach_attempted = true;
        restore_bed();
        joc_log::line("attach: AC-4 A-JOC as main input (%s)", stream->format_channels().c_str());
    }

    // Adds the prepared stream as a selected audio track and lets the player's
    // own audio come back.
    void attach() {
        if (!stream || current_path.empty() || attach_attempted) return;
        attach_attempted = true;
        if (!config.attach) {
            joc_log::line("attach: disabled (joc-attach=no); serving %s", url.c_str());
            restore_bed();
            return;
        }
        const std::string title = stream->codec_label + " " + stream->output_label;
        const int result = add_audio(mpv, *stream, url.c_str(), title.c_str());
        if (result < 0) {
            joc_log::line("attach: audio-add failed: %s", mpv_error_string(result));
            osd(mpv, stream->codec_label + ": audio-add failed: " + mpv_error_string(result));
            stop_stream();
            restore_bed();
            return;
        }
        restore_bed();
        const std::string summary =
            stream->codec_label + ": " + stream->format_channels() +
            (config.force_int24 ? " int24" : " float32");
        joc_log::line("attach: %s (%s)", current_path.c_str(), summary.c_str());
        osd(mpv, summary);
    }
};

std::string read_string_property(mpv_handle* mpv, const char* name) {
    char* value = mpv_get_property_string(mpv, name);
    if (value == nullptr) return {};
    std::string text(value);
    mpv_free(value);
    return text;
}

std::wstring to_wide(const std::string& text) {
    if (text.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (needed <= 1) return {};
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), needed);
    wide.resize(static_cast<std::size_t>(needed - 1));
    return wide;
}

// Diagnostics must not land in the directory mpv scans for scripts: every file
// there is offered to the script loader.  The player's config directory is the
// natural place; one level above the plugin is the fallback.
void configure_log_directory(mpv_handle* mpv, const joc_mpv::Config& config) {
    std::string path = config.log_path;
    if (path.empty()) {
        std::string directory = read_string_property(mpv, "options/config-dir");
        if (directory.empty()) directory = plugin_directory() + "\\..";
        path = directory + "\\joc_decoder.log";
    }
    const std::wstring wide = to_wide(path);
    if (!wide.empty()) SetEnvironmentVariableW(L"JOC_LOG", wide.c_str());
}

void configure_output(mpv_handle* mpv, const joc_mpv::Config& config) {
    if (config.wasapi == "yes") {
        const int result = mpv_set_property_string(mpv, "ao", "wasapi");
        joc_log::line("output: ao=wasapi -> %s", result < 0 ? mpv_error_string(result) : "ok");
    }
    if (config.exclusive) {
        const int result = mpv_set_property_string(mpv, "audio-exclusive", "yes");
        joc_log::line("output: audio-exclusive=yes -> %s",
                      result < 0 ? mpv_error_string(result) : "ok");
    }
}

}  // namespace

extern "C" __declspec(dllexport) int mpv_open_cplugin(mpv_handle* handle) {
    Plugin plugin;
    plugin.mpv = handle;
    std::string warnings;
    const std::string script_opts = read_string_property(handle, "options/script-opts");
    plugin.config = joc_mpv::parse_config(script_opts, &warnings);
    plugin.config_dir = read_string_property(handle, "options/config-dir");
    configure_log_directory(handle, plugin.config);
    if (!warnings.empty()) joc_log::line("config: %s", warnings.c_str());

    joc_log::line("plugin: joc_mpv loaded (libmpv %lu, dir %s)",
                  static_cast<unsigned long>(mpv_client_api_version()),
                  plugin_directory().c_str());
    configure_output(handle, plugin.config);
    // START_FILE runs concurrently with demuxer startup. Queue a barrier on the
    // same client so short non-JOC files cannot finish while the probe has
    // their original track muted. At on_preloaded the demuxer is available
    // and mpv still honors audio-add selection before choosing default tracks.
    if (plugin.config.enabled &&
        mpv_hook_add(handle, 0, "on_preloaded", 50) < 0)
        joc_log::line("plugin: cannot synchronize the startup probe");
    if (plugin.config.enabled && plugin.config.attach &&
        mpv_hook_add(handle, 1, "on_load", 50) < 0)
        joc_log::line("plugin: cannot intercept bare A-JOC inputs");

    for (;;) {
        mpv_event* event = mpv_wait_event(handle, -1);
        if (event == nullptr) continue;
        switch (event->event_id) {
            case MPV_EVENT_HOOK:
                if (event->reply_userdata == 1) {
                    if (plugin.stream && plugin.current_path == read_string_property(handle, "path"))
                        plugin.open_bare_ajoc();
                } else {
                    plugin.opening_pcm.reset();
                    if (plugin.stream && (plugin.config.mute_until_ready || plugin.stream->source->is_ac4()) &&
                        plugin.current_path == read_string_property(handle, "path"))
                        plugin.attach();
                }
                mpv_hook_continue(handle, static_cast<mpv_event_hook*>(event->data)->id);
                break;
            case MPV_EVENT_START_FILE: {
                // The renderer starts here, while mpv is still opening the file,
                // and the file's own audio is silenced first so the opening
                // moments are not the plain bed.
                plugin.restore_bed();
                const std::string path = read_string_property(handle, "path");
                if (path.empty() || path.find("://") != std::string::npos) break;
                if (plugin.config.enabled && Plugin::candidate(path)) plugin.suppress_bed();
                if (!plugin.prepare(path)) plugin.restore_bed();
                break;
            }
            case MPV_EVENT_FILE_LOADED: {
                const std::string path = read_string_property(handle, "path");
                if (path.empty() || path.find("://") != std::string::npos) break;
                if (plugin.current_path != path) {
                    // No start-file notification (a reload, for instance), or a
                    // file the probe rejected there.
                    if (plugin.probed_path == path && (!plugin.probed_joc || plugin.attach_attempted)) {
                        plugin.restore_bed();
                        break;
                    }
                    if (!plugin.prepare(path)) {
                        plugin.restore_bed();
                        break;
                    }
                }
                plugin.attach();
                break;
            }
            case MPV_EVENT_END_FILE:
                plugin.stop_stream();
                plugin.restore_bed();
                break;
            case MPV_EVENT_SHUTDOWN:
                plugin.stop_stream();
                plugin.restore_bed();
                joc_log::line("plugin: shutting down");
                return 0;
            default:
                break;
        }
    }
}
