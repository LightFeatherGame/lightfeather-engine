#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lightfeather::audio_detail {

struct DecodedWave {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint64_t frames = 0;
    std::vector<float> samples;
};

bool DecodeWav(const void* bytes, size_t size, DecodedWave& output, std::string& error);

} // namespace lightfeather::audio_detail
