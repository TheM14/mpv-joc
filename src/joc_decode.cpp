#include "joc_decode.h"

#include <windows.h>

#include <atomic>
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
#include "log.h"
#include "win_path.h"

namespace joc_decode {

std::string component_directory();

namespace {

constexpr std::size_t kEac3Chunk = 96u * 1024u;      // bytes read per push
// The core renders during the push, so a read queues about as much as it is
// about to consume rather than everything it just read.
constexpr std::uint64_t kEac3FramesPerRead = 3u;
// Rendered audio the caller has not taken yet.
constexpr std::size_t kMaxRenderedAheadSamples = 4096u;
constexpr std::size_t kBedFramesChunk = 8192u;       // staging capacity, in frames
// The bed channel count follows joc_dmx_config_idx: the 5.1 configurations
// (0 and 3) decode to 6 channels through `ffmpeg -ac 6`, the 7-channel ones
// (1, 2 and 4) to 8 channels in the decoder's own layout.  See bed_channels.
constexpr std::size_t kDefaultBedChannels = 6;
constexpr std::size_t kMaxBedChannels = 8;
// A read on an anonymous pipe only completes once the whole request is available,
// so each read asks for a slice ffmpeg can always fill, and the pipe buffer is
// sized well above that slice.  Requesting the whole staging buffer deadlocks:
// ffmpeg fills the pipe and blocks, while the reader waits for more than the pipe
// can ever hold.
constexpr std::size_t kBedReadBytes = 48u * 1024u;
constexpr std::size_t kBedPipeBytes = 1u << 20;
constexpr std::size_t kFrameSamples = DEKOPHONY_FRAME_SAMPLES;

// The decoded bed has to stay on the E-AC-3 frame grid that the JOC matrix and the
// OAMD are indexed by.  An mp4/mov edit list trims the decoded audio instead, which
// takes the bed off that grid by however much the list removes -- a Dolby Atmos
// download loses 2432 samples (1.58 frames) -- and every frame's matrix would then be
// applied to audio tens of milliseconds away from it, so a subset of the objects comes
// out attenuated.  The demuxer's own option drops the trim; the option exists only on
// the mov/mp4 demuxer, so it is passed for that family alone.
bool has_mov_timeline(const std::string& path) {
    static const char* const kExtensions[] = {".mp4", ".m4a", ".m4b", ".m4v",
                                              ".mov", ".3gp", ".3g2", ".mj2"};
    std::string lowered = path;
    for (char& character : lowered) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    for (const char* extension : kExtensions) {
        const std::size_t length = std::strlen(extension);
        if (lowered.size() >= length &&
            lowered.compare(lowered.size() - length, length, extension) == 0) {
            return true;
        }
    }
    return false;
}

// True when the JOC configuration declares 7 core channels.
bool seven_channel_config(int config) {
    return config == 1 || config == 2 || config == 4;
}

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

// A dependent syncframe can carry the metadata for a plain independent bed.
// Leave EMDF location, payload parsing and validation to the library.
int scan_config_idx(const CoreApi& api, const std::uint8_t* data, std::size_t size) {
    auto frame = std::make_unique<dekophony_frame_params>();
    std::size_t offset = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const auto bytes = joc_eac3_frame_header_at(data, size, offset, nullptr);
        if (!bytes || bytes > size - offset) break;
        frame->struct_size = sizeof(*frame);
        frame->struct_version = DEKOPHONY_FRAME_PARAMS_VERSION;
        dekophony_emdf_info info{};
        info.struct_size = sizeof(info);
        info.struct_version = DEKOPHONY_EMDF_INFO_VERSION;
        if (api.parse_eac3_frame(data + offset, bytes, frame.get(), &info) == DEKOPHONY_OK) {
            bool oamd = false, joc = false;
            for (std::uint32_t j = 0; j < info.payload_count; ++j) {
                oamd |= info.payloads[j].id == 11;
                joc |= info.payloads[j].id == 14;
            }
            if (oamd && joc) return frame->dmx_config_idx;
        }
        offset += bytes;
    }
    return -1;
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

// ---------------------------------------------------------------------------
// ffmpeg child process producing the 5.1 core PCM on a pipe.
// ---------------------------------------------------------------------------
// Limit inheritance to this child's standard handles. A duplicate of another
// pipe or an HTTP socket can keep a superseded request alive during a seek.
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

class FfmpegPipe {
public:
    ~FfmpegPipe() { stop(); }

    // ffmpeg_path, the input file and whatever should follow "-i <input>" are
    // separate: the 5.1 bed and the E-AC-3 metadata stream of a container file are
    // both ffmpeg output, they only differ in those arguments.  input_arguments come
    // before -i and carry the decoder options the bed needs.
    bool start(const std::string& ffmpeg_path, const std::string& input_path,
               const std::wstring& input_arguments, const std::wstring& output_arguments,
               const char* label, const std::wstring& stderr_path, std::string* error,
               std::size_t pipe_bytes = kBedPipeBytes) {
        SECURITY_ATTRIBUTES attributes{};
        attributes.nLength = sizeof(attributes);
        attributes.bInheritHandle = TRUE;
        HANDLE read_end = nullptr;
        HANDLE write_end = nullptr;
        if (CreatePipe(&read_end, &write_end, &attributes, static_cast<DWORD>(pipe_bytes)) == FALSE) {
            if (error != nullptr) *error = std::string("cannot create the ") + label + " pipe";
            return false;
        }
        // Only the child's end is inheritable.
        SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

        HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        &attributes, OPEN_EXISTING, 0, nullptr);
        HANDLE error_file = CreateFileW(stderr_path.c_str(), GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                                        CREATE_ALWAYS, 0, nullptr);

        std::wstring command = L"\"" + joc_path::to_wide_extended(ffmpeg_path) + L"\"";
        command += L" -hide_banner -loglevel error -nostdin -y ";
        command += input_arguments;  // input options must precede -i
        command += L" -i \"";
        command += joc_path::to_wide_extended(input_path);
        command += L"\" ";
        command += output_arguments;

        PROCESS_INFORMATION process{};
        const bool created = spawn_ffmpeg(command, null_input, write_end, error_file, &process);
        CloseHandle(write_end);
        if (null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
        if (error_file != INVALID_HANDLE_VALUE) CloseHandle(error_file);
        if (created == FALSE) {
            CloseHandle(read_end);
            if (error != nullptr) *error = std::string("cannot start ffmpeg for the ") + label;
            return false;
        }
        CloseHandle(process.hThread);
        pipe_ = read_end;
        process_ = process.hProcess;
        joc_log::line("core %s: ffmpeg started (pid %lu)", label, process.dwProcessId);
        return true;
    }

    // Returns bytes read; 0 means end of stream.
    std::size_t read(void* destination, std::size_t bytes) {
        if (pipe_ == nullptr) return 0;
        DWORD got = 0;
        if (ReadFile(pipe_, destination, static_cast<DWORD>(bytes), &got, nullptr) == FALSE) {
            return 0;
        }
        return got;
    }

    bool stop() {
        bool success = false;
        if (pipe_ != nullptr) {
            CloseHandle(pipe_);
            pipe_ = nullptr;
        }
        if (process_ != nullptr) {
            // ffmpeg is normally gone by now (its stdout was drained); ask it to
            // finish rather than killing it, and only then let go.
            if (WaitForSingleObject(process_, 5000) == WAIT_TIMEOUT) {
                TerminateProcess(process_, 1);
                WaitForSingleObject(process_, 1000);
            } else {
                DWORD code = 0;
                success = GetExitCodeProcess(process_, &code) && code == 0;
            }
            CloseHandle(process_);
            process_ = nullptr;
        }
        return success;
    }

    bool finished() const { return pipe_ == nullptr; }

private:
    HANDLE pipe_ = nullptr;
    HANDLE process_ = nullptr;
};

// ---------------------------------------------------------------------------
// Small file reader (wide paths, no CRT locale involved).
// ---------------------------------------------------------------------------
class InputFile {
public:
    ~InputFile() { close(); }
    bool open(const std::string& path) {
        handle_ = CreateFileW(joc_path::to_wide_extended(path).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        return handle_ != INVALID_HANDLE_VALUE;
    }
    bool is_open() const { return handle_ != INVALID_HANDLE_VALUE; }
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

// Every ffmpeg child writes its diagnostics next to the component rather than into
// whatever working directory the host process happens to have; separate files so
// no child can truncate another's.
std::wstring stderr_path_for(const wchar_t* name) {
    // A host that sets JOC_LOG (the mpv plugin does, to keep diagnostics out of
    // the directory mpv scans for scripts) gets the child logs beside it.
    wchar_t configured[4096] = {};
    const DWORD configured_length =
        GetEnvironmentVariableW(L"JOC_LOG", configured, static_cast<DWORD>(4096));
    if (configured_length > 0 && configured_length < 4096) {
        const std::wstring log_path(configured, configured_length);
        const std::wstring::size_type slash = log_path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) return log_path.substr(0, slash) + L"\\" + name;
    }
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&speaker_channels), &self);
    wchar_t path[4096] = {};
    const DWORD length = GetModuleFileNameW(self, path, 4096);
    if (length == 0) return std::wstring(name);
    const std::wstring text(path, length);
    const std::wstring::size_type slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(name)
                                      : text.substr(0, slash) + L"\\" + name;
}

// The time ffmpeg's -ss takes for a given source sample.  A seek always starts on
// a syncframe boundary, so the sample is exactly representable in microseconds.
std::wstring seek_time(std::uint64_t source_sample) {
    if (source_sample == 0) return {};
    wchar_t text[64] = {};
    std::swprintf(text, 64, L"%.6f", static_cast<double>(source_sample) / 48000.0);
    return text;
}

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

    // A Media Library scan calls this for every file, so the whole stream is
    // walked only when that is cheap; otherwise the first window is enough,
    // because E-AC-3 syncframes in a stream like this are all the same size.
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

    probe.readable = true;
    if (!joc_eac3_frame_header_at(buffer.data(), got, 0, nullptr)) {
        probe.detail = "not a bare E-AC-3 stream";
        return probe;
    }
    CoreApi api;
    if (!load_api(core_path, &api, &probe.detail)) return probe;
    const int config = scan_config_idx(api, buffer.data(), got);
    probe.joc = config >= 0;
    probe.detail = probe.joc ? "JOC metadata found" : "no JOC metadata";
    if (!probe.joc) return probe;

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
    probe.sample_rate = 48000;
    // Core audio channel count: the 5.1 configurations give 6, the 7-channel ones 8.
    probe.channels = static_cast<unsigned>(seven_channel_config(config) ? 8 : 6);
    probe.duration_seconds =
        static_cast<double>(frames) * static_cast<double>(kFrameSamples) / 48000.0;
    return probe;
}

// ---------------------------------------------------------------------------
// JOC verdict for a container file, without rendering anything.
// ---------------------------------------------------------------------------
bool probe_container_joc(const std::string& core_path, const std::string& ffmpeg_path,
                         const std::string& path,
                         unsigned audio_index, bool* joc, std::string* detail,
                         double* matroska_duration) {
    struct Entry {
        std::string path;
        unsigned audio_index = 0;
        std::uint64_t size = 0;
        std::uint64_t modified = 0;
        bool joc = false;
        double duration = 0;
        std::string detail;
    };
    static std::vector<Entry> cache;

    std::uint64_t size = 0;
    std::uint64_t modified = 0;
    {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(joc_path::to_wide_extended(path).c_str(), GetFileExInfoStandard,
                                 &data) != FALSE) {
            size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            modified = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                       data.ftLastWriteTime.dwLowDateTime;
        }
    }
    for (const Entry& entry : cache) {
        if (entry.path == path && entry.audio_index == audio_index && entry.size == size &&
            entry.modified == modified) {
            if (joc != nullptr) *joc = entry.joc;
            if (matroska_duration && entry.duration > 0) *matroska_duration = entry.duration;
            if (detail != nullptr) *detail = entry.detail;
            return true;
        }
    }

    if (ffmpeg_path.empty()) {
        if (detail != nullptr) *detail = "no ffmpeg configured";
        return false;
    }

    FfmpegPipe pipe;
    std::string error;
    std::wstring arguments = L"-map 0:a:";
    arguments += std::to_wstring(audio_index);
    // Matroska segment duration includes other tracks and timestamp offsets.
    // For small files we can count the selected elementary stream in the
    // existing probe. Keep a bounded prefix for large media and MP4.
    const bool count_frames = matroska_duration && size > 0 && size <= (16u << 20);
    if (!count_frames) arguments += L" -t 3";
    arguments += L" -vn -c:a copy -f eac3 -";
    const std::wstring stderr_path = [] {
        wchar_t temp[MAX_PATH + 1] = {};
        const DWORD length = GetTempPathW(MAX_PATH, temp);
        return length == 0 ? std::wstring(L"NUL")
                           : std::wstring(temp) + L"joc_container_probe.log";
    }();
    if (!pipe.start(ffmpeg_path, path, L"", arguments, "probe", stderr_path, &error, 1u << 20)) {
        if (detail != nullptr) *detail = error;
        return false;
    }

    std::vector<std::uint8_t> prefix(count_frames ? static_cast<std::size_t>(size + 1) : 512u * 1024u);
    std::size_t filled = 0;
    while (filled < prefix.size()) {
        const std::size_t got = pipe.read(prefix.data() + filled, prefix.size() - filled);
        if (got == 0) break;
        filled += got;
    }
    const bool complete = pipe.stop() && filled < prefix.size();

    CoreApi api;
    if (!load_api(core_path, &api, detail)) return false;
    if (!joc_eac3_frame_header_at(prefix.data(), filled, 0, nullptr)) {
        if (detail) *detail = "no complete E-AC-3 header from FFmpeg";
        return false;
    }
    const bool carries_joc = scan_config_idx(api, prefix.data(), filled) >= 0;
    const char* verdict = carries_joc ? "JOC metadata found" : "no JOC metadata";

    Entry entry;
    entry.path = path;
    entry.audio_index = audio_index;
    entry.size = size;
    entry.modified = modified;
    entry.joc = carries_joc;
    if (count_frames && complete && carries_joc) {
        std::size_t offset = 0, frames = 0;
        while (offset < filled) {
            const auto bytes = joc_eac3_audio_frame_bytes(prefix.data(), filled, offset, true);
            if (!bytes) break;
            offset += bytes;
            ++frames;
        }
        if (frames && offset == filled) {
            entry.duration = static_cast<double>(frames * kFrameSamples) / 48000.0;
            *matroska_duration = entry.duration;
        }
    }
    entry.detail = verdict;
    if (cache.size() >= 8) cache.erase(cache.begin());
    cache.push_back(entry);

    joc_log::line("container: %s track %u -> %s (%s)", path.c_str(), audio_index,
                  carries_joc ? "JOC" : "not JOC", verdict);
    if (joc != nullptr) *joc = carries_joc;
    if (detail != nullptr) *detail = verdict;
    return true;
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------
struct Engine::Impl {
    CoreApi api;
    dekophony_stream* stream = nullptr;
    InputFile eac3;        // bare E-AC-3 input: read straight from the file
    FfmpegPipe eac3_pipe;  // E-AC-3 inside a container: ffmpeg extracts the stream
    bool eac3_from_pipe = false;
    FfmpegPipe bed;
    Settings settings;
    std::string input_path;

    // The metadata stream comes either from the file itself or from ffmpeg.
    std::size_t read_eac3(void* destination, std::size_t bytes) {
        return eac3_from_pipe ? eac3_pipe.read(destination, bytes)
                              : eac3.read(destination, bytes);
    }

    unsigned channels = 0;
    // Decoded bed channel count, resolved from joc_dmx_config_idx before the bed
    // decoder starts: 6 for configurations 0/3, 8 for 1/2/4.
    std::size_t bed_channels = kDefaultBedChannels;
    std::uint64_t frames_queued = 0;    // audio frames handed to the core
    std::uint64_t bed_frames_pushed = 0;
    bool eac3_eof = false;
    bool bed_eof = false;
    bool flushed = false;
    unsigned trace_count = 0;
    unsigned read_calls = 0;
    std::size_t eac3_carry = 0;   // trailing partial syncframe, for exact counting
    std::uint64_t bed_bytes_read = 0;
    std::vector<std::uint8_t> eac3_buffer;
    std::vector<float> bed_buffer;
    std::size_t bed_staged_bytes = 0;   // bytes staged at the front of bed_buffer
    std::vector<float> pull_buffer;

    // Seek state.  seek_skip counts output frames still to be discarded: a seek
    // restarts the inputs on the syncframe before the target, and the samples the
    // renderer produces for the part already behind the target are dropped here.
    std::uint64_t seek_skip = 0;
    // Delivered-stream accounting: where the stream currently being delivered starts
    // on the source timeline, how much of it has been handed over, and where it has
    // to stop.  end_sample is the file's own end, so a binaural room tail cannot
    // turn into playback time the file does not have.
    std::uint64_t start_sample = 0;
    std::uint64_t delivered = 0;
    std::uint64_t end_sample = 0;   // 0 = no limit
    // Syncframes of a container's metadata stream still to be read and thrown away.
    // ffmpeg's input seek on a copy stream lands on the frame whose timestamp is
    // at or after the target, which is not reliably the frame the bed restarts on,
    // so a container seek re-reads the stream and drops the frames here instead.
    std::uint64_t metadata_skip = 0;
    bool at_end = false;                      // seek landed at or past the end
    std::function<bool()> abort_check;
    // Bare-stream syncframe index: offset of every syncframe within the stream
    // (so index_base has to be added to get a file offset).  Filled by walking the
    // file, and only as far as a seek asks for.
    std::vector<std::uint64_t> frame_offsets;
    std::uint64_t index_base = 0;              // file offset the stream starts at
    std::uint64_t index_file_offset = 0;       // file offset the walk continues from
    std::uint64_t index_stream_offset = 0;     // stream offset the walk continues from
    bool index_complete = false;

    void reset_feed_state() {
        frames_queued = 0;
        bed_frames_pushed = 0;
        eac3_eof = false;
        bed_eof = false;
        flushed = false;
        trace_count = 0;
        read_calls = 0;
        eac3_carry = 0;
        bed_bytes_read = 0;
        bed_staged_bytes = 0;
        seek_skip = 0;
        metadata_skip = 0;
        start_sample = 0;
        delivered = 0;
        at_end = false;
    }

    void stop_inputs() {
        bed.stop();
        eac3_pipe.stop();
        eac3.close();
    }

    void reset_index() {
        frame_offsets.clear();
        index_base = settings.stream_start_bytes;
        index_file_offset = index_base;
        index_stream_offset = 0;
        index_complete = false;
    }

    // Grows the syncframe index until it holds `wanted` entries or the stream ends.
    bool grow_frame_index(std::uint64_t wanted, std::string* error);
    // Points the file at the syncframe `frame`, or reports at_end when the stream
    // has fewer frames than that.
    bool position_bare(std::uint64_t frame, std::string* error);
    bool start_bed(std::uint64_t source_sample, std::string* error);
    bool start_metadata(std::string* error);
    // Resolves bed_channels from the stream's own joc_dmx_config_idx.  For a
    // container this starts the metadata pipe once, reads a prefix and stops it
    // again; for a bare stream it reads a prefix from the file and seeks back.
    bool resolve_bed_channels(std::string* error);
};

bool Engine::Impl::grow_frame_index(std::uint64_t wanted, std::string* error) {
    constexpr std::size_t kWindow = 256u * 1024u;
    std::vector<std::uint8_t> buffer(kWindow);
    while (frame_offsets.size() < wanted && !index_complete) {
        if (abort_check != nullptr && !abort_check()) {
            if (error != nullptr) *error = "the seek was aborted";
            return false;
        }
        if (!eac3.is_open() && !eac3.open(input_path)) {
            if (error != nullptr) *error = "cannot reopen the input file";
            return false;
        }
        const std::uint64_t size = eac3.size();
        if (index_file_offset + 4u > size) {
            index_complete = true;
            break;
        }
        if (!eac3.seek(index_file_offset)) {
            if (error != nullptr) *error = "cannot position the input file";
            return false;
        }
        const std::uint64_t remaining = size - index_file_offset;
        const std::size_t want = static_cast<std::size_t>(
            remaining < kWindow ? remaining : kWindow);
        const std::size_t got = eac3.read(buffer.data(), want);
        if (got < 4u) {
            index_complete = true;
            break;
        }
        // The index holds audio frames, not syncframes: the renderer consumes one
        // bed frame per audio frame, and a 7-channel program makes two syncframes
        // into one audio frame.
        const bool final_window = index_file_offset + got >= size;
        std::size_t consumed = 0;
        while (frame_offsets.size() < wanted) {
            const std::size_t bytes =
                joc_eac3_audio_frame_bytes(buffer.data(), got, consumed, final_window);
            if (bytes == 0 || consumed + bytes > got) break;
            frame_offsets.push_back(index_stream_offset + consumed);
            consumed += bytes;
        }
        if (consumed == 0) {
            // Not even one whole syncframe in a full window: the stream stops here.
            index_complete = true;
            break;
        }
        index_file_offset += consumed;
        index_stream_offset += consumed;
    }
    return true;
}

bool Engine::Impl::position_bare(std::uint64_t frame, std::string* error) {
    if (!grow_frame_index(frame + 1u, error)) return false;
    if (frame >= frame_offsets.size()) {
        // Past the last syncframe: the decoder contract asks for a successful seek
        // that the next read() answers with end of stream.
        at_end = true;
        stop_inputs();
        return true;
    }
    // Position check first: frame_offsets.size() is what bounds the index.
    const std::uint64_t file_offset =
        index_base + frame_offsets[static_cast<std::size_t>(frame)];
    if (!eac3.is_open() && !eac3.open(input_path)) {
        if (error != nullptr) *error = "cannot reopen the input file";
        return false;
    }
    // The renderer rejects a stream that does not begin on a syncword and never
    // resynchronises, so a mispositioned start has to fail loudly here rather than
    // turn into silence at the end of the file.
    std::uint8_t header[8] = {};
    if (!eac3.seek(file_offset) || eac3.read(header, sizeof(header)) < 4u ||
        joc_eac3_frame_header_at(header, sizeof(header), 0, nullptr) == 0) {
        if (error != nullptr) {
            *error = "the syncframe index does not point at a syncframe (offset " +
                     std::to_string(file_offset) + ")";
        }
        return false;
    }
    if (!eac3.seek(file_offset)) {
        if (error != nullptr) *error = "cannot position the input file";
        return false;
    }
    return true;
}

bool Engine::Impl::resolve_bed_channels(std::string* error) {
    bed_channels = kDefaultBedChannels;
    std::vector<std::uint8_t> buffer(1u << 20);
    int config = -1;
    if (eac3_from_pipe) {
        // The metadata stream has to run once to be sniffed; it is stopped again and
        // restarted from the beginning, which costs one extra ffmpeg spawn per track.
        if (!start_metadata(error)) return false;
        // A pipe read can end inside the independent bed, before its dependent
        // syncframe. Eight maximum-size syncframes cover the entire probe.
        std::size_t filled = 0;
        constexpr std::size_t limit = 8 * 4096;
        while (filled < limit && config < 0) {
            const auto got = eac3_pipe.read(buffer.data() + filled, limit - filled);
            if (!got) break;
            filled += got;
            config = scan_config_idx(api, buffer.data(), filled);
        }
        eac3_pipe.stop();
    } else {
        if (!eac3.is_open() && !eac3.open(input_path)) {
            if (error != nullptr) *error = "cannot open the input file";
            return false;
        }
        const std::size_t got = eac3.read(buffer.data(), buffer.size());
        config = scan_config_idx(api, buffer.data(), got);
        // Put the file back where the feed loop expects it.
        if (!eac3.seek(index_base)) {
            if (error != nullptr) *error = "cannot position the input file";
            return false;
        }
    }
    if (config < 0) {
        if (error) *error = "cannot identify the JOC bed configuration";
        return false;
    }
    bed_channels = seven_channel_config(config)
                       ? static_cast<std::size_t>(7u + 1u)
                       : kDefaultBedChannels;
    if (bed_channels > kMaxBedChannels) bed_channels = kMaxBedChannels;
    joc_log::line("core: joc_dmx_config_idx=%d -> %llu bed channel(s)", config,
                  static_cast<unsigned long long>(bed_channels));
    return true;
}

bool Engine::Impl::start_bed(std::uint64_t source_sample, std::string* error) {
    // The core PCM the kernel expects: interleaved float32 at 48 kHz, laid out as
    // L R C LFE Ls Rs for 5.1 and L R C LFE BL BR SL SR for 7.1.
    // -drc_scale 0 -target_level 0: the bed is taken as stored, without the
    // stream's dynrng or target-level metadata being applied by the decoder.
    //
    // -ac is only passed for the 5.1 configurations: `-ac 6` downmixes 5.1.2/7.1
    // into 5.1 and drops the extra pair, and `-ac 8` would remap 5.1.2 into 7.1.
    // The 7-channel configurations take the decoder's own layout instead.
    //
    // -ss is an input option: the demuxer is positioned on the frame boundary and
    // decoding starts there, so a seek costs the same wherever it lands.  The price is
    // that the bed is carried by a decoder that started at the seek point rather than
    // at the start of the file, which is a low-level, noise-like difference from a
    // play-through rather than a misalignment: the position stays exact.
    std::wstring input_arguments = L"-drc_scale 0 -target_level 0";
    if (has_mov_timeline(input_path)) input_arguments += L" -ignore_editlist 1";
    const std::wstring offset = seek_time(source_sample);
    if (!offset.empty()) input_arguments += L" -ss " + offset;
    std::wstring bed_arguments = L"-map 0:a:";
    bed_arguments += std::to_wstring(settings.audio_index);
    bed_arguments += L" -vn";
    if (bed_channels == kDefaultBedChannels) {
        bed_arguments += L" -ac 6";
    }
    bed_arguments += L" -ar 48000 -c:a pcm_f32le -f f32le -";
    return bed.start(settings.ffmpeg_path, input_path, input_arguments, bed_arguments, "bed",
                     stderr_path_for(L"joc_ffmpeg_bed.log"), error);
}

bool Engine::Impl::start_metadata(std::string* error) {
    // Stream copy from the start of the track: the syncframes arrive byte for byte
    // as they are stored, which is what the JOC metadata needs, and a seek then
    // discards whole syncframes from the front (see metadata_skip) rather than
    // asking ffmpeg to position the stream.
    std::wstring stream_arguments = L"-map 0:a:";
    stream_arguments += std::to_wstring(settings.audio_index);
    stream_arguments += L" -vn -c:a copy -f eac3 -";
    return eac3_pipe.start(settings.ffmpeg_path, input_path, std::wstring(), stream_arguments,
                           "metadata", stderr_path_for(L"joc_ffmpeg_stream.log"), error,
                           1u << 20);
}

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
    impl.stop_inputs();
    impl.reset_feed_state();
}

bool Engine::start(const std::string& input_path, const Settings& settings, std::string* error) {
    Impl& impl = *impl_;
    // initialize() may be called more than once on the same instance, and each call
    // has the renderer and its inputs start from scratch.
    stop();
    impl.settings = settings;
    impl.input_path = input_path;
    impl.reset_index();
    impl.reset_feed_state();
    impl.end_sample = sample_of_seconds(settings.length_seconds);
    impl.eac3_buffer.resize(kEac3Chunk);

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

    // Metadata stream: a bare E-AC-3 file is read directly, while the E-AC-3 track
    // of a container is extracted by ffmpeg (stream copy, so the syncframes reach
    // the renderer exactly as stored).
    impl.eac3_from_pipe = (settings.input_kind == InputKind::kContainer);
    if (!impl.eac3_from_pipe) {
        if (!impl.eac3.open(input_path)) {
            if (error != nullptr) *error = "cannot open the input file";
            return false;
        }
        // A tag area in front of the stream is skipped here rather than by the
        // renderer, which rejects a stream that does not begin on a syncword.
        if (impl.index_base != 0 && !impl.eac3.seek(impl.index_base)) {
            if (error != nullptr) *error = "cannot skip the leading tag area";
            return false;
        }
    }

    // The bed decoder has to know how many channels to produce before it starts,
    // and that comes from the stream's own joc_dmx_config_idx.
    if (!impl.resolve_bed_channels(error)) return false;
    impl.bed_buffer.resize(kBedFramesChunk * impl.bed_channels);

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

    // ffmpeg's stderr lands next to the component rather than in whatever working
    // directory the host process happens to have.  The two children write separate
    // files so neither can truncate the other's diagnostics.
    if (!impl.start_bed(0, error)) return false;
    if (impl.eac3_from_pipe && !impl.start_metadata(error)) return false;
    return true;
}

bool Engine::seek(double seconds, double total_seconds, std::string* error) {
    Impl& impl = *impl_;
    if (impl.stream == nullptr || impl.api.reset == nullptr) {
        if (error != nullptr) *error = "the renderer is not running";
        return false;
    }

    // Where the stream that is about to be delivered starts:
    //
    //   * the frame the target sits in, minus a pre-roll, so the renderer's own state
    //     -- object timeline, matrix interpolation, room tail -- has converged by the
    //     time the target itself is delivered.  Both inputs restart there, and the bed
    //     is positioned with an input seek, which is what keeps the cost of a seek
    //     independent of where it lands;
    //   * the samples in front of the target are then dropped from the output, which is
    //     what makes the delivery start exactly on the requested sample.
    const std::int64_t target = sample_of_seconds(seconds);
    std::int64_t wanted = target - static_cast<std::int64_t>(impl.settings.pipeline_delay_samples);
    if (wanted < 0) wanted = 0;
    const std::uint64_t target_frame = static_cast<std::uint64_t>(wanted) / kFrameSamples;
    const std::uint64_t preroll = impl.settings.seek_preroll_frames;
    const std::uint64_t frame = (target_frame > preroll) ? (target_frame - preroll) : 0;
    const std::uint64_t first_sample = frame * kFrameSamples;
    const std::uint64_t skip = static_cast<std::uint64_t>(wanted) - first_sample;

    impl.stop_inputs();
    impl.reset_feed_state();

    if (impl.eac3_from_pipe) {
        // A container's frame count is not known before it is decoded, so the
        // caller's duration is what says whether this lands past the end.
        if (total_seconds > 0.0 && seconds >= total_seconds) {
            impl.at_end = true;
            joc_log::line("engine: seek %.6f s is at or past the end (%.6f s)", seconds,
                          total_seconds);
        }
    } else if (!impl.position_bare(frame, error)) {
        return false;
    }

    if (!impl.at_end) {
        if (!impl.start_bed(first_sample, error)) return false;
        if (impl.eac3_from_pipe) {
            if (!impl.start_metadata(error)) return false;
            impl.metadata_skip = frame;
        }
        impl.seek_skip = skip;
        impl.start_sample = static_cast<std::uint64_t>(wanted);
        impl.delivered = 0;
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
    const bool trace = impl.trace_count < 6;
    ++impl.read_calls;
    if ((impl.read_calls % 50u) == 0u) {
        joc_log::line("engine: call %u queued=%llu bed=%llu staged_bytes=%llu eac3_eof=%d bed_eof=%d flushed=%d",
                        impl.read_calls, static_cast<unsigned long long>(impl.frames_queued),
                        static_cast<unsigned long long>(impl.bed_frames_pushed),
                        static_cast<unsigned long long>(impl.bed_staged_bytes), impl.eac3_eof ? 1 : 0,
                        impl.bed_eof ? 1 : 0, impl.flushed ? 1 : 0);
    }

    for (;;) {
        if (trace) {
            joc_log::line("engine: loop eac3_eof=%d bed_eof=%d queued=%llu bed=%llu staged_bytes=%llu",
                            impl.eac3_eof ? 1 : 0, impl.bed_eof ? 1 : 0,
                            static_cast<unsigned long long>(impl.frames_queued),
                            static_cast<unsigned long long>(impl.bed_frames_pushed),
                            static_cast<unsigned long long>(impl.bed_staged_bytes));
        }
        // Feed the metadata stream, keeping it only a little ahead of the bed so
        // the core's pairing queue stays small.
        // A test-side input limit has to look like end of file, or the loop below
        // never reaches its terminal state.
        if (impl.settings.input_frame_limit != 0 &&
            impl.frames_queued >= impl.settings.input_frame_limit) {
            impl.eac3_eof = true;
        }

        // Queue more input only while less than one read's worth is waiting.
        std::size_t rendered_ahead = 0;
        {
            dekophony_stream_status_info pending{};
            pending.struct_size = sizeof(pending);
            pending.struct_version = DEKOPHONY_ABI_VERSION;
            if (impl.api.status(impl.stream, &pending) == DEKOPHONY_OK) {
                rendered_ahead = static_cast<std::size_t>(pending.buffered_samples);
            }
        }

        if (!impl.eac3_eof && rendered_ahead < kMaxRenderedAheadSamples &&
            impl.frames_queued <= impl.bed_frames_pushed + 2u &&
            (impl.settings.input_frame_limit == 0 ||
             impl.frames_queued < impl.settings.input_frame_limit)) {
            // The tail of a chunk is usually the head of the next syncframe.  It
            // stays at the front of the buffer so the frame count stays exact
            // across chunk boundaries: counting each chunk on its own loses one
            // frame at the end, which leaves the bed a frame short and the last
            // frame of the file unrendered.
            const std::size_t got = impl.read_eac3(impl.eac3_buffer.data() + impl.eac3_carry,
                                                   impl.eac3_buffer.size() - impl.eac3_carry);
            std::size_t total = impl.eac3_carry + got;
            // A read that returns nothing means no more bytes will arrive, so the
            // audio frame still open in the buffer is complete by definition.  Without
            // this the last audio frame of every file is left in the carry.
            const bool at_eof = (got == 0) || impl.eac3_eof;
            if (total == 0) {
                impl.eac3_eof = true;
            } else {
                // Syncframes in front of a seek target are thrown away before
                // anything is interpreted.  They are dropped a whole window at a
                // time, so only as much of the stream is read as the skip needs.
                if (impl.metadata_skip != 0) {
                    std::size_t dropped = 0;
                    while (impl.metadata_skip != 0) {
                        const std::size_t bytes = joc_eac3_audio_frame_bytes(
                            impl.eac3_buffer.data(), total, dropped, at_eof);
                        if (bytes == 0 || dropped + bytes > total) break;
                        dropped += bytes;
                        --impl.metadata_skip;
                    }
                    if (dropped != 0) {
                        total -= dropped;
                        std::memmove(impl.eac3_buffer.data(),
                                     impl.eac3_buffer.data() + dropped, total);
                    }
                    if (impl.metadata_skip != 0) {
                        // The window ended inside the part to be skipped: keep what
                        // is left and come back with the next read.
                        impl.eac3_carry = total;
                        if (got == 0) impl.eac3_eof = true;
                        continue;
                    }
                }

                std::size_t offset = 0;
                std::uint64_t complete = 0;
                while (true) {
                    const std::size_t bytes = joc_eac3_audio_frame_bytes(
                        impl.eac3_buffer.data(), total, offset, at_eof);
                    if (bytes == 0 || offset + bytes > total) break;
                    offset += bytes;
                    ++complete;
                }
                // Both cuts land on a frame boundary because the renderer's output
                // depends on how many frames it was given: the input limit has to
                // stop where it says, and a read queues only its own budget.
                std::uint64_t allowed = complete;
                if (impl.settings.input_frame_limit != 0) {
                    const std::uint64_t room =
                        impl.settings.input_frame_limit - impl.frames_queued;
                    if (allowed > room) allowed = room;
                }
                if (allowed > kEac3FramesPerRead) allowed = kEac3FramesPerRead;
                std::size_t push_bytes = offset;
                std::uint64_t pushed_frames = complete;
                if (allowed < complete) {
                    pushed_frames = allowed;
                    std::size_t walk = 0;
                    for (std::uint64_t index = 0; index < pushed_frames; ++index) {
                        const std::size_t bytes = joc_eac3_audio_frame_bytes(
                            impl.eac3_buffer.data(), total, walk, at_eof);
                        if (bytes == 0 || walk + bytes > total) break;
                        walk += bytes;
                    }
                    push_bytes = walk;
                }
                dekophony_stream_buffer input{};
                input.struct_size = sizeof(input);
                input.struct_version = DEKOPHONY_ABI_VERSION;
                input.kind = DEKOPHONY_STREAM_IN_EAC3;
                input.bytes = impl.eac3_buffer.data();
                input.byte_count = static_cast<std::uint32_t>(push_bytes);
                std::uint32_t consumed = 0;
                const auto pushed = impl.api.push(impl.stream, &input, nullptr, &consumed);
                if (pushed != DEKOPHONY_OK || consumed != input.byte_count) {
                    if (error != nullptr) {
                        *error = std::string("E-AC-3 push failed: ") +
                                 error_with_detail(impl.api, pushed);
                    }
                    return 0;
                }
                impl.frames_queued += pushed_frames;
                impl.eac3_carry = total - push_bytes;
                if (impl.eac3_carry != 0 && push_bytes != 0) {
                    std::memmove(impl.eac3_buffer.data(), impl.eac3_buffer.data() + push_bytes,
                                 impl.eac3_carry);
                }
                // The pipe can end with complete syncframes still buffered; they
                // are queued next, so end of input is only real once none remain.
                if (got == 0 && pushed_frames >= complete) impl.eac3_eof = true;
            }
        }

        // Feed the core PCM until the bed has caught up with the metadata.  The
        // core pairs one syncframe with exactly 1536 bed samples, so only whole
        // frames are pushed; whatever is left over stays at the front of the
        // staging buffer.  Staging counted in bytes, not samples: a pipe read may
        // return any number of bytes, and rounding a read down to whole samples
        // quietly drops the rest of the stream's alignment.
        while (!impl.bed_eof && impl.bed_frames_pushed < impl.frames_queued) {
            const std::size_t frame_bytes = kFrameSamples * impl.bed_channels * sizeof(float);
            const std::size_t whole_frames = impl.bed_staged_bytes / frame_bytes;
            if (whole_frames != 0) {
                dekophony_stream_buffer input{};
                input.struct_size = sizeof(input);
                input.struct_version = DEKOPHONY_ABI_VERSION;
                input.kind = DEKOPHONY_STREAM_IN_CORE_PCM;
                input.pcm = impl.bed_buffer.data();
                input.channels = static_cast<std::uint32_t>(impl.bed_channels);
                input.sample_rate = 48000;
                input.sample_count = static_cast<std::uint32_t>(whole_frames * kFrameSamples);
                std::uint32_t consumed = 0;
                const auto pushed = impl.api.push(impl.stream, &input, &consumed, nullptr);
                if (pushed != DEKOPHONY_OK || consumed != input.sample_count) {
                    if (error != nullptr) {
                        *error = std::string("core PCM push failed: ") +
                                 error_with_detail(impl.api, pushed);
                    }
                    return 0;
                }
                impl.bed_frames_pushed += whole_frames;
                const std::size_t pushed_bytes = whole_frames * frame_bytes;
                impl.bed_staged_bytes -= pushed_bytes;
                if (impl.bed_staged_bytes != 0) {
                    std::memmove(impl.bed_buffer.data(),
                                 reinterpret_cast<const std::uint8_t*>(impl.bed_buffer.data()) +
                                     pushed_bytes,
                                 impl.bed_staged_bytes);
                }
                continue;
            }

            // Less than one whole frame staged: read more.
            const std::size_t capacity_bytes = impl.bed_buffer.size() * sizeof(float);
            const std::size_t room = capacity_bytes - impl.bed_staged_bytes;
            const std::size_t want =
                (room < kBedReadBytes) ? room : kBedReadBytes;
            if (want == 0) break;  // cannot happen while capacity exceeds a frame
            const std::size_t bytes = impl.bed.read(
                reinterpret_cast<std::uint8_t*>(impl.bed_buffer.data()) + impl.bed_staged_bytes,
                want);
            if (bytes == 0) {
                impl.bed_eof = true;
                break;
            }
            impl.bed_bytes_read += bytes;
            impl.bed_staged_bytes += bytes;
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
            if (trace) {
                ++impl.trace_count;
                joc_log::line("engine: pulled %u frame(s) on the %u%s attempt", count,
                                impl.trace_count, impl.trace_count == 1 ? "st" : "th");
            }
            return count;
        }

        // Nothing more can arrive once the metadata stream is drained and the bed
        // has caught up with it.  The bed process is normally stopped as a
        // consequence of that catch-up rather than by reaching its own end, so
        // waiting for bed_eof here would spin forever.
        const bool no_more_input =
            impl.eac3_eof &&
            (impl.bed_eof || impl.bed_frames_pushed >= impl.frames_queued);
        if (no_more_input) {
            if (!impl.flushed) {
                const dekophony_error flushed = impl.api.flush(impl.stream);
                if (flushed != DEKOPHONY_OK) {
                    if (error != nullptr) {
                        *error = std::string("flush failed: ") + error_with_detail(impl.api, flushed);
                    }
                    return 0;
                }
                impl.flushed = true;
                dekophony_stream_status_info status{};
                status.struct_size = sizeof(status);
                status.struct_version = DEKOPHONY_ABI_VERSION;
                if (impl.api.status(impl.stream, &status) == DEKOPHONY_OK) {
                    joc_log::line(
                        "core: exhausted (eac3 frames queued=%llu, bed frames pushed=%llu); "
                        "core counters frames_in=%llu frames_out=%llu samples_out=%llu "
                        "buffered=%llu",
                        static_cast<unsigned long long>(impl.frames_queued),
                        static_cast<unsigned long long>(impl.bed_frames_pushed),
                        static_cast<unsigned long long>(status.frames_in),
                        static_cast<unsigned long long>(status.frames_out),
                        static_cast<unsigned long long>(status.samples_out),
                        static_cast<unsigned long long>(status.buffered_samples));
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
                    joc_log::line("core: bed bytes read=%llu, staged samples left=%llu",
                                    static_cast<unsigned long long>(impl.bed_bytes_read),
                                    static_cast<unsigned long long>(impl.bed_staged_bytes));
                }
                continue;  // drain the tail
            }
            return 0;  // genuinely done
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
