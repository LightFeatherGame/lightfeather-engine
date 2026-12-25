#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace lightfeather {

inline constexpr const char* kAudioVersion = "1.0.0";

// Smooth spatial/mixer parameters are linear unless the field name ends in Db.
enum class AudioRolloff : uint8_t {
    InverseDistance = 0,
    Linear,
    Exponential,
    None
};

enum class AudioBackend : uint8_t {
    Auto,    // WASAPI shared-mode render endpoint (float device mix format)
    Offline  // Deterministic software rendering through RenderOffline()
};

// Master is the output bus. Voices route to one of the other buses.
enum class AudioBus : uint8_t {
    Master = 0,
    Music,
    Sfx,
    Ui,
    Voice,
    Count
};

struct AudioVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline AudioVec3 operator+(const AudioVec3& a, const AudioVec3& b) noexcept {
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}
inline AudioVec3 operator-(const AudioVec3& a, const AudioVec3& b) noexcept {
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}
inline AudioVec3 operator*(const AudioVec3& v, float s) noexcept {
    return { v.x * s, v.y * s, v.z * s };
}

struct AudioListener {
    AudioVec3 position{};
    AudioVec3 forward{ 0.0f, 0.0f, 1.0f };
    AudioVec3 up{ 0.0f, 1.0f, 0.0f };
    AudioVec3 velocity{};
    float worldScale = 1.0f; // meters per world unit, used by Doppler
};

struct AudioCompressorParams {
    bool enabled = true;
    float thresholdDb = -12.0f;
    float ratio = 4.0f;
    float attackMs = 10.0f;
    float releaseMs = 120.0f;
    float kneeDb = 6.0f;
    float makeupDb = 0.0f;
};

struct AudioConfig {
    AudioBackend backend = AudioBackend::Auto;
    uint32_t sampleRate = 48000;       // output rate for Offline mode
    uint32_t maxVoices = 64;           // clamped to [1, 256]
    uint32_t maxCommands = 1024;       // clamped to [32, 16384]
    uint32_t bufferDurationMs = 20;    // WASAPI target; clamped to [10, 200]
    float masterGain = 0.8f;
    bool masterMute = false;
    AudioCompressorParams compressor{};
};

struct AudioPlaybackParams {
    float gain = 1.0f;
    float pitch = 1.0f;
    float pan = 0.0f;                  // 2D balance in [-1, 1]
    bool loop = false;
    int32_t priority = 0;
    AudioBus bus = AudioBus::Sfx;

    float spatialBlend = 0.0f;         // 0 = 2D, 1 = fully 3D
    AudioVec3 position{};
    AudioVec3 velocity{};
    float minDistance = 1.0f;
    float maxDistance = 50.0f;
    float rolloff = 1.0f;
    AudioRolloff rolloffMode = AudioRolloff::InverseDistance;
    float occlusion = 0.0f;            // 0 = open, 1 = dark far-field filter
    float dopplerStrength = 1.0f;
    float fadeInMs = 0.0f;
};

struct AudioVoiceUpdate {
    enum Field : uint32_t {
        Gain = 1u << 0,
        Pitch = 1u << 1,
        Pan = 1u << 2,
        SpatialBlend = 1u << 3,
        Position = 1u << 4,
        Velocity = 1u << 5,
        Distances = 1u << 6,
        Rolloff = 1u << 7,
        Occlusion = 1u << 8,
        Doppler = 1u << 9,
        All = (1u << 10) - 1u
    };

    uint32_t fields = 0;               // select which fields below are changed
    float gain = 1.0f;
    float pitch = 1.0f;
    float pan = 0.0f;
    float spatialBlend = 0.0f;
    AudioVec3 position{};
    AudioVec3 velocity{};
    float minDistance = 1.0f;
    float maxDistance = 50.0f;
    float rolloff = 1.0f;
    float occlusion = 0.0f;
    float dopplerStrength = 1.0f;
};

struct AudioStats {
    bool initialized = false;
    bool deviceOpen = false;
    uint32_t outputSampleRate = 0;
    uint32_t outputChannels = 0;
    uint32_t bufferFrames = 0;
    uint32_t activeVoices = 0;
    uint64_t framesRendered = 0;
    uint64_t droppedCommands = 0;
    uint64_t droppedVoices = 0;
    uint64_t stolenVoices = 0;
    uint64_t limitedSamples = 0;
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
    float rmsLeft = 0.0f;
    float rmsRight = 0.0f;
    float compressorGainReductionDb = 0.0f;
};

using SoundId = uint32_t;
using VoiceId = uint32_t;

// Realtime-capable audio subsystem: immutable sound bank, software mixer,
// multi-bus routing, 3D panning/attenuation/Doppler/occlusion, stereo-linked
// master compressor and safety limiter, backed by event-driven WASAPI.
// Control calls and sound creation are main-thread oriented; command submission
// is mutex-protected and the render thread performs no allocations or locking.
class Audio final {
public:
    static constexpr SoundId InvalidSound = 0;
    static constexpr VoiceId InvalidVoice = 0;
    static constexpr uint32_t kMaxSounds = 256;

    Audio();
    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    // Auto opens the default WASAPI render endpoint. If no endpoint/format is
    // available, returns false and leaves the object uninitialized; an engine
    // can continue without audio. Offline starts no thread/device.
    bool Initialize(const AudioConfig& config = AudioConfig{});
    void Shutdown();
    bool IsReady() const noexcept;
    bool IsOffline() const noexcept;
    AudioConfig Config() const;
    std::string LastError() const;

    // Sound bank. CreateSound copies interleaved float samples. DestroySound is
    // deferred until the audio thread has stopped voices that reference it.
    SoundId CreateSound(const float* interleavedSamples, uint64_t frames,
                        uint32_t channels, uint32_t sampleRate);
    SoundId LoadWav(const std::string& path);
    SoundId LoadWav(const std::wstring& path);
    SoundId LoadWavMemory(const void* bytes, size_t size);
    bool DestroySound(SoundId sound);
    bool IsSoundValid(SoundId sound) const;

    // Voice control. PlayVoice returns InvalidVoice when the command queue is
    // full or the sound is invalid. When all voice slots are busy, the oldest
    // lowest-priority voice is stolen; a lower-priority request is dropped.
    VoiceId PlayVoice(SoundId sound, const AudioPlaybackParams& params = AudioPlaybackParams{});
    VoiceId PlaySpatial(SoundId sound, const AudioVec3& position,
                        const AudioPlaybackParams& params = AudioPlaybackParams{});
    bool UpdateVoice(VoiceId voice, const AudioVoiceUpdate& update);
    bool PauseVoice(VoiceId voice, bool paused);
    bool StopVoice(VoiceId voice, float fadeOutMs = 0.0f);
    void StopAllVoices(float fadeOutMs = 0.0f);

    // Mixer controls. Bus controls apply to Music/Sfx/Ui/Voice; Master uses
    // SetMasterGain/SetMasterMute. Mute, solo and gain changes use short
    // click-free ramps in the audio thread.
    void SetListener(const AudioListener& listener);
    AudioListener Listener() const;
    bool SetMasterGain(float gain);
    float MasterGain() const;
    void SetMasterMute(bool muted);
    bool IsMasterMuted() const;
    bool SetBusGain(AudioBus bus, float gain);
    bool SetBusMute(AudioBus bus, bool muted);
    bool SetBusSolo(AudioBus bus, bool soloed);
    void ClearBusSolo();
    bool SetCompressor(const AudioCompressorParams& params);
    AudioCompressorParams Compressor() const;

    // Offline-only deterministic mix (interleaved stereo). Processes queued
    // commands and writes exactly frames stereo sample pairs.
    bool RenderOffline(float* interleavedStereo, size_t frames);

    // Thread-safe telemetry snapshot; peaks/RMS describe the latest mix pass.
    AudioStats Stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace lightfeather
