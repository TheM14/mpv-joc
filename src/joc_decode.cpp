#include "joc_decode.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <vector>

// The renderer is the shared dekophony_core library (dekophony_core.dll), resolved at run
// time by load_api(); the headers are the ones its build exports.
#include <dekophony_core.h>
#include <dekophony_stream.h>

#include "audio/decode/joc_eac3.h"
#include "eac3_input.h"
#include "log.h"
#include "win_path.h"

namespace joc_decode {

std::string component_directory();

namespace {

constexpr std::size_t kFrameSamples = DEKOPHONY_FRAME_SAMPLES;

// ---------------------------------------------------------------------------
// Use the public declarations even for symbols loaded at run time.
struct CoreApi {
    CoreApi() = default;
    CoreApi(const CoreApi&) = delete;
    CoreApi& operator=(const CoreApi&) = delete;
    ~CoreApi() { if (module) FreeLibrary(module); }

    HMODULE module = nullptr;
    decltype(&dekophony_stream_create) create = nullptr;
    decltype(&dekophony_stream_push) push = nullptr;
    decltype(&dekophony_stream_pull) pull = nullptr;
    decltype(&dekophony_stream_flush) flush = nullptr;
    decltype(&dekophony_stream_reset) reset = nullptr;
    decltype(&dekophony_stream_status) status = nullptr;
    decltype(&dekophony_stream_destroy) destroy = nullptr;
    decltype(&dekophony_abi_version) abi_version = nullptr;
    decltype(&dekophony_version_string) version_string = nullptr;
    decltype(&dekophony_error_name) error_name = nullptr;
    decltype(&dekophony_last_error_detail) last_error_detail = nullptr;
    decltype(&dekophony_parse_eac3_frame) parse_eac3_frame = nullptr;
};

bool file_exists(const std::string& path) {
    const std::wstring wide = joc_path::to_wide_extended(path);
    if (wide.empty()) return false;
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// The model and the runtime are separate. An explicit runtime path is binding.
bool load_api(const std::string& explicit_path, CoreApi* api, std::string* error) {
    const std::string directory = component_directory();
    std::vector<std::string> candidates;
    if (!explicit_path.empty()) {
        candidates.push_back(explicit_path);
    } else if (!directory.empty()) {
        candidates.push_back(directory + "\\dekophony_core.dll");
        candidates.push_back(directory + "\\..\\dekophony_core.dll");
    }
    if (api->module) {
        FreeLibrary(api->module);
        api->module = nullptr;
    }
    HMODULE module = nullptr;
    for (const auto& path : candidates) {
        const auto wide = joc_path::to_wide_extended(path);
        module = LoadLibraryExW(wide.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module) break;
    }
    if (module == nullptr) {
        if (error != nullptr) {
            *error = "cannot load dekophony_core.dll; put it next to joc_mpv.dll or set joc-core";
        }
        return false;
    }

    api->module = module;
    auto symbol = [module](const char* name) { return GetProcAddress(module, name); };
    api->create = reinterpret_cast<decltype(api->create)>(symbol("dekophony_stream_create"));
    api->push = reinterpret_cast<decltype(api->push)>(symbol("dekophony_stream_push"));
    api->pull = reinterpret_cast<decltype(api->pull)>(symbol("dekophony_stream_pull"));
    api->flush = reinterpret_cast<decltype(api->flush)>(symbol("dekophony_stream_flush"));
    api->reset = reinterpret_cast<decltype(api->reset)>(symbol("dekophony_stream_reset"));
    api->status = reinterpret_cast<decltype(api->status)>(symbol("dekophony_stream_status"));
    api->destroy = reinterpret_cast<decltype(api->destroy)>(symbol("dekophony_stream_destroy"));
    api->abi_version = reinterpret_cast<decltype(api->abi_version)>(symbol("dekophony_abi_version"));
    api->version_string = reinterpret_cast<decltype(api->version_string)>(symbol("dekophony_version_string"));
    api->error_name = reinterpret_cast<decltype(api->error_name)>(symbol("dekophony_error_name"));
    api->last_error_detail = reinterpret_cast<decltype(api->last_error_detail)>(symbol("dekophony_last_error_detail"));
    api->parse_eac3_frame = reinterpret_cast<decltype(api->parse_eac3_frame)>(symbol("dekophony_parse_eac3_frame"));
    if (!api->create || !api->push || !api->pull ||
        !api->flush || !api->reset || !api->status ||
        !api->destroy || !api->abi_version || !api->version_string ||
        !api->error_name || !api->last_error_detail || !api->parse_eac3_frame) {
        if (error != nullptr) *error = "dekophony_core.dll does not export the streaming API";
        return false;
    }
    if (api->abi_version() != DEKOPHONY_ABI_VERSION) {
        if (error != nullptr) *error = "dekophony_core.dll has an unexpected ABI";
        return false;
    }
    return true;
}

const char* error_text(const CoreApi& api, dekophony_error code) {
    if (api.error_name != nullptr) {
        const char* name = api.error_name(code);
        if (name != nullptr) return name;
    }
    return "unknown core error";
}

// The core keeps a structured detail for the last failing call ("eac3: chanmap
// declares [Lts,Rts] but joc_dmx_config_idx=2 expects [Vhl,Vhr]").  The plugin
// reports the variant rather than only its error code, so a stream the renderer
// deliberately refuses says why.
std::string error_with_detail(const CoreApi& api, dekophony_error code) {
    std::string text = error_text(api, code);
    if (api.last_error_detail != nullptr) {
        const char* detail = api.last_error_detail();
        if (detail != nullptr && *detail != '\0') {
            text += ": ";
            text += detail;
        }
    }
    return text;
}

// FFmpeg is used only for ordinary PCM takeover.
// Limit inheritance to this child's standard handles so FFmpeg
// cannot keep a loopback socket alive.
bool spawn_ffmpeg(std::wstring& command, HANDLE input, HANDLE output, HANDLE log,
                  PROCESS_INFORMATION* process) {
    if (input == INVALID_HANDLE_VALUE || output == INVALID_HANDLE_VALUE) return false;
    if (log == INVALID_HANDLE_VALUE) log = input;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input;
    startup.StartupInfo.hStdOutput = output;
    startup.StartupInfo.hStdError = log;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::uint8_t> storage(size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) return false;
    HANDLE handles[] = {input, output, log};
    const auto count = log == output || log == input ? 2u : 3u;
    const bool started =
        UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                  handles, count * sizeof(HANDLE), nullptr, nullptr) &&
        CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                       &startup.StartupInfo, process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    return started;
}

// The layouts the core accepts, with their channel counts.  The counts have to
// stay in step with the core's table.
struct LayoutEntry {
    const char* name;
    unsigned channels;
};

const LayoutEntry kLayouts[] = {
    {"2.0", 2},
    {"3.1", 4},
    {"4.0", 4},
    {"5.1", 6},
    {"7.1", 8},
    {"5.1.2", 8},
    {"5.1.4", 10},
    {"7.1.2", 10},
    {"7.1.4", 12},
    {"9.1.4", 14},
    {"9.1.6", 16},
};

// Source sample a time offset names, rounded the way the core rounds a position
// (pfc::rint64, i.e. llrint: to nearest, ties to even).
std::int64_t sample_of_seconds(double seconds) {
    if (!(seconds > 0.0)) return 0;  // also catches NaN
    const double value = seconds * 48000.0;
    if (value >= 9.0e18) return 9223372036854775807LL;
    return static_cast<std::int64_t>(std::llrint(value));
}

}  // namespace

unsigned speaker_channels(const std::string& layout) {
    for (const LayoutEntry& entry : kLayouts) {
        if (layout == entry.name) return entry.channels;
    }
    return 0;
}

namespace {

// The core's conversion, reproduced: packed signed 24-bit output.
// (min)() is written that way because the test tools compile this file without
// NOMINMAX, and windows.h's min macro would otherwise swallow the call.
std::int32_t to_int32(const float value) {
    if (!std::isfinite(value)) {
        return (std::numeric_limits<std::int32_t>::min)();
    }
    return static_cast<std::int32_t>(value);
}

}  // namespace

Int24Block pack_int24(const float* interleaved, std::size_t count, std::uint8_t* out) {
    Int24Block block;
    for (std::size_t i = 0; i < count; ++i) {
        float value = interleaved[i];
        if (value > 1.0f) {
            value = 1.0f;
            ++block.clipped;
        } else if (value < -1.0f) {
            value = -1.0f;
            ++block.clipped;
        }
        const std::int32_t scaled = to_int32(value * 8388607.0f);
        const std::uint32_t bits = static_cast<std::uint32_t>(scaled);
        out[i * 3 + 0] = static_cast<std::uint8_t>(bits & 0xFFu);
        out[i * 3 + 1] = static_cast<std::uint8_t>((bits >> 8) & 0xFFu);
        out[i * 3 + 2] = static_cast<std::uint8_t>((bits >> 16) & 0xFFu);
        // What the host will read back is the sign-extended low 24 bits.
        std::int32_t written = static_cast<std::int32_t>(bits & 0xFFFFFFu);
        if ((written & 0x800000) != 0) written -= 0x1000000;
        const std::int32_t magnitude = (written < 0) ? -written : written;
        if (magnitude > block.peak) block.peak = magnitude;
    }
    return block;
}

std::string component_directory() {
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&component_directory), &self) == FALSE) {
        return {};
    }
    wchar_t path[4096] = {};
    const DWORD length = GetModuleFileNameW(self, path, 4096);
    if (length == 0) return {};
    const std::wstring text(path, length);
    const std::wstring::size_type slash = text.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    const std::wstring directory = text.substr(0, slash);
    const int needed = WideCharToMultiByte(CP_UTF8, 0, directory.c_str(),
                                           static_cast<int>(directory.size()), nullptr, 0,
                                           nullptr, nullptr);
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, directory.c_str(), static_cast<int>(directory.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::string resolve_hrtf_file(const Settings& settings) {
    if (!settings.hrtf_file.empty()) return settings.hrtf_file;
    const std::string directory = component_directory();
    if (directory.empty()) return {};
    // Same convention as the reference CLI next to its executable:
    // <base>\HRTF\binaural.personalized_headphone.
    const char* name = "binaural.personalized_headphone";
    return directory + "\\HRTF\\" + name;
}

int probe_config(const std::string& core_path, const std::uint8_t* bytes,
                 std::size_t size, std::string* detail) {
    CoreApi api;
    if (!load_api(core_path, &api, detail)) return -1;
    const int config = joc_eac3_config(bytes, size, api.parse_eac3_frame);
    if (detail) *detail = config < 0 ? "no JOC metadata" : "JOC metadata found";
    return config;
}

struct Engine::Impl {
    CoreApi api;
    dekophony_stream* stream = nullptr;
    Eac3Input input;
    Settings settings;
    unsigned channels = 0;
    AbortCheck abort_check;
    std::uint64_t end_sample = 0;
    std::uint64_t start_sample = 0;
    std::uint64_t delivered = 0;
    std::uint64_t seek_skip = 0;
    bool at_end = false;
    bool flushed = false;

    void reset_feed_state() {
        start_sample = delivered = seek_skip = 0;
        at_end = flushed = false;
    }

    bool feed(std::string* error) {
        joc_bed_frame frame{};
        if (!input.next(frame, error, abort_check)) return false;
        if (!frame.bytes) {
            const auto result = api.flush(stream);
            if (result != DEKOPHONY_OK) {
                if (error) *error = "flush failed: " + error_with_detail(api, result);
                return false;
            }
            flushed = true;
            return true;
        }
        if (frame.warning) joc_log::line("core: E-AC-3: %s", frame.warning);
        dekophony_stream_buffer compressed{};
        compressed.struct_size = sizeof(compressed);
        compressed.struct_version = DEKOPHONY_ABI_VERSION;
        compressed.kind = DEKOPHONY_STREAM_IN_EAC3;
        compressed.bytes = frame.bytes;
        compressed.byte_count = static_cast<std::uint32_t>(frame.size);
        std::uint32_t consumed = 0;
        auto result = api.push(stream, &compressed, nullptr, &consumed);
        if (result != DEKOPHONY_OK || consumed != compressed.byte_count) {
            if (error) *error = "E-AC-3 push failed: " + error_with_detail(api, result);
            return false;
        }
        dekophony_stream_buffer pcm{};
        pcm.struct_size = sizeof(pcm);
        pcm.struct_version = DEKOPHONY_ABI_VERSION;
        pcm.kind = DEKOPHONY_STREAM_IN_CORE_PCM;
        pcm.channels = frame.channels;
        pcm.sample_rate = 48000;
        pcm.sample_count = kFrameSamples;
        pcm.pcm = frame.pcm;
        consumed = 0;
        result = api.push(stream, &pcm, &consumed, nullptr);
        if (result != DEKOPHONY_OK || consumed != pcm.sample_count) {
            if (error) *error = "core PCM push failed: " + error_with_detail(api, result);
            return false;
        }
        return true;
    }
};

Engine::Engine() : impl_(new Impl()) {}

Engine::~Engine() {
    stop();
    delete impl_;
}

unsigned Engine::channels() const { return impl_->channels; }

void Engine::set_abort_check(std::function<bool()> check) { impl_->abort_check = std::move(check); }

void Engine::set_length(double seconds) { impl_->end_sample = sample_of_seconds(seconds); }

void Engine::stop() {
    Impl& impl = *impl_;
    if (impl.stream != nullptr && impl.api.destroy != nullptr) {
        impl.api.destroy(impl.stream);
        impl.stream = nullptr;
    }
    impl.input.close();
    impl.reset_feed_state();
}

bool Engine::start(const std::string& input_path, const Settings& settings, std::string* error) {
    Impl& impl = *impl_;
    // initialize() may be called more than once on the same instance, and each call
    // has the renderer and its inputs start from scratch.
    stop();
    impl.settings = settings;
    impl.end_sample = sample_of_seconds(settings.length_seconds);

    if (!load_api(settings.core_path, &impl.api, error)) return false;
    const std::uint32_t abi = impl.api.abi_version();
    const char* version = impl.api.version_string != nullptr ? impl.api.version_string() : "?";
    joc_log::line("core: in-process renderer %s (abi %u), component built against abi %u",
                    version, abi, static_cast<unsigned>(DEKOPHONY_ABI_VERSION));
    if (abi != DEKOPHONY_ABI_VERSION) {
        joc_log::line("core: ABI mismatch; refusing to continue");
        if (error != nullptr) *error = "the bundled renderer ABI does not match the component";
        return false;
    }

    if (!impl.input.open(input_path, settings, error)) return false;

    dekophony_stream_config config{};
    config.struct_size = sizeof(config);
    config.struct_version = DEKOPHONY_ABI_VERSION;
    config.input = DEKOPHONY_STREAM_IN_EAC3;
    config.output = (settings.output == Output::kBinaural) ? DEKOPHONY_STREAM_OUT_BINAURAL
                                                           : DEKOPHONY_STREAM_OUT_SPEAKER;
    config.speaker_layout_name = settings.speaker_layout.c_str();
    config.speaker_metadata_offset = 0;
    config.binaural_mode = settings.binaural_mode;
    config.rosella_filterbank = settings.rosella_filterbank;
    // Only binaural output reads an HRTF at all: a speaker layout must not be
    // blocked by a missing HRTF file, and must not have to name one.
    std::string hrtf_in_use;
    if (settings.output == Output::kBinaural) {
        hrtf_in_use = resolve_hrtf_file(settings);
        const std::string& hrtf_file = hrtf_in_use;
        if (hrtf_file.empty()) {
            if (error != nullptr) {
                *error = "双耳渲染需要 HRTF 文件，但组件目录无法确定；请在设置页里显式指定路径";
            }
            return false;
        }
        if (!file_exists(hrtf_file)) {
            if (error != nullptr) {
                *error = std::string("找不到 HRTF 文件：") + hrtf_file +
                         (settings.hrtf_file.empty() ? "（默认位置，可在设置页里指定其它路径）"
                                                     : "");
            }
            return false;
        }
        config.personalized_headphone_path = hrtf_file.c_str();
    }
    config.binaural_tail_seconds = settings.tail_seconds;
    config.reserved_binaural_flags = DEKOPHONY_STREAM_F_EXPLICIT_TAIL;
    config.object_delay_samples = settings.object_delay_samples;
    config.gain_db = settings.gain_db;
    config.native_threads = settings.native_threads;

    const dekophony_error created = impl.api.create(&config, &impl.stream);
    if (created != DEKOPHONY_OK) {
        if (error != nullptr) {
            *error = std::string("cannot create the render stream: ") +
                     error_with_detail(impl.api, created);
        }
        return false;
    }
    dekophony_stream_status_info status{};
    status.struct_size = sizeof(status);
    status.struct_version = DEKOPHONY_ABI_VERSION;
    if (impl.api.status(impl.stream, &status) == DEKOPHONY_OK && status.output_channels != 0u) {
        impl.channels = status.output_channels;
    } else {
        impl.channels = (settings.output == Output::kBinaural)
                            ? 2u
                            : speaker_channels(settings.speaker_layout);
    }
    joc_log::line("core: stream created, %u output channel(s), layout=%s, hrtf=%s", impl.channels,
                    settings.speaker_layout.c_str(),
                    hrtf_in_use.empty() ? "(none)" : hrtf_in_use.c_str());
    if (settings.output == Output::kBinaural) {
        joc_log::line("core: rosella filterbank=%s",
                      settings.rosella_filterbank == 2u ? "captured" : "public");
    }

    return true;
}

bool Engine::seek(double seconds, double total_seconds, std::string* error) {
    Impl& impl = *impl_;
    if (impl.stream == nullptr || impl.api.reset == nullptr) {
        if (error != nullptr) *error = "the renderer is not running";
        return false;
    }

    // Warm the decoder and renderer from the same complete audio frame.
    // Discard pre-roll after rendering to land on the requested sample.
    const std::int64_t target = sample_of_seconds(seconds);
    std::int64_t wanted = target - static_cast<std::int64_t>(impl.settings.pipeline_delay_samples);
    if (wanted < 0) wanted = 0;
    const std::uint64_t target_frame = static_cast<std::uint64_t>(wanted) / kFrameSamples;
    const std::uint64_t preroll = impl.settings.seek_preroll_frames;
    const std::uint64_t frame = (target_frame > preroll) ? (target_frame - preroll) : 0;
    const std::uint64_t first_sample = frame * kFrameSamples;
    const std::uint64_t skip = static_cast<std::uint64_t>(wanted) - first_sample;

    impl.reset_feed_state();
    impl.at_end = total_seconds > 0.0 && seconds >= total_seconds;
    if (!impl.at_end) {
        if (!impl.input.seek(frame, error, impl.abort_check)) return false;
        impl.seek_skip = skip;
        impl.start_sample = static_cast<std::uint64_t>(wanted);
    }

    // dekophony_stream_reset keeps the renderer and its HRTF field: it drops the whole
    // timeline, gain ramps, room tail and filter-bank history, which is exactly
    // what a restart at another position needs.
    const dekophony_error reset = impl.api.reset(impl.stream);
    if (reset != DEKOPHONY_OK) {
        if (error != nullptr) {
            *error = std::string("cannot reset the render stream: ") +
                     error_with_detail(impl.api, reset);
        }
        return false;
    }
    joc_log::line("engine: seek %.6f s -> source sample %lld, frames %llu.. from sample %llu, "
                  "drop %llu sample(s)%s",
                  seconds, static_cast<long long>(target),
                  static_cast<unsigned long long>(frame),
                  static_cast<unsigned long long>(first_sample),
                  static_cast<unsigned long long>(impl.seek_skip),
                  impl.at_end ? " (at end)" : "");
    return true;
}

std::size_t Engine::read(float* destination, std::size_t frames, std::string* error) {
    Impl& impl = *impl_;
    if (impl.stream == nullptr || frames == 0) return 0;
    // A seek at or past the end of the file succeeds and leaves the next read to
    // report end of stream.
    if (impl.at_end) return 0;
    for (;;) {
        if (impl.abort_check && !impl.abort_check()) {
            if (error) *error = "E-AC-3 playback cancelled";
            return 0;
        }
        // Take whatever the renderer has.
        dekophony_stream_buffer output{};
        output.struct_size = sizeof(output);
        output.struct_version = DEKOPHONY_ABI_VERSION;
        output.kind = (impl.settings.output == Output::kBinaural) ? DEKOPHONY_STREAM_OUT_BINAURAL
                                                                  : DEKOPHONY_STREAM_OUT_SPEAKER;
        output.channels = impl.channels;
        output.sample_rate = 48000;
        output.sample_count = static_cast<std::uint32_t>(frames);
        output.out_pcm = destination;
        std::uint32_t produced = 0;
        const dekophony_error pulled = impl.api.pull(impl.stream, &output, &produced);
        if (pulled != DEKOPHONY_OK) {
            if (error != nullptr) {
                *error = std::string("pull failed: ") + error_with_detail(impl.api, pulled);
            }
            return 0;
        }
        if (produced != 0u) {
            std::size_t count = produced;
            if (impl.seek_skip != 0) {
                // The renderer had to be fed from before the seek target, so the
                // samples it produces for that part are dropped before anything
                // reaches the caller: the first sample handed over is the target.
                const std::size_t drop = (impl.seek_skip < count)
                                             ? static_cast<std::size_t>(impl.seek_skip)
                                             : count;
                impl.seek_skip -= drop;
                count -= drop;
                if (count != 0) {
                    std::memmove(destination, destination + drop * impl.channels,
                                 count * impl.channels * sizeof(float));
                }
                if (count == 0) continue;  // the whole pull was pre-roll
            }
            // The renderer's binaural room tail is not part of the file: the stream
            // ends where the file ends, not later.
            if (impl.end_sample != 0) {
                const std::uint64_t from = impl.start_sample + impl.delivered;
                if (from >= impl.end_sample) return 0;
                const std::uint64_t left = impl.end_sample - from;
                if (left < count) count = static_cast<std::size_t>(left);
            }
            impl.delivered += count;
            return count;
        }
        if (impl.flushed) return 0;
        if (!impl.feed(error)) return 0;
        if (impl.flushed) {
            dekophony_stream_status_info status{};
            status.struct_size = sizeof(status);
            status.struct_version = DEKOPHONY_ABI_VERSION;
            if (impl.api.status(impl.stream, &status) == DEKOPHONY_OK) {
                joc_log::line("core: exhausted, frames_in=%llu frames_out=%llu samples_out=%llu",
                              static_cast<unsigned long long>(status.frames_in),
                              static_cast<unsigned long long>(status.frames_out),
                              static_cast<unsigned long long>(status.samples_out));
                // Metadata the renderer had to work around; each one is per audio
                // frame and a non-zero count is worth reporting with the rest.
                if (status.missing_joc_frames != 0u || status.objects_clamped_frames != 0u ||
                    status.extra_container_frames != 0u ||
                    status.chanmap_pair_mismatch_frames != 0u ||
                    status.bed_mask_mismatch_frames != 0u) {
                    joc_log::line(
                        "core: metadata workarounds: missing_joc_frames=%llu "
                        "objects_clamped_frames=%llu extra_container_frames=%llu "
                        "chanmap_pair_mismatch_frames=%llu bed_mask_mismatch_frames=%llu",
                        static_cast<unsigned long long>(status.missing_joc_frames),
                        static_cast<unsigned long long>(status.objects_clamped_frames),
                        static_cast<unsigned long long>(status.extra_container_frames),
                        static_cast<unsigned long long>(status.chanmap_pair_mismatch_frames),
                        static_cast<unsigned long long>(status.bed_mask_mismatch_frames));
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// PcmEngine: ordinary PCM takeover.  ffmpeg decodes once to 48 kHz float32;
// the kernel's PCM_LAYOUT input maps the channels and renders binaural.
// ---------------------------------------------------------------------------
struct PcmEngine::Impl {
    CoreApi api;
    dekophony_stream* stream = nullptr;
    std::FILE* file = nullptr;
    std::string temp_path;
    int channels = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t total_frames = 0;
    std::uint64_t frames_read = 0;
    std::uint64_t emitted_frames = 0;
    double length = 0.0;
    bool eof = false;
    bool flushed = false;
    std::vector<float> feed;

    ~Impl() { stop(); }

    void stop() {
        if (stream != nullptr) {
            api.destroy(stream);
            stream = nullptr;
        }
        if (file != nullptr) {
            std::fclose(file);
            file = nullptr;
        }
        if (!temp_path.empty()) {
            DeleteFileW(joc_path::to_wide_extended(temp_path).c_str());
            DeleteFileW(joc_path::to_wide_extended(temp_path + ".log").c_str());
            temp_path.clear();
        }
        feed.clear();
        channels = 0;
        data_offset = 0;
        total_frames = 0;
        frames_read = 0;
        emitted_frames = 0;
        length = 0.0;
        eof = false;
        flushed = false;
    }
};

PcmEngine::PcmEngine() : impl_(new Impl()) {}
PcmEngine::~PcmEngine() = default;

unsigned PcmEngine::channels() const { return impl_->stream != nullptr ? 2u : 0u; }
double PcmEngine::length_seconds() const { return impl_->length; }

namespace {

std::uint16_t pcm_u16(const unsigned char* data) {
    return static_cast<std::uint16_t>(data[0] | (data[1] << 8));
}
std::uint32_t pcm_u32(const unsigned char* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}
std::uint64_t pcm_file_size(std::FILE* file) {
    const long long current = _ftelli64(file);
    _fseeki64(file, 0, SEEK_END);
    const long long end = _ftelli64(file);
    _fseeki64(file, current, SEEK_SET);
    return end < 0 ? 0 : static_cast<std::uint64_t>(end);
}

}  // namespace

bool PcmEngine::start(const std::string& input_path, const Settings& settings,
                      std::string* error) {
    impl_->stop();
    if (!load_api(settings.core_path, &impl_->api, error)) return false;

    wchar_t directory[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, directory) == 0) {
        if (error != nullptr) *error = "cannot locate the temp directory";
        return false;
    }
    std::wstring temp = directory;
    if (!temp.empty() && temp.back() != L'\\') temp.push_back(L'\\');
    temp += L"mpv_joc_pcm_";
    temp += std::to_wstring(GetCurrentProcessId());
    temp += L"_";
    {
        static std::atomic<std::uint64_t> serial{0};
        temp += std::to_wstring(serial.fetch_add(1, std::memory_order_relaxed));
    }
    temp += L"_";
    temp += std::to_wstring(GetTickCount64());
    temp += L".wav";
    impl_->temp_path = joc_path::to_utf8(temp.c_str());
    DeleteFileW(joc_path::to_wide_extended(impl_->temp_path).c_str());

    std::wstring command = L"\"" + joc_path::to_wide_extended(settings.ffmpeg_path) + L"\"";
    command += L" -hide_banner -loglevel error -nostdin -y -i \"";
    command += joc_path::to_wide_extended(input_path);
    command += L"\" -map 0:a:0 -af \"aresample=resampler=soxr:precision=28:osr=48000\" "
               L"-c:a pcm_f32le \"";
    command += joc_path::to_wide_extended(impl_->temp_path);
    command += L"\"";

    SECURITY_ATTRIBUTES inheritable{};
    inheritable.nLength = sizeof(inheritable);
    inheritable.bInheritHandle = TRUE;
    HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &inheritable, OPEN_EXISTING, 0, nullptr);
    const std::wstring log_path = joc_path::to_wide_extended(impl_->temp_path + ".log");
    HANDLE log = CreateFileW(log_path.c_str(), GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                             CREATE_ALWAYS, 0, nullptr);
    PROCESS_INFORMATION process{};
    const bool created = spawn_ffmpeg(command, null_input, log, log, &process);
    if (null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (created == FALSE) {
        if (error != nullptr) *error = "cannot start ffmpeg";
        return false;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    impl_->file = _wfopen(joc_path::to_wide_extended(impl_->temp_path).c_str(), L"rb");
    if (impl_->file == nullptr) {
        if (error != nullptr) *error = "ffmpeg produced no WAV";
        return false;
    }
    unsigned char riff[12] = {};
    if (std::fread(riff, 1, sizeof(riff), impl_->file) != sizeof(riff) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        if (error != nullptr) *error = "ffmpeg did not produce a RIFF/WAVE file";
        return false;
    }
    bool have_format = false;
    std::uint32_t sample_rate = 0;
    std::uint16_t channels = 0;
    for (;;) {
        unsigned char chunk[8] = {};
        if (std::fread(chunk, 1, sizeof(chunk), impl_->file) != sizeof(chunk)) break;
        const std::uint32_t size = pcm_u32(chunk + 4);
        const std::uint64_t payload = static_cast<std::uint64_t>(_ftelli64(impl_->file));
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16u) {
            unsigned char fmt[40] = {};
            const std::size_t bytes = std::min<std::size_t>(size, sizeof(fmt));
            if (std::fread(fmt, 1, bytes, impl_->file) != bytes) break;
            std::uint16_t format = pcm_u16(fmt);
            channels = pcm_u16(fmt + 2);
            sample_rate = pcm_u32(fmt + 4);
            const std::uint16_t bits = pcm_u16(fmt + 14);
            if (format == 0xFFFEu && bytes >= 40u) format = pcm_u16(fmt + 24);
            if (format != 3u || bits != 32u) {
                if (error != nullptr) *error = "decoded WAV is not 32-bit float";
                return false;
            }
            have_format = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            impl_->data_offset = payload;
            impl_->total_frames = size == 0u || size == 0xFFFFFFFFu
                                      ? (pcm_file_size(impl_->file) - payload) /
                                            (static_cast<std::uint64_t>(channels) * 4u)
                                      : size / (static_cast<std::uint64_t>(channels) * 4u);
        }
        _fseeki64(impl_->file, static_cast<long long>(payload + size + (size & 1u)), SEEK_SET);
    }
    if (!have_format || impl_->data_offset == 0u || sample_rate != 48000u ||
        (channels != 2 && channels != 6 && channels != 8)) {
        if (error != nullptr) *error = "decoded WAV has an unsupported layout";
        return false;
    }
    impl_->channels = channels;
    impl_->length = static_cast<double>(impl_->total_frames) / 48000.0;
    impl_->feed.assign(1536u * static_cast<std::size_t>(channels), 0.0f);
    _fseeki64(impl_->file, static_cast<long long>(impl_->data_offset), SEEK_SET);
    impl_->emitted_frames = 0;

    dekophony_stream_config config{};
    config.struct_size = sizeof(config);
    config.struct_version = DEKOPHONY_ABI_VERSION;
    config.input = DEKOPHONY_STREAM_IN_PCM_LAYOUT;
    config.output = DEKOPHONY_STREAM_OUT_BINAURAL;
    config.pcm_layout = "auto";
    const std::string hrtf = resolve_hrtf_file(settings);
    config.personalized_headphone_path = hrtf.c_str();
    config.binaural_mode = settings.binaural_mode;
    config.binaural_tail_seconds = settings.tail_seconds;
    config.reserved_binaural_flags = DEKOPHONY_STREAM_F_EXPLICIT_TAIL;
    config.object_delay_samples = settings.object_delay_samples;
    config.gain_db = settings.gain_db;
    config.rosella_filterbank = settings.rosella_filterbank;
    const dekophony_error created_stream = impl_->api.create(&config, &impl_->stream);
    if (created_stream != DEKOPHONY_OK) {
        if (error != nullptr) {
            *error = std::string("kernel PCM layout stream failed: ") +
                     impl_->api.error_name(created_stream);
        }
        return false;
    }
    joc_log::line("pcm: started %s (%u ch, %.3f s, binaural)", input_path.c_str(), channels,
                  impl_->length);
    return true;
}

bool PcmEngine::seek(double seconds, double total_seconds, std::string* error) {
    (void)total_seconds;
    if (impl_->stream == nullptr || impl_->file == nullptr) return false;
    if (seconds < 0.0) seconds = 0.0;
    std::uint64_t frame = static_cast<std::uint64_t>(seconds * 48000.0 + 0.5);
    frame = std::min(frame, impl_->total_frames);
    if (impl_->api.reset(impl_->stream) != DEKOPHONY_OK) {
        if (error != nullptr) *error = "kernel PCM reset failed";
        return false;
    }
    _fseeki64(impl_->file,
              static_cast<long long>(impl_->data_offset +
                                     frame * static_cast<std::uint64_t>(impl_->channels) * 4u),
              SEEK_SET);
    impl_->frames_read = frame;
    impl_->emitted_frames = frame;
    impl_->eof = frame >= impl_->total_frames;
    impl_->flushed = false;
    return true;
}

std::size_t PcmEngine::read(float* destination, std::size_t frames, std::string* error) {
    if (impl_->stream == nullptr || destination == nullptr || frames == 0u) return 0;
    if (impl_->emitted_frames >= impl_->total_frames) return 0;
    const std::size_t wanted = static_cast<std::size_t>(
        std::min<std::uint64_t>(frames, impl_->total_frames - impl_->emitted_frames));
    std::size_t written = 0;
    while (written < wanted) {
        dekophony_stream_buffer output{};
        output.struct_size = sizeof(output);
        output.struct_version = DEKOPHONY_ABI_VERSION;
        output.kind = DEKOPHONY_STREAM_OUT_BINAURAL;
        output.out_pcm = destination + written * 2u;
        output.sample_count = static_cast<std::uint32_t>(wanted - written);
        std::uint32_t produced = 0;
        if (impl_->api.pull(impl_->stream, &output, &produced) != DEKOPHONY_OK) {
            if (error != nullptr) *error = "kernel PCM pull failed";
            return written;
        }
        written += produced;
        if (written == wanted) break;
        if (!impl_->eof) {
            std::size_t count = 1536u;
            const std::uint64_t remaining = impl_->total_frames - impl_->frames_read;
            if (remaining < count) count = static_cast<std::size_t>(remaining);
            std::fill(impl_->feed.begin(), impl_->feed.end(), 0.0f);
            if (count != 0u) {
                const std::size_t values = count * impl_->channels;
                if (std::fread(impl_->feed.data(), sizeof(float), values, impl_->file) != values) {
                    if (error) *error = "truncated FFmpeg PCM output";
                    return written;
                }
                dekophony_stream_buffer input{};
                input.struct_size = sizeof(input);
                input.struct_version = DEKOPHONY_ABI_VERSION;
                input.kind = DEKOPHONY_STREAM_IN_PCM_LAYOUT;
                input.channels = static_cast<std::uint32_t>(impl_->channels);
                input.sample_rate = 48000u;
                input.sample_count = static_cast<std::uint32_t>(count);
                input.pcm = impl_->feed.data();
                std::uint32_t consumed = 0;
                std::uint32_t consumed_bytes = 0;
                if (impl_->api.push(impl_->stream, &input, &consumed, &consumed_bytes) != DEKOPHONY_OK ||
                    consumed != input.sample_count) {
                    if (error != nullptr) *error = "kernel PCM push failed";
                    return written;
                }
            }
            impl_->frames_read += count;
            if (impl_->frames_read >= impl_->total_frames || count == 0u) impl_->eof = true;
            continue;
        }
        if (!impl_->flushed) {
            if (impl_->api.flush(impl_->stream) != DEKOPHONY_OK) {
                if (error) *error = "Dekophony PCM flush failed";
                return written;
            }
            impl_->flushed = true;
            continue;
        }
        break;
    }
    impl_->emitted_frames += written;
    return written;
}

void PcmEngine::stop() { impl_->stop(); }

}  // namespace joc_decode
