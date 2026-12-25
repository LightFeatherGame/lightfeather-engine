#include "lightfeather_audio_internal.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace lightfeather::audio_detail {
namespace {

constexpr size_t kRiffHeaderBytes = 12;
constexpr size_t kChunkHeaderBytes = 8;
constexpr size_t kFormatBaseBytes = 16;
constexpr size_t kFormatExtensibleBytes = 40;
constexpr uint32_t kMaxDecodedSamples = 134217728u; // 512 MiB of float PCM
constexpr float kFloatSampleLimit = 8.0f;

uint16_t ReadU16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadU32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

float SanitizeSample(double value) noexcept {
    if (!std::isfinite(value)) return 0.0f;
    const double clamped = std::clamp(value, -static_cast<double>(kFloatSampleLimit),
                                      static_cast<double>(kFloatSampleLimit));
    return static_cast<float>(clamped);
}

bool HasTag(const uint8_t* p, const char* tag) noexcept {
    return std::memcmp(p, tag, 4) == 0;
}

bool IsExtensibleSubformat(const uint8_t* guid, uint16_t formatTag) noexcept {
    static constexpr uint8_t kGuidTail[12] = {
        0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
        0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    return ReadU32(guid) == formatTag && std::memcmp(guid + 4, kGuidTail, sizeof(kGuidTail)) == 0;
}

struct FormatInfo {
    uint16_t formatTag = 0;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t blockAlign = 0;
    uint16_t bitsPerSample = 0;
    bool parsed = false;
};

bool ParseFormat(const uint8_t* body, uint32_t size, FormatInfo& info, std::string& error) {
    if (size < kFormatBaseBytes) {
        error = "WAV fmt chunk is truncated";
        return false;
    }

    info.formatTag = ReadU16(body);
    info.channels = ReadU16(body + 2);
    info.sampleRate = ReadU32(body + 4);
    // body + 8 is byteRate (validated implicitly by data size/frame count).
    info.blockAlign = ReadU16(body + 12);
    info.bitsPerSample = ReadU16(body + 14);

    if (info.formatTag == 0xFFFEu) {
        if (size < kFormatExtensibleBytes || ReadU16(body + 16) < 22) {
            error = "WAV extensible fmt chunk is truncated";
            return false;
        }
        const uint16_t validBits = ReadU16(body + 18);
        const uint8_t* subformat = body + 24;
        uint16_t subTag = 0;
        if (IsExtensibleSubformat(subformat, 1u)) {
            subTag = 1u;
        } else if (IsExtensibleSubformat(subformat, 3u)) {
            subTag = 3u;
        } else {
            error = "unsupported WAV extensible subformat";
            return false;
        }
        if (validBits > info.bitsPerSample) {
            error = "WAV valid bits exceed container bits";
            return false;
        }
        info.formatTag = subTag;
    }

    if (info.channels == 0 || info.channels > 8) {
        error = "unsupported WAV channel count";
        return false;
    }
    if (info.sampleRate < 1000u || info.sampleRate > 384000u) {
        error = "unsupported WAV sample rate";
        return false;
    }
    if (info.bitsPerSample != 8 && info.bitsPerSample != 16 &&
        info.bitsPerSample != 24 && info.bitsPerSample != 32 &&
        info.bitsPerSample != 64) {
        error = "unsupported WAV bit depth";
        return false;
    }
    if (info.formatTag == 1u) {
        if (info.bitsPerSample == 64) {
            error = "unsupported PCM WAV bit depth";
            return false;
        }
    } else if (info.formatTag == 3u) {
        if (info.bitsPerSample != 32 && info.bitsPerSample != 64) {
            error = "unsupported float WAV bit depth";
            return false;
        }
    } else {
        error = "unsupported WAV encoding";
        return false;
    }

    const uint64_t bytesPerSample = (info.bitsPerSample + 7u) / 8u;
    const uint64_t expectedBlockAlign = bytesPerSample * info.channels;
    if (info.blockAlign == 0 || info.blockAlign != expectedBlockAlign) {
        error = "invalid WAV block alignment";
        return false;
    }

    info.parsed = true;
    return true;
}

bool DecodeSamples(const uint8_t* data, uint32_t dataSize, const FormatInfo& info,
                   std::vector<float>& out) {
    const uint64_t frames = dataSize / info.blockAlign;
    if (frames == 0) return false;
    const uint64_t sampleCount = frames * info.channels;
    if (sampleCount > kMaxDecodedSamples || sampleCount > std::numeric_limits<size_t>::max()) {
        return false;
    }

    out.resize(static_cast<size_t>(sampleCount));
    size_t o = 0;
    if (info.formatTag == 1u) {
        switch (info.bitsPerSample) {
        case 8:
            for (uint32_t i = 0; i < dataSize; ++i) {
                out[o++] = (static_cast<int>(data[i]) - 128) / 128.0f;
            }
            break;
        case 16:
            for (uint32_t i = 0; i < dataSize; i += 2) {
                out[o++] = static_cast<int16_t>(ReadU16(data + i)) / 32768.0f;
            }
            break;
        case 24:
            for (uint32_t i = 0; i < dataSize; i += 3) {
                int32_t value = static_cast<int32_t>(data[i]) |
                                (static_cast<int32_t>(data[i + 1]) << 8) |
                                (static_cast<int32_t>(data[i + 2]) << 16);
                if (value & 0x00800000) value |= static_cast<int32_t>(0xFF000000u);
                out[o++] = static_cast<float>(value) / 8388608.0f;
            }
            break;
        case 32:
            for (uint32_t i = 0; i < dataSize; i += 4) {
                out[o++] = static_cast<float>(
                    static_cast<double>(static_cast<int32_t>(ReadU32(data + i))) / 2147483648.0);
            }
            break;
        default: return false;
        }
        return true;
    }

    if (info.bitsPerSample == 32) {
        for (uint32_t i = 0; i < dataSize; i += 4) {
            const uint32_t bits = ReadU32(data + i);
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof(value));
            out[o++] = SanitizeSample(value);
        }
        return true;
    }

    for (uint32_t i = 0; i < dataSize; i += 8) {
        const uint64_t bits = static_cast<uint64_t>(ReadU32(data + i)) |
                              (static_cast<uint64_t>(ReadU32(data + i + 4)) << 32);
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof(value));
        out[o++] = SanitizeSample(value);
    }
    return true;
}

} // namespace

bool DecodeWav(const void* bytes, size_t size, DecodedWave& output, std::string& error) {
    output = DecodedWave{};
    error.clear();
    if (!bytes || size < kRiffHeaderBytes) {
        error = "WAV file is too small";
        return false;
    }

    const auto* data = static_cast<const uint8_t*>(bytes);
    if (!HasTag(data, "RIFF") || !HasTag(data + 8, "WAVE")) {
        error = "not a RIFF/WAVE file";
        return false;
    }
    const uint64_t riffSize = ReadU32(data + 4);
    if (riffSize < 4u || riffSize > size - 8u) {
        error = "invalid RIFF size";
        return false;
    }
    const size_t riffEnd = 8u + static_cast<size_t>(riffSize);

    FormatInfo format;
    const uint8_t* dataChunk = nullptr;
    uint32_t dataSize = 0;
    size_t offset = kRiffHeaderBytes;
    while (offset + kChunkHeaderBytes <= riffEnd) {
        const uint8_t* header = data + offset;
        const uint32_t chunkSize = ReadU32(header + 4);
        const size_t bodyOffset = offset + kChunkHeaderBytes;
        if (chunkSize > riffEnd - bodyOffset) {
            error = "WAV chunk exceeds RIFF bounds";
            return false;
        }
        const uint8_t* body = data + bodyOffset;
        if (HasTag(header, "fmt ")) {
            if (format.parsed) {
                error = "duplicate WAV fmt chunk";
                return false;
            }
            if (!ParseFormat(body, chunkSize, format, error)) return false;
        } else if (HasTag(header, "data")) {
            if (dataChunk) {
                error = "duplicate WAV data chunk";
                return false;
            }
            dataChunk = body;
            dataSize = chunkSize;
        }

        const uint64_t padded = static_cast<uint64_t>(chunkSize) + (chunkSize & 1u);
        if (padded > riffEnd - bodyOffset) break;
        offset = bodyOffset + static_cast<size_t>(padded);
    }

    if (!format.parsed) {
        error = "WAV fmt chunk is missing";
        return false;
    }
    if (!dataChunk || dataSize == 0) {
        error = "WAV data chunk is missing or empty";
        return false;
    }
    if ((dataSize % format.blockAlign) != 0) {
        error = "WAV data is truncated mid-frame";
        return false;
    }

    DecodedWave decoded;
    try {
        if (!DecodeSamples(dataChunk, dataSize, format, decoded.samples)) {
            error = "WAV contains no decodable audio";
            return false;
        }
    } catch (const std::bad_alloc&) {
        error = "out of memory while decoding WAV";
        return false;
    }
    decoded.channels = format.channels;
    decoded.sampleRate = format.sampleRate;
    decoded.frames = decoded.samples.size() / format.channels;
    output = std::move(decoded);
    return true;
}

} // namespace lightfeather::audio_detail
