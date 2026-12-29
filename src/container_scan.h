// Cheap structural probe of container files, to answer one question: does this
// file hold an E-AC-3 audio track, and if so which one?
//
// Walk only the MP4/MOV or Matroska headers. Pass the selected track's
// native identifier to Dekophony for probing and playback.
#pragma once

#include <cstdint>
#include <string>

namespace joc_container {

enum class Kind {
    kNone,
    kMp4,
    kMatroska,
};

const char* kind_name(Kind kind);

struct Result {
    Kind kind = Kind::kNone;
    bool eac3 = false;         // an E-AC-3 audio track is present
    bool ac4 = false;          // clear MP4 ac-4 entry or AC40/AC41 sync stream
    unsigned audio_index = 0;  // which audio track it is, 0-based
    std::uint64_t track_id = 0;  // MP4 track_ID or Matroska TrackNumber
    double duration_seconds = 0.0;  // from the container header, 0 when not stated
    std::string codec;         // codec identifier found, for the log
    std::string detail;
};

// True when the extension belongs to a container this component looks inside.
bool is_container_extension(const char* extension);

// Reads at most max_bytes of header (plus the same amount at the end for MP4) and
// reports what it found.  Missing files, empty files and unknown containers come
// back as Kind::kNone with a detail string.
Result scan(const std::string& path, std::size_t max_bytes = 4u * 1024u * 1024u);

}  // namespace joc_container
