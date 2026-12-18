// MIT License, Copyright (c) 2026 TheM14
#pragma once

#include "audio/decode/joc_bed.h"
#include "joc_decode.h"

namespace joc_decode {

int probe_config(const std::string& core_path, const std::uint8_t* bytes,
                 std::size_t size, std::string* detail);

using AbortCheck = std::function<bool()>;

class Eac3Input {
public:
    Eac3Input();
    ~Eac3Input();
    bool open(const std::string& path, const Settings& settings, std::string* error);
    bool seek(std::uint64_t frame, std::string* error, const AbortCheck& check);
    // At EOF, next succeeds and returns an empty frame.
    bool next(joc_bed_frame& frame, std::string* error, const AbortCheck& check);
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace joc_decode
