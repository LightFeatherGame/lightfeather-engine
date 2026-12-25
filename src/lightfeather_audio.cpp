#include "lightfeather_audio.h"
#include "lightfeather_audio_internal.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <avrt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <xmmintrin.h>
#define LIGHTFEATHER_AUDIO_X86_SSE 1
#endif

namespace lightfeather {
namespace {

constexpr uint32_t kDefaultSampleRate = 48000u;
constexpr uint32_t kMixBlockFrames = 1024u;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kQuarterPi = kPi * 0.25f;
constexpr float kChannelGain = 0.70710678118654752440f;
constexpr float kSpeedOfSound = 343.0f;
constexpr float kEpsilon = 1.0e-12f;
constexpr float kLimiterThreshold = 0.95f;
constexpr float kControlSmoothingMs = 8.0f;
constexpr uint32_t kAudioBusCount = static_cast<uint32_t>(AudioBus::Count);
constexpr uint32_t kMasterBus = static_cast<uint32_t>(AudioBus::Master);

float ClampFinite(float value, float low, float high, float fallback) noexcept {
    if (!std::isfinite(value)) return fallback;
    return std::clamp(value, low, high);
}

AudioVec3 SanitizeVec(const AudioVec3& v) noexcept {
    return {
        ClampFinite(v.x, -1.0e7f, 1.0e7f, 0.0f),
        ClampFinite(v.y, -1.0e7f, 1.0e7f, 0.0f),
        ClampFinite(v.z, -1.0e7f, 1.0e7f, 0.0f)
    };
}

float Length(const AudioVec3& v) noexcept {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

float Dot(const AudioVec3& a, const AudioVec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

AudioVec3 Cross(const AudioVec3& a, const AudioVec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

AudioVec3 Normalize(const AudioVec3& v, const AudioVec3& fallback) noexcept {
    const float len = Length(v);
    if (!(len > 1.0e-6f) || !std::isfinite(len)) return fallback;
    const float inv = 1.0f / len;
    return { v.x * inv, v.y * inv, v.z * inv };
}

float DbToLinear(float db) noexcept {
    return std::pow(10.0f, db / 20.0f);
}

bool IsValidBus(AudioBus bus) noexcept {
    const auto raw = static_cast<uint8_t>(bus);
    return raw > kMasterBus && raw < kAudioBusCount;
}

AudioListener SanitizeListener(const AudioListener& value) noexcept {
    AudioListener out;
    out.position = SanitizeVec(value.position);
    out.forward = Normalize(SanitizeVec(value.forward), { 0.0f, 0.0f, 1.0f });
    out.up = Normalize(SanitizeVec(value.up), { 0.0f, 1.0f, 0.0f });
    out.velocity = SanitizeVec(value.velocity);
    out.worldScale = ClampFinite(value.worldScale, 0.001f, 100000.0f, 1.0f);
    return out;
}

AudioCompressorParams SanitizeCompressor(const AudioCompressorParams& value) noexcept {
    AudioCompressorParams out;
    out.enabled = value.enabled;
    out.thresholdDb = ClampFinite(value.thresholdDb, -96.0f, 12.0f, -12.0f);
    out.ratio = ClampFinite(value.ratio, 1.0f, 100.0f, 4.0f);
    out.attackMs = ClampFinite(value.attackMs, 0.0f, 2000.0f, 10.0f);
    out.releaseMs = ClampFinite(value.releaseMs, 0.0f, 10000.0f, 120.0f);
    out.kneeDb = ClampFinite(value.kneeDb, 0.0f, 48.0f, 6.0f);
    out.makeupDb = ClampFinite(value.makeupDb, -24.0f, 24.0f, 0.0f);
    return out;
}

AudioPlaybackParams SanitizePlayback(const AudioPlaybackParams& value) noexcept {
    AudioPlaybackParams out;
    out.gain = ClampFinite(value.gain, 0.0f, 8.0f, 1.0f);
    out.pitch = ClampFinite(value.pitch, 0.25f, 4.0f, 1.0f);
    out.pan = ClampFinite(value.pan, -1.0f, 1.0f, 0.0f);
    out.loop = value.loop;
    out.priority = value.priority;
    out.bus = value.bus;
    out.spatialBlend = ClampFinite(value.spatialBlend, 0.0f, 1.0f, 0.0f);
    out.position = SanitizeVec(value.position);
    out.velocity = SanitizeVec(value.velocity);
    out.minDistance = ClampFinite(value.minDistance, 0.001f, 100000.0f, 1.0f);
    out.maxDistance = ClampFinite(value.maxDistance, out.minDistance, 100000.0f,
                                  (std::max)(out.minDistance, 50.0f));
    out.rolloff = ClampFinite(value.rolloff, 0.0f, 100.0f, 1.0f);
    out.rolloffMode = value.rolloffMode;
    if (static_cast<uint8_t>(out.rolloffMode) > static_cast<uint8_t>(AudioRolloff::None)) {
        out.rolloffMode = AudioRolloff::InverseDistance;
    }
    out.occlusion = ClampFinite(value.occlusion, 0.0f, 1.0f, 0.0f);
    out.dopplerStrength = ClampFinite(value.dopplerStrength, 0.0f, 4.0f, 1.0f);
    out.fadeInMs = ClampFinite(value.fadeInMs, 0.0f, 600000.0f, 0.0f);
    return out;
}

struct SoundData {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint64_t frames = 0;
    std::vector<float> samples;
};

struct SoundSlot {
    SoundData* data = nullptr;
    uint16_t generation = 0;
    bool alive = false;
    bool destroyPending = false;
};

enum class CommandType : uint8_t {
    Play = 0,
    UpdateVoice,
    PauseVoice,
    StopVoice,
    StopAllVoices,
    SetListener,
    SetMasterGain,
    SetMasterMute,
    SetBusGain,
    SetBusMute,
    SetBusSolo,
    ClearBusSolo,
    SetCompressor,
    RemoveSound
};

struct AudioCommand {
    CommandType type = CommandType::Play;
    uint32_t id = 0;
    uint32_t slot = 0;
    uint32_t soundToken = 0;
    const SoundData* sound = nullptr;
    bool flag = false;
    float scalar = 0.0f;
    AudioPlaybackParams playback{};
    AudioVoiceUpdate update{};
    AudioListener listener{};
    AudioCompressorParams compressor{};
};

struct Voice {
    bool active = false;
    bool paused = false;
    bool loop = false;
    uint32_t id = 0;
    uint64_t sequence = 0;
    const SoundData* sound = nullptr;
    double cursor = 0.0;
    float gain = 1.0f;
    float pitch = 1.0f;
    float pan = 0.0f;
    float spatialBlend = 0.0f;
    int32_t priority = 0;
    AudioBus bus = AudioBus::Sfx;
    AudioVec3 position{};
    AudioVec3 velocity{};
    float minDistance = 1.0f;
    float maxDistance = 50.0f;
    float rolloff = 1.0f;
    AudioRolloff rolloffMode = AudioRolloff::InverseDistance;
    float occlusion = 0.0f;
    float dopplerStrength = 1.0f;
    uint64_t fadeInRemaining = 0;
    uint64_t fadeInTotal = 0;
    uint64_t fadeOutRemaining = 0;
    uint64_t fadeOutTotal = 0;
    bool fadingOut = false;
    float filterState = 0.0f;
};

struct BusRuntime {
    float gain = 1.0f;
    float currentGain = 1.0f;
    bool muted = false;
    bool soloed = false;
};

struct CompressorRuntime {
    bool enabled = true;
    float thresholdDb = -12.0f;
    float ratio = 4.0f;
    float attackMs = 10.0f;
    float releaseMs = 120.0f;
    float kneeDb = 6.0f;
    float makeupLinear = 1.0f;
    float attackCoeff = 0.0f;
    float releaseCoeff = 0.0f;
    float envelope = 1.0f;
    float makeupCurrent = 1.0f;
};

struct SpatialAxes {
    AudioVec3 listenerPosition{};
    AudioVec3 listenerVelocity{};
    AudioVec3 right{ 1.0f, 0.0f, 0.0f };
    float worldScale = 1.0f;
};

struct BlockMetrics {
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
    double sumSqLeft = 0.0;
    double sumSqRight = 0.0;
    float maxGainReductionDb = 0.0f;
    uint64_t limitedSamples = 0;
};

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : m_ptr(other.Detach()) {}
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) Reset(other.Detach());
        return *this;
    }
    T* Get() const noexcept { return m_ptr; }
    T** Put() noexcept { Reset(); return &m_ptr; }
    T* operator->() const noexcept { return m_ptr; }
    explicit operator bool() const noexcept { return m_ptr != nullptr; }
    void Attach(T* ptr) noexcept { Reset(ptr); }
    T* Detach() noexcept { T* out = m_ptr; m_ptr = nullptr; return out; }
    void Reset(T* ptr = nullptr) noexcept {
        if (m_ptr) m_ptr->Release();
        m_ptr = ptr;
    }
private:
    T* m_ptr = nullptr;
};

struct DeviceFormat {
    bool isFloat = false;
    uint32_t channels = 0;
    uint32_t sampleRate = 0;
    uint32_t bitsPerSample = 0;
    uint32_t blockAlign = 0;
};

bool IsFloatSubformat(const WAVEFORMATEX* format) noexcept {
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (format->wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        return false;
    }
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
    return ext->SubFormat.Data1 == 3u &&
           ext->SubFormat.Data2 == 0u &&
           ext->SubFormat.Data3 == 0x0010u &&
           ext->SubFormat.Data4[0] == 0x80u && ext->SubFormat.Data4[1] == 0x00u &&
           ext->SubFormat.Data4[2] == 0x00u && ext->SubFormat.Data4[3] == 0xAAu &&
           ext->SubFormat.Data4[4] == 0x00u && ext->SubFormat.Data4[5] == 0x38u &&
           ext->SubFormat.Data4[6] == 0x9Bu && ext->SubFormat.Data4[7] == 0x71u;
}

bool IsPcmSubformat(const WAVEFORMATEX* format) noexcept {
    if (format->wFormatTag == WAVE_FORMAT_PCM) return true;
    if (format->wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        return false;
    }
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
    return ext->SubFormat.Data1 == 1u &&
           ext->SubFormat.Data2 == 0u &&
           ext->SubFormat.Data3 == 0x0010u &&
           ext->SubFormat.Data4[0] == 0x80u && ext->SubFormat.Data4[1] == 0x00u &&
           ext->SubFormat.Data4[2] == 0x00u && ext->SubFormat.Data4[3] == 0xAAu &&
           ext->SubFormat.Data4[4] == 0x00u && ext->SubFormat.Data4[5] == 0x38u &&
           ext->SubFormat.Data4[6] == 0x9Bu && ext->SubFormat.Data4[7] == 0x71u;
}

bool ParseDeviceFormat(const WAVEFORMATEX* format, DeviceFormat& out) noexcept {
    if (!format || format->nChannels == 0 || format->nChannels > 8 ||
        format->nSamplesPerSec == 0 || format->nBlockAlign == 0 ||
        (format->wBitsPerSample % 8u) != 0) {
        return false;
    }
    out.channels = format->nChannels;
    out.sampleRate = format->nSamplesPerSec;
    out.bitsPerSample = format->wBitsPerSample;
    out.blockAlign = format->nBlockAlign;
    const uint64_t expectedBlockAlign =
        static_cast<uint64_t>(format->nChannels) * (format->wBitsPerSample / 8u);
    if (expectedBlockAlign != format->nBlockAlign) return false;
    if (IsFloatSubformat(format)) {
        out.isFloat = true;
        return out.bitsPerSample == 32 || out.bitsPerSample == 64;
    }
    if (IsPcmSubformat(format)) {
        out.isFloat = false;
        return out.bitsPerSample == 8 || out.bitsPerSample == 16 ||
               out.bitsPerSample == 24 || out.bitsPerSample == 32;
    }
    return false;
}

class DenormalGuard {
public:
    DenormalGuard() noexcept {
#ifdef LIGHTFEATHER_AUDIO_X86_SSE
        m_previous = _mm_getcsr();
        _mm_setcsr(m_previous | 0x0040u | 0x8000u);
#endif
    }
    ~DenormalGuard() noexcept {
#ifdef LIGHTFEATHER_AUDIO_X86_SSE
        _mm_setcsr(m_previous);
#endif
    }
    DenormalGuard(const DenormalGuard&) = delete;
    DenormalGuard& operator=(const DenormalGuard&) = delete;
private:
#ifdef LIGHTFEATHER_AUDIO_X86_SSE
    unsigned int m_previous = 0;
#endif
};

} // namespace

struct Audio::Impl {
    Impl();
    ~Impl();

    AudioConfig config;
    bool initialized = false;
    std::atomic<bool> initializedFlag{ false };
    std::atomic<bool> readyFlag{ false };
    std::atomic<bool> offlineFlag{ false };
    std::atomic<bool> deviceOpenFlag{ false };
    std::atomic<uint32_t> outputSampleRate{ 0 };
    std::atomic<uint32_t> outputChannels{ 0 };
    std::atomic<uint32_t> bufferFrames{ 0 };

    mutable std::mutex errorMutex;
    std::string lastError;

    std::array<SoundSlot, kMaxSounds> sounds{};
    std::array<std::atomic<uint32_t>, kMaxSounds> removeAck{};
    uint32_t nextVoiceId = 1;

    std::vector<AudioCommand> commands;
    std::atomic<uint32_t> commandRead{ 0 };
    std::atomic<uint32_t> commandWrite{ 0 };
    std::mutex submitMutex;

    AudioListener shadowListener{};
    float shadowMasterGain = 0.8f;
    bool shadowMasterMute = false;
    AudioCompressorParams shadowCompressor{};
    std::array<BusRuntime, kAudioBusCount> shadowBuses{};

    std::vector<Voice> voices;
    std::vector<float> busBuffers;
    std::vector<float> deviceScratch;
    AudioListener runtimeListener{};
    std::array<BusRuntime, kAudioBusCount> runtimeBuses{};
    float runtimeMasterGain = 0.8f;
    float runtimeMasterCurrent = 0.8f;
    bool runtimeMasterMute = false;
    CompressorRuntime compressor{};
    float controlSmoothingCoeff = 0.0f;
    uint64_t nextVoiceSequence = 1;

    std::atomic<uint32_t> statActiveVoices{ 0 };
    std::atomic<uint64_t> statFramesRendered{ 0 };
    std::atomic<uint64_t> statDroppedCommands{ 0 };
    std::atomic<uint64_t> statDroppedVoices{ 0 };
    std::atomic<uint64_t> statStolenVoices{ 0 };
    std::atomic<uint64_t> statLimitedSamples{ 0 };
    std::atomic<float> statPeakLeft{ 0.0f };
    std::atomic<float> statPeakRight{ 0.0f };
    std::atomic<float> statRmsLeft{ 0.0f };
    std::atomic<float> statRmsRight{ 0.0f };
    std::atomic<float> statCompressionReductionDb{ 0.0f };

    std::thread audioThread;
    HANDLE stopEvent = nullptr;

    void SetError(const std::string& message);
    std::string GetError() const;
    void ResetMainState();
    bool InitializeImpl(const AudioConfig& cfg);
    void ShutdownImpl();
    bool StartOffline();
    bool StartWasapi();
    void WasapiThreadMain(std::promise<bool> startup);
    void StopWasapi();
    void CloseStopEvent();

    bool PushCommand(const AudioCommand& command);
    void DrainCommands();
    void ExecuteCommand(const AudioCommand& command);
    void UpdateCompressorCoefficients();
    void ResetVoice(Voice& voice);
    void ApplyFadeOut(Voice& voice, uint64_t fadeFrames);

    SoundId RegisterSound(SoundData* data);
    SoundId LoadFile(const wchar_t* path);
    SoundId LoadMemory(const void* bytes, size_t size);
    SoundData* FindSound(SoundId id) const;
    void ReapDestroyedSounds();
    bool DestroySoundImpl(SoundId id);

    VoiceId PlayImpl(SoundId id, AudioPlaybackParams params);
    bool UpdateVoiceImpl(VoiceId id, const AudioVoiceUpdate& update);
    bool PauseVoiceImpl(VoiceId id, bool paused);
    bool StopVoiceImpl(VoiceId id, float fadeOutMs);
    void StopAllVoicesImpl(float fadeOutMs);

    void ProcessInterleaved(float* output, size_t frames);
    void RenderBlock(float* output, uint32_t frames, BlockMetrics& metrics);
    void RenderVoice(Voice& voice, uint32_t frames, const SpatialAxes& axes,
                     float* busBuffer, BlockMetrics& metrics);
    void ProcessDeviceBuffer(DeviceFormat format, void* destination, uint32_t frames);
};

// ------------------------------------------------------------
// Audio::Impl - lifecycle, command queue and sound bank
// ------------------------------------------------------------
Audio::Impl::Impl() {
    for (auto& ack : removeAck) ack.store(0, std::memory_order_relaxed);
}

Audio::Impl::~Impl() {
    ShutdownImpl();
}

void Audio::Impl::SetError(const std::string& message) {
    std::lock_guard<std::mutex> lock(errorMutex);
    lastError = message;
}

std::string Audio::Impl::GetError() const {
    std::lock_guard<std::mutex> lock(errorMutex);
    return lastError;
}

void Audio::Impl::ResetMainState() {
    shadowListener = AudioListener{};
    shadowMasterGain = ClampFinite(config.masterGain, 0.0f, 4.0f, 0.8f);
    shadowMasterMute = config.masterMute;
    shadowCompressor = SanitizeCompressor(config.compressor);
    for (auto& bus : shadowBuses) bus = BusRuntime{};
}

bool Audio::Impl::InitializeImpl(const AudioConfig& cfg) {
    ShutdownImpl();

    config = cfg;
    config.sampleRate = cfg.sampleRate >= 1000u && cfg.sampleRate <= 384000u
        ? cfg.sampleRate : kDefaultSampleRate;
    config.maxVoices = std::clamp(cfg.maxVoices, 1u, 256u);
    config.maxCommands = std::clamp(cfg.maxCommands, 32u, 16384u);
    config.bufferDurationMs = std::clamp(cfg.bufferDurationMs, 10u, 200u);
    config.masterGain = ClampFinite(cfg.masterGain, 0.0f, 4.0f, 0.8f);
    config.masterMute = cfg.masterMute;
    config.compressor = SanitizeCompressor(cfg.compressor);
    if (config.backend != AudioBackend::Auto && config.backend != AudioBackend::Offline) {
        config.backend = AudioBackend::Auto;
    }

    SetError({});
    sounds.fill(SoundSlot{});
    for (auto& ack : removeAck) ack.store(0, std::memory_order_relaxed);
    nextVoiceId = 1;
    nextVoiceSequence = 1;

    commands.assign(static_cast<size_t>(config.maxCommands) + 1u, AudioCommand{});
    commandRead.store(0, std::memory_order_relaxed);
    commandWrite.store(0, std::memory_order_relaxed);

    voices.assign(config.maxVoices, Voice{});
    busBuffers.assign(static_cast<size_t>(kAudioBusCount) * kMixBlockFrames * 2u, 0.0f);
    deviceScratch.clear();

    ResetMainState();
    runtimeListener = shadowListener;
    runtimeMasterGain = shadowMasterGain;
    runtimeMasterMute = shadowMasterMute;
    runtimeMasterCurrent = runtimeMasterMute ? 0.0f : runtimeMasterGain;
    runtimeBuses = shadowBuses;
    for (auto& bus : runtimeBuses) {
        bus.currentGain = bus.gain;
    }
    outputSampleRate.store(config.sampleRate);
    outputChannels.store(2);
    bufferFrames.store(0);
    compressor = CompressorRuntime{};
    compressor.enabled = shadowCompressor.enabled;
    compressor.thresholdDb = shadowCompressor.thresholdDb;
    compressor.ratio = shadowCompressor.ratio;
    compressor.attackMs = shadowCompressor.attackMs;
    compressor.releaseMs = shadowCompressor.releaseMs;
    compressor.kneeDb = shadowCompressor.kneeDb;
    compressor.makeupLinear = DbToLinear(shadowCompressor.makeupDb);
    compressor.envelope = 1.0f;
    compressor.makeupCurrent = compressor.enabled ? compressor.makeupLinear : 1.0f;
    controlSmoothingCoeff = 1.0f - std::exp(
        -1.0f / ((static_cast<float>(std::max(config.sampleRate, 1000u)) * 0.001f) *
                 kControlSmoothingMs));
    UpdateCompressorCoefficients();

    statActiveVoices.store(0);
    statFramesRendered.store(0);
    statDroppedCommands.store(0);
    statDroppedVoices.store(0);
    statStolenVoices.store(0);
    statLimitedSamples.store(0);
    statPeakLeft.store(0.0f);
    statPeakRight.store(0.0f);
    statRmsLeft.store(0.0f);
    statRmsRight.store(0.0f);
    statCompressionReductionDb.store(0.0f);

    if (config.backend == AudioBackend::Offline) {
        return StartOffline();
    }
    return StartWasapi();
}

void Audio::Impl::ShutdownImpl() {
    StopWasapi();
    CloseStopEvent();

    for (auto& slot : sounds) {
        delete slot.data;
        slot = SoundSlot{};
    }
    for (auto& ack : removeAck) ack.store(0, std::memory_order_relaxed);
    commands.clear();
    voices.clear();
    busBuffers.clear();
    deviceScratch.clear();
    commandRead.store(0, std::memory_order_relaxed);
    commandWrite.store(0, std::memory_order_relaxed);
    readyFlag.store(false, std::memory_order_release);
    offlineFlag.store(false, std::memory_order_release);
    deviceOpenFlag.store(false, std::memory_order_release);
    initializedFlag.store(false, std::memory_order_release);
    initialized = false;
}

bool Audio::Impl::StartOffline() {
    if (config.sampleRate < 1000u || config.sampleRate > 384000u) {
        SetError("invalid offline audio sample rate");
        return false;
    }
    outputSampleRate.store(config.sampleRate, std::memory_order_relaxed);
    outputChannels.store(2u, std::memory_order_relaxed);
    bufferFrames.store(0u, std::memory_order_relaxed);
    deviceOpenFlag.store(false, std::memory_order_release);
    offlineFlag.store(true, std::memory_order_release);
    initialized = true;
    initializedFlag.store(true, std::memory_order_release);
    readyFlag.store(true, std::memory_order_release);
    return true;
}

bool Audio::Impl::PushCommand(const AudioCommand& command) {
    std::lock_guard<std::mutex> lock(submitMutex);
    if (!readyFlag.load(std::memory_order_acquire) || commands.empty()) return false;

    const uint32_t capacity = static_cast<uint32_t>(commands.size());
    const uint32_t write = commandWrite.load(std::memory_order_relaxed);
    const uint32_t next = (write + 1u) % capacity;
    if (next == commandRead.load(std::memory_order_acquire)) {
        statDroppedCommands.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    commands[write] = command;
    commandWrite.store(next, std::memory_order_release);
    return true;
}

void Audio::Impl::DrainCommands() {
    const uint32_t capacity = static_cast<uint32_t>(commands.size());
    if (capacity == 0) return;
    for (;;) {
        const uint32_t read = commandRead.load(std::memory_order_relaxed);
        if (read == commandWrite.load(std::memory_order_acquire)) break;
        const AudioCommand command = commands[read];
        commandRead.store((read + 1u) % capacity, std::memory_order_release);
        ExecuteCommand(command);
    }
}

void Audio::Impl::ResetVoice(Voice& voice) {
    voice = Voice{};
}

void Audio::Impl::ApplyFadeOut(Voice& voice, uint64_t fadeFrames) {
    if (!voice.active) return;
    if (fadeFrames == 0) {
        ResetVoice(voice);
        return;
    }
    voice.paused = false;
    if (!voice.fadingOut) {
        voice.fadingOut = true;
        voice.fadeOutTotal = fadeFrames;
        voice.fadeOutRemaining = fadeFrames;
        return;
    }
    if (voice.fadeOutRemaining == 0) {
        ResetVoice(voice);
        return;
    }
    if (fadeFrames >= voice.fadeOutRemaining) return;

    const float currentRatio = static_cast<float>(voice.fadeOutRemaining) /
        static_cast<float>(voice.fadeOutTotal);
    const float neededTotal = static_cast<float>(fadeFrames) /
        (std::max)(currentRatio, 1.0e-6f);
    const uint64_t newTotal = static_cast<uint64_t>(
        std::ceil(static_cast<double>(neededTotal)));
    voice.fadeOutRemaining = fadeFrames;
    voice.fadeOutTotal = (std::max)(fadeFrames, newTotal);
}

void Audio::Impl::UpdateCompressorCoefficients() {
    const float sampleRate = static_cast<float>(std::max(outputSampleRate.load(), 1u));
    const auto coefficient = [sampleRate](float ms) noexcept {
        if (ms <= 0.0f) return 1.0f;
        return 1.0f - std::exp(-1.0f / (sampleRate * ms * 0.001f));
    };
    compressor.attackCoeff = coefficient(compressor.attackMs);
    compressor.releaseCoeff = coefficient(compressor.releaseMs);
}

void Audio::Impl::ExecuteCommand(const AudioCommand& command) {
    switch (command.type) {
    case CommandType::Play: {
        if (!command.sound || command.sound->frames == 0) return;
        Voice* target = nullptr;
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        int32_t lowestPriority = std::numeric_limits<int32_t>::max();
        for (auto& voice : voices) {
            if (!voice.active) {
                target = &voice;
                break;
            }
            if (!target || voice.priority < lowestPriority ||
                (voice.priority == lowestPriority && voice.sequence < oldest)) {
                target = &voice;
                lowestPriority = voice.priority;
                oldest = voice.sequence;
            }
        }
        if (!target) return;
        if (target->active && command.playback.priority < target->priority) {
            statDroppedVoices.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (target->active) statStolenVoices.fetch_add(1, std::memory_order_relaxed);

        ResetVoice(*target);
        const AudioPlaybackParams& p = command.playback;
        target->active = true;
        target->id = command.id;
        target->sequence = nextVoiceSequence++;
        target->sound = command.sound;
        target->gain = p.gain;
        target->pitch = p.pitch;
        target->pan = p.pan;
        target->spatialBlend = p.spatialBlend;
        target->loop = p.loop;
        target->priority = p.priority;
        target->bus = p.bus;
        target->position = p.position;
        target->velocity = p.velocity;
        target->minDistance = p.minDistance;
        target->maxDistance = p.maxDistance;
        target->rolloff = p.rolloff;
        target->rolloffMode = p.rolloffMode;
        target->occlusion = p.occlusion;
        target->dopplerStrength = p.dopplerStrength;
        const float rate = static_cast<float>(outputSampleRate.load());
        target->fadeInTotal = static_cast<uint64_t>(
            std::llround(static_cast<double>(p.fadeInMs) * rate * 0.001));
        target->fadeInRemaining = target->fadeInTotal;
        return;
    }
    case CommandType::UpdateVoice: {
        for (auto& voice : voices) {
            if (!voice.active || voice.id != command.id) continue;
            const AudioVoiceUpdate& u = command.update;
            if (u.fields & AudioVoiceUpdate::Gain) voice.gain = u.gain;
            if (u.fields & AudioVoiceUpdate::Pitch) voice.pitch = u.pitch;
            if (u.fields & AudioVoiceUpdate::Pan) voice.pan = u.pan;
            if (u.fields & AudioVoiceUpdate::SpatialBlend) voice.spatialBlend = u.spatialBlend;
            if (u.fields & AudioVoiceUpdate::Position) voice.position = u.position;
            if (u.fields & AudioVoiceUpdate::Velocity) voice.velocity = u.velocity;
            if (u.fields & AudioVoiceUpdate::Distances) {
                voice.minDistance = u.minDistance;
                voice.maxDistance = u.maxDistance;
            }
            if (u.fields & AudioVoiceUpdate::Rolloff) voice.rolloff = u.rolloff;
            if (u.fields & AudioVoiceUpdate::Occlusion) voice.occlusion = u.occlusion;
            if (u.fields & AudioVoiceUpdate::Doppler) voice.dopplerStrength = u.dopplerStrength;
            return;
        }
        return;
    }
    case CommandType::PauseVoice: {
        for (auto& voice : voices) {
            if (voice.active && voice.id == command.id) {
                voice.paused = command.flag;
                return;
            }
        }
        return;
    }
    case CommandType::StopVoice: {
        const uint64_t fadeFrames = static_cast<uint64_t>(
            std::llround(static_cast<double>(command.scalar) * outputSampleRate.load() * 0.001));
        for (auto& voice : voices) {
            if (!voice.active || voice.id != command.id) continue;
            ApplyFadeOut(voice, fadeFrames);
            return;
        }
        return;
    }
    case CommandType::StopAllVoices: {
        const uint64_t fadeFrames = static_cast<uint64_t>(
            std::llround(static_cast<double>(command.scalar) * outputSampleRate.load() * 0.001));
        for (auto& voice : voices) {
            if (!voice.active) continue;
            ApplyFadeOut(voice, fadeFrames);
        }
        return;
    }
    case CommandType::SetListener:
        runtimeListener = command.listener;
        return;
    case CommandType::SetMasterGain:
        runtimeMasterGain = command.scalar;
        return;
    case CommandType::SetMasterMute:
        runtimeMasterMute = command.flag;
        return;
    case CommandType::SetBusGain:
        if (command.slot > kMasterBus && command.slot < kAudioBusCount) {
            runtimeBuses[command.slot].gain = command.scalar;
        }
        return;
    case CommandType::SetBusMute:
        if (command.slot > kMasterBus && command.slot < kAudioBusCount) {
            runtimeBuses[command.slot].muted = command.flag;
        }
        return;
    case CommandType::SetBusSolo:
        if (command.slot > kMasterBus && command.slot < kAudioBusCount) {
            runtimeBuses[command.slot].soloed = command.flag;
        }
        return;
    case CommandType::ClearBusSolo:
        for (uint32_t i = 1; i < kAudioBusCount; ++i) runtimeBuses[i].soloed = false;
        return;
    case CommandType::SetCompressor:
        compressor.enabled = command.compressor.enabled;
        compressor.thresholdDb = command.compressor.thresholdDb;
        compressor.ratio = command.compressor.ratio;
        compressor.attackMs = command.compressor.attackMs;
        compressor.releaseMs = command.compressor.releaseMs;
        compressor.kneeDb = command.compressor.kneeDb;
        compressor.makeupLinear = DbToLinear(command.compressor.makeupDb);
        UpdateCompressorCoefficients();
        return;
    case CommandType::RemoveSound:
        for (auto& voice : voices) {
            if (voice.active && voice.sound == command.sound) ResetVoice(voice);
        }
        if (command.slot < kMaxSounds) {
            removeAck[command.slot].store(command.soundToken, std::memory_order_release);
        }
        return;
    }
}

SoundData* Audio::Impl::FindSound(SoundId id) const {
    if (id == Audio::InvalidSound) return nullptr;
    const uint32_t rawSlot = id & 0xFFFFu;
    const uint16_t generation = static_cast<uint16_t>(id >> 16);
    if (rawSlot == 0 || rawSlot > kMaxSounds) return nullptr;
    const SoundSlot& slot = sounds[rawSlot - 1u];
    if (!slot.alive || slot.destroyPending || slot.generation != generation) return nullptr;
    return slot.data;
}

void Audio::Impl::ReapDestroyedSounds() {
    for (uint32_t i = 0; i < kMaxSounds; ++i) {
        SoundSlot& slot = sounds[i];
        if (!slot.destroyPending || !slot.data) continue;
        const SoundId token = (static_cast<SoundId>(slot.generation) << 16) | (i + 1u);
        if (removeAck[i].load(std::memory_order_acquire) != token) continue;
        delete slot.data;
        slot.data = nullptr;
        slot.alive = false;
        slot.destroyPending = false;
        slot.generation = static_cast<uint16_t>(slot.generation == 0xFFFFu
            ? 1u : slot.generation + 1u);
        removeAck[i].store(0, std::memory_order_relaxed);
    }
}

SoundId Audio::Impl::RegisterSound(SoundData* data) {
    ReapDestroyedSounds();
    if (!data || data->frames == 0 || data->channels == 0 || data->samples.empty()) {
        delete data;
        return Audio::InvalidSound;
    }
    for (uint32_t i = 0; i < kMaxSounds; ++i) {
        SoundSlot& slot = sounds[i];
        if (slot.data || slot.destroyPending) continue;
        if (slot.generation == 0) slot.generation = 1;
        slot.data = data;
        slot.alive = true;
        slot.destroyPending = false;
        removeAck[i].store(0, std::memory_order_relaxed);
        return (static_cast<SoundId>(slot.generation) << 16) | (i + 1u);
    }
    delete data;
    SetError("sound bank is full");
    return Audio::InvalidSound;
}

SoundId Audio::Impl::LoadMemory(const void* bytes, size_t size) {
    ReapDestroyedSounds();
    audio_detail::DecodedWave decoded;
    std::string error;
    if (!audio_detail::DecodeWav(bytes, size, decoded, error)) {
        SetError(error);
        return Audio::InvalidSound;
    }
    auto* data = new (std::nothrow) SoundData();
    if (!data) {
        SetError("out of memory while loading WAV");
        return Audio::InvalidSound;
    }
    data->sampleRate = decoded.sampleRate;
    data->channels = decoded.channels;
    data->frames = decoded.frames;
    data->samples = std::move(decoded.samples);
    return RegisterSound(data);
}

SoundId Audio::Impl::LoadFile(const wchar_t* path) {
    if (!path || !*path) {
        SetError("empty WAV path");
        return Audio::InvalidSound;
    }
    FILE* file = _wfopen(path, L"rb");
    if (!file) {
        SetError("unable to open WAV file");
        return Audio::InvalidSound;
    }
    if (_fseeki64(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        SetError("unable to seek WAV file");
        return Audio::InvalidSound;
    }
    const __int64 length = _ftelli64(file);
    constexpr __int64 kMaxFileBytes = 512ll * 1024ll * 1024ll;
    if (length <= 0 || length > kMaxFileBytes || _fseeki64(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        SetError(length > kMaxFileBytes ? "WAV file is too large" : "invalid WAV file size");
        return Audio::InvalidSound;
    }
    std::vector<uint8_t> bytes;
    try {
        bytes.resize(static_cast<size_t>(length));
    } catch (...) {
        std::fclose(file);
        SetError("out of memory while loading WAV");
        return Audio::InvalidSound;
    }
    const size_t read = std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    if (read != bytes.size()) {
        SetError("unable to read WAV file");
        return Audio::InvalidSound;
    }
    return LoadMemory(bytes.data(), bytes.size());
}

bool Audio::Impl::DestroySoundImpl(SoundId id) {
    ReapDestroyedSounds();
    SoundData* data = FindSound(id);
    if (!data) return false;
    const uint32_t rawSlot = id & 0xFFFFu;
    const uint32_t slotIndex = rawSlot - 1u;
    AudioCommand command;
    command.type = CommandType::RemoveSound;
    command.slot = slotIndex;
    command.soundToken = id;
    command.sound = data;
    if (!PushCommand(command)) return false;
    sounds[slotIndex].alive = false;
    sounds[slotIndex].destroyPending = true;
    return true;
}

VoiceId Audio::Impl::PlayImpl(SoundId id, AudioPlaybackParams params) {
    ReapDestroyedSounds();
    SoundData* data = FindSound(id);
    if (!data || !readyFlag.load(std::memory_order_acquire)) return Audio::InvalidVoice;
    params = SanitizePlayback(params);
    if (!IsValidBus(params.bus)) return Audio::InvalidVoice;

    VoiceId voiceId = nextVoiceId++;
    if (nextVoiceId == 0) nextVoiceId = 1;
    if (voiceId == 0) voiceId = nextVoiceId++;

    AudioCommand command;
    command.type = CommandType::Play;
    command.id = voiceId;
    command.sound = data;
    command.playback = params;
    if (!PushCommand(command)) return Audio::InvalidVoice;
    return voiceId;
}

bool Audio::Impl::UpdateVoiceImpl(VoiceId id, const AudioVoiceUpdate& raw) {
    if (id == Audio::InvalidVoice || !readyFlag.load(std::memory_order_acquire)) return false;
    AudioVoiceUpdate u = raw;
    u.fields &= AudioVoiceUpdate::All;
    if (u.fields & AudioVoiceUpdate::Gain) {
        u.gain = ClampFinite(u.gain, 0.0f, 8.0f, 1.0f);
    }
    if (u.fields & AudioVoiceUpdate::Pitch) {
        u.pitch = ClampFinite(u.pitch, 0.25f, 4.0f, 1.0f);
    }
    if (u.fields & AudioVoiceUpdate::Pan) {
        u.pan = ClampFinite(u.pan, -1.0f, 1.0f, 0.0f);
    }
    if (u.fields & AudioVoiceUpdate::SpatialBlend) {
        u.spatialBlend = ClampFinite(u.spatialBlend, 0.0f, 1.0f, 0.0f);
    }
    if (u.fields & AudioVoiceUpdate::Position) u.position = SanitizeVec(u.position);
    if (u.fields & AudioVoiceUpdate::Velocity) u.velocity = SanitizeVec(u.velocity);
    if (u.fields & AudioVoiceUpdate::Distances) {
        u.minDistance = ClampFinite(u.minDistance, 0.001f, 100000.0f, 1.0f);
        u.maxDistance = ClampFinite(u.maxDistance, u.minDistance, 100000.0f,
                                    (std::max)(u.minDistance, 50.0f));
    }
    if (u.fields & AudioVoiceUpdate::Rolloff) {
        u.rolloff = ClampFinite(u.rolloff, 0.0f, 100.0f, 1.0f);
    }
    if (u.fields & AudioVoiceUpdate::Occlusion) {
        u.occlusion = ClampFinite(u.occlusion, 0.0f, 1.0f, 0.0f);
    }
    if (u.fields & AudioVoiceUpdate::Doppler) {
        u.dopplerStrength = ClampFinite(u.dopplerStrength, 0.0f, 4.0f, 1.0f);
    }

    AudioCommand command;
    command.type = CommandType::UpdateVoice;
    command.id = id;
    command.update = u;
    return PushCommand(command);
}

bool Audio::Impl::PauseVoiceImpl(VoiceId id, bool paused) {
    if (id == Audio::InvalidVoice || !readyFlag.load(std::memory_order_acquire)) return false;
    AudioCommand command;
    command.type = CommandType::PauseVoice;
    command.id = id;
    command.flag = paused;
    return PushCommand(command);
}

bool Audio::Impl::StopVoiceImpl(VoiceId id, float fadeOutMs) {
    if (id == Audio::InvalidVoice || !readyFlag.load(std::memory_order_acquire)) return false;
    AudioCommand command;
    command.type = CommandType::StopVoice;
    command.id = id;
    command.scalar = ClampFinite(fadeOutMs, 0.0f, 600000.0f, 0.0f);
    return PushCommand(command);
}

void Audio::Impl::StopAllVoicesImpl(float fadeOutMs) {
    if (!readyFlag.load(std::memory_order_acquire)) return;
    AudioCommand command;
    command.type = CommandType::StopAllVoices;
    command.scalar = ClampFinite(fadeOutMs, 0.0f, 600000.0f, 0.0f);
    PushCommand(command);
}

// ------------------------------------------------------------
// Realtime mixer, spatializer, compressor and limiter
// ------------------------------------------------------------
void Audio::Impl::RenderVoice(Voice& voice, uint32_t frames, const SpatialAxes& axes,
                              float* busBuffer, BlockMetrics& metrics) {
    (void)metrics;
    const SoundData* sound = voice.sound;
    if (!sound || sound->frames == 0 || frames == 0) {
        ResetVoice(voice);
        return;
    }

    const float outputRate = static_cast<float>(outputSampleRate.load(std::memory_order_relaxed));
    if (!(outputRate > 0.0f)) return;

    const AudioVec3 relative = voice.position - axes.listenerPosition;
    const float distance = Length(relative);

    float attenuation = 1.0f;
    if (voice.spatialBlend > 0.0f) {
        switch (voice.rolloffMode) {
        case AudioRolloff::None:
            attenuation = 1.0f;
            break;
        case AudioRolloff::InverseDistance:
            if (distance <= voice.minDistance) attenuation = 1.0f;
            else if (distance >= voice.maxDistance) attenuation = 0.0f;
            else attenuation = voice.minDistance /
                (voice.minDistance + voice.rolloff * (distance - voice.minDistance));
            break;
        case AudioRolloff::Linear:
            if (distance <= voice.minDistance) attenuation = 1.0f;
            else if (distance >= voice.maxDistance || voice.maxDistance <= voice.minDistance) {
                attenuation = 0.0f;
            } else {
                attenuation = (voice.maxDistance - distance) /
                              (voice.maxDistance - voice.minDistance);
            }
            break;
        case AudioRolloff::Exponential:
            if (distance <= voice.minDistance) attenuation = 1.0f;
            else if (distance >= voice.maxDistance || voice.maxDistance <= voice.minDistance) {
                attenuation = 0.0f;
            } else {
                attenuation = std::pow(1.0f - (distance - voice.minDistance) /
                    (voice.maxDistance - voice.minDistance), voice.rolloff);
            }
            break;
        }
        attenuation = ClampFinite(attenuation, 0.0f, 1.0f, 0.0f);
    }

    float pan3D = 0.0f;
    if (voice.spatialBlend > 0.0f && distance > 1.0e-6f) {
        pan3D = ClampFinite(Dot(relative, axes.right) / distance, -1.0f, 1.0f, 0.0f);
    }

    float dopplerFactor = 1.0f;
    if (voice.spatialBlend > 0.0f && voice.dopplerStrength > 0.0f && distance > 1.0e-6f) {
        const AudioVec3 direction{ relative.x / distance, relative.y / distance,
                                   relative.z / distance };
        const AudioVec3 relativeVelocity = (voice.velocity - axes.listenerVelocity) *
                                           axes.worldScale;
        const float radial = Dot(relativeVelocity, direction);
        const float denominator = (std::max)(kSpeedOfSound * 0.25f,
                                             kSpeedOfSound + radial);
        const float base = kSpeedOfSound / denominator;
        dopplerFactor = ClampFinite(
            std::pow(base, voice.dopplerStrength * voice.spatialBlend), 0.5f, 2.0f, 1.0f);
    }

    float pan2D = voice.pan;
    float left2DGain = 0.0f;
    float right2DGain = 0.0f;
    if (sound->channels == 1) {
        const float angle = (pan2D + 1.0f) * kQuarterPi;
        left2DGain = std::cos(angle);
        right2DGain = std::sin(angle);
    } else {
        left2DGain = pan2D > 0.0f ? 1.0f - pan2D : 1.0f;
        right2DGain = pan2D < 0.0f ? 1.0f + pan2D : 1.0f;
    }

    const float spatialAngle = (pan3D + 1.0f) * kQuarterPi;
    const float left3DGain = std::cos(spatialAngle) * attenuation;
    const float right3DGain = std::sin(spatialAngle) * attenuation;

    const float blend = voice.spatialBlend;
    float weight2D = 1.0f;
    float weight3D = 0.0f;
    if (blend >= 1.0f) {
        weight2D = 0.0f;
        weight3D = 1.0f;
    } else if (blend > 0.0f) {
        weight2D = 1.0f - blend;
        weight3D = blend;
    }

    const float filterAmount = voice.occlusion * blend;
    float filterCoeff = 0.0f;
    if (filterAmount > 0.0f) {
        const float cutoff = 20000.0f * std::pow(0.025f, filterAmount);
        filterCoeff = ClampFinite(
            std::exp(-2.0f * kPi * cutoff / outputRate), 0.0f, 0.9999f, 0.0f);
    }

    const double sourceRate = static_cast<double>(sound->sampleRate);
    double step = (sourceRate / static_cast<double>(outputRate)) *
                  static_cast<double>(voice.pitch) * static_cast<double>(dopplerFactor);
    if (!std::isfinite(step) || step <= 0.0) return;

    const uint32_t channels = sound->channels;
    const uint64_t frameCount = sound->frames;
    const float* samples = sound->samples.data();
    const float gain = voice.gain;
    const bool loop = voice.loop;

    for (uint32_t i = 0; i < frames; ++i) {
        if (voice.cursor >= static_cast<double>(frameCount)) {
            if (loop) voice.cursor = std::fmod(voice.cursor, static_cast<double>(frameCount));
            else {
                ResetVoice(voice);
                return;
            }
        }
        if (voice.cursor < 0.0) voice.cursor = 0.0;

        const uint64_t i0 = static_cast<uint64_t>(voice.cursor);
        uint64_t i1 = i0 + 1u;
        if (i1 >= frameCount) i1 = loop ? 0u : frameCount - 1u;
        const float t = static_cast<float>(voice.cursor - static_cast<double>(i0));

        const float* frame0 = samples + static_cast<size_t>(i0) * channels;
        const float* frame1 = samples + static_cast<size_t>(i1) * channels;

        float sourceLeft = 0.0f;
        float sourceRight = 0.0f;
        float mono = 0.0f;
        if (channels == 1) {
            const float value = frame0[0] + (frame1[0] - frame0[0]) * t;
            mono = value;
            sourceLeft = value * left2DGain;
            sourceRight = value * right2DGain;
        } else {
            const float first = frame0[0] + (frame1[0] - frame0[0]) * t;
            const float second = frame0[1] + (frame1[1] - frame0[1]) * t;
            sourceLeft = first * left2DGain;
            sourceRight = second * right2DGain;
            if (channels == 2) {
                mono = (first + second) * 0.5f;
            } else {
                float sum = first + second;
                for (uint32_t ch = 2; ch < channels; ++ch) {
                    sum += frame0[ch] + (frame1[ch] - frame0[ch]) * t;
                }
                mono = sum / static_cast<float>(channels);
            }
        }

        voice.filterState = filterCoeff * voice.filterState +
                            (1.0f - filterCoeff) * mono;
        const float spatialLeft = voice.filterState * left3DGain;
        const float spatialRight = voice.filterState * right3DGain;

        float envelope = gain;
        if (voice.fadeInTotal > 0 && voice.fadeInRemaining > 0) {
            envelope *= static_cast<float>(voice.fadeInTotal - voice.fadeInRemaining + 1u) /
                        static_cast<float>(voice.fadeInTotal);
        }
        if (voice.fadingOut && voice.fadeOutTotal > 0) {
            envelope *= static_cast<float>(voice.fadeOutRemaining) /
                        static_cast<float>(voice.fadeOutTotal);
        }

        float outLeft = (weight2D * sourceLeft + weight3D * spatialLeft) * envelope;
        float outRight = (weight2D * sourceRight + weight3D * spatialRight) * envelope;
        if (!std::isfinite(outLeft)) outLeft = 0.0f;
        if (!std::isfinite(outRight)) outRight = 0.0f;
        busBuffer[static_cast<size_t>(i) * 2u] += outLeft;
        busBuffer[static_cast<size_t>(i) * 2u + 1u] += outRight;

        if (voice.fadeInRemaining > 0) --voice.fadeInRemaining;
        bool finished = false;
        if (voice.fadingOut) {
            if (voice.fadeOutRemaining > 0) --voice.fadeOutRemaining;
            if (voice.fadeOutRemaining == 0) finished = true;
        }

        voice.cursor += step;
        if (voice.cursor >= static_cast<double>(frameCount)) {
            if (loop) voice.cursor = std::fmod(voice.cursor, static_cast<double>(frameCount));
            else finished = true;
        }
        if (finished) {
            ResetVoice(voice);
            return;
        }
    }
}

void Audio::Impl::RenderBlock(float* output, uint32_t frames, BlockMetrics& metrics) {
    if (!output || frames == 0 || frames > kMixBlockFrames) return;

    for (uint32_t bus = 0; bus < kAudioBusCount; ++bus) {
        float* buffer = busBuffers.data() + static_cast<size_t>(bus) * kMixBlockFrames * 2u;
        std::fill_n(buffer, static_cast<size_t>(frames) * 2u, 0.0f);
    }

    SpatialAxes axes;
    axes.listenerPosition = runtimeListener.position;
    axes.listenerVelocity = runtimeListener.velocity;
    axes.worldScale = runtimeListener.worldScale;
    const AudioVec3 forward = Normalize(runtimeListener.forward, { 0.0f, 0.0f, 1.0f });
    const AudioVec3 up = Normalize(runtimeListener.up, { 0.0f, 1.0f, 0.0f });
    axes.right = Normalize(Cross(up, forward), { 1.0f, 0.0f, 0.0f });

    for (auto& voice : voices) {
        if (!voice.active || voice.paused) continue;
        const uint32_t bus = static_cast<uint32_t>(voice.bus);
        if (bus >= kAudioBusCount) continue;
        float* buffer = busBuffers.data() + static_cast<size_t>(bus) * kMixBlockFrames * 2u;
        RenderVoice(voice, frames, axes, buffer, metrics);
    }

    bool anySolo = false;
    for (uint32_t bus = 1; bus < kAudioBusCount; ++bus) {
        if (runtimeBuses[bus].soloed) anySolo = true;
    }

    float* master = busBuffers.data();
    for (uint32_t bus = 1; bus < kAudioBusCount; ++bus) {
        BusRuntime& state = runtimeBuses[bus];
        const float target = (state.muted || (anySolo && !state.soloed)) ? 0.0f : state.gain;
        float current = state.currentGain;
        const float* source = busBuffers.data() +
                              static_cast<size_t>(bus) * kMixBlockFrames * 2u;
        if (current == target) {
            for (uint32_t i = 0; i < frames * 2u; ++i) master[i] += source[i] * current;
        } else {
            for (uint32_t i = 0; i < frames; ++i) {
                current += (target - current) * controlSmoothingCoeff;
                if (std::fabs(target - current) < 1.0e-7f) current = target;
                master[static_cast<size_t>(i) * 2u] +=
                    source[static_cast<size_t>(i) * 2u] * current;
                master[static_cast<size_t>(i) * 2u + 1u] +=
                    source[static_cast<size_t>(i) * 2u + 1u] * current;
            }
        }
        state.currentGain = current;
    }

    const float masterTarget = runtimeMasterMute ? 0.0f : runtimeMasterGain;
    float masterCurrent = runtimeMasterCurrent;
    for (uint32_t i = 0; i < frames; ++i) {
        const float inLeft = master[static_cast<size_t>(i) * 2u];
        const float inRight = master[static_cast<size_t>(i) * 2u + 1u];

        float compressorGain = compressor.envelope;
        if (compressor.enabled) {
            const float peak = (std::max)(std::fabs(inLeft), std::fabs(inRight));
            const float levelDb = 20.0f * std::log10((std::max)(peak, kEpsilon));
            const float over = levelDb - compressor.thresholdDb;
            const float slope = 1.0f - 1.0f / compressor.ratio;
            float reductionDb = 0.0f;
            if (compressor.kneeDb > 0.0f &&
                over > -compressor.kneeDb * 0.5f && over < compressor.kneeDb * 0.5f) {
                const float x = over + compressor.kneeDb * 0.5f;
                reductionDb = slope * (x * x) / (2.0f * compressor.kneeDb);
            } else if (over >= compressor.kneeDb * 0.5f) {
                reductionDb = slope * over;
            }
            const float desired = DbToLinear(-reductionDb);
            const float coeff = desired < compressor.envelope
                ? compressor.attackCoeff : compressor.releaseCoeff;
            compressor.envelope += (desired - compressor.envelope) * coeff;
            compressor.envelope = ClampFinite(compressor.envelope, 1.0e-4f, 1.0f, 1.0f);
            metrics.maxGainReductionDb = (std::max)(
                metrics.maxGainReductionDb,
                -20.0f * std::log10((std::max)(compressor.envelope, 1.0e-4f)));
        } else {
            compressor.envelope += (1.0f - compressor.envelope) * compressor.releaseCoeff;
            if (std::fabs(1.0f - compressor.envelope) < 1.0e-6f) compressor.envelope = 1.0f;
        }

        const float makeupTarget = compressor.enabled ? compressor.makeupLinear : 1.0f;
        compressor.makeupCurrent +=
            (makeupTarget - compressor.makeupCurrent) * compressor.releaseCoeff;
        compressorGain = compressor.envelope * compressor.makeupCurrent;

        if (masterCurrent != masterTarget) {
            masterCurrent += (masterTarget - masterCurrent) * controlSmoothingCoeff;
            if (std::fabs(masterTarget - masterCurrent) < 1.0e-7f) masterCurrent = masterTarget;
        }

        float left = inLeft * compressorGain * masterCurrent;
        float right = inRight * compressorGain * masterCurrent;

        const auto limitSample = [&metrics](float sample) noexcept {
            const float magnitude = std::fabs(sample);
            if (magnitude <= kLimiterThreshold) return sample;
            ++metrics.limitedSamples;
            const float shaped = kLimiterThreshold +
                (1.0f - kLimiterThreshold) *
                std::tanh((magnitude - kLimiterThreshold) / (1.0f - kLimiterThreshold));
            return std::copysign(shaped, sample);
        };
        left = limitSample(left);
        right = limitSample(right);

        output[static_cast<size_t>(i) * 2u] = left;
        output[static_cast<size_t>(i) * 2u + 1u] = right;
        const float absLeft = std::fabs(left);
        const float absRight = std::fabs(right);
        metrics.peakLeft = (std::max)(metrics.peakLeft, absLeft);
        metrics.peakRight = (std::max)(metrics.peakRight, absRight);
        metrics.sumSqLeft += static_cast<double>(left) * left;
        metrics.sumSqRight += static_cast<double>(right) * right;
    }
    runtimeMasterCurrent = masterCurrent;
}

void Audio::Impl::ProcessInterleaved(float* output, size_t frames) {
    if (!output || frames == 0) return;
    DenormalGuard denormals;

    BlockMetrics metrics;
    float* destination = output;
    size_t remaining = frames;
    while (remaining > 0) {
        const uint32_t chunk = static_cast<uint32_t>(
            (std::min)(remaining, static_cast<size_t>(kMixBlockFrames)));
        DrainCommands();
        RenderBlock(destination, chunk, metrics);
        destination += static_cast<size_t>(chunk) * 2u;
        remaining -= chunk;
    }

    uint32_t active = 0;
    for (const auto& voice : voices) if (voice.active) ++active;
    statActiveVoices.store(active, std::memory_order_relaxed);
    statFramesRendered.fetch_add(static_cast<uint64_t>(frames), std::memory_order_relaxed);
    statLimitedSamples.fetch_add(metrics.limitedSamples, std::memory_order_relaxed);
    statPeakLeft.store(metrics.peakLeft, std::memory_order_relaxed);
    statPeakRight.store(metrics.peakRight, std::memory_order_relaxed);
    const double invFrames = 1.0 / static_cast<double>(frames);
    statRmsLeft.store(static_cast<float>(std::sqrt(metrics.sumSqLeft * invFrames)),
                      std::memory_order_relaxed);
    statRmsRight.store(static_cast<float>(std::sqrt(metrics.sumSqRight * invFrames)),
                       std::memory_order_relaxed);
    statCompressionReductionDb.store(metrics.maxGainReductionDb,
                                     std::memory_order_relaxed);
}

void Audio::Impl::ProcessDeviceBuffer(DeviceFormat format, void* destination, uint32_t frames) {
    if (!destination || frames == 0 || format.channels == 0 ||
        deviceScratch.size() < static_cast<size_t>(frames) * 2u) {
        return;
    }
    ProcessInterleaved(deviceScratch.data(), frames);
    auto* base = static_cast<uint8_t*>(destination);

    if (format.isFloat && format.bitsPerSample == 32u && format.channels == 2u) {
        auto* out = reinterpret_cast<float*>(destination);
        for (uint32_t i = 0; i < frames * 2u; ++i) out[i] = deviceScratch[i];
        return;
    }

    const float limitLow = -1.0f;
    const float limitHigh = 1.0f;
    for (uint32_t i = 0; i < frames; ++i) {
        const float left = std::clamp(deviceScratch[static_cast<size_t>(i) * 2u],
                                      limitLow, limitHigh);
        const float right = std::clamp(deviceScratch[static_cast<size_t>(i) * 2u + 1u],
                                       limitLow, limitHigh);
        uint8_t* row = base + static_cast<size_t>(i) * format.blockAlign;
        for (uint32_t ch = 0; ch < format.channels; ++ch) {
            const float sample = format.channels == 1u
                ? (left + right) * 0.5f : (ch == 0u ? left : (ch == 1u ? right : 0.0f));
            uint8_t* dst = row + static_cast<size_t>(ch) * (format.bitsPerSample / 8u);
            if (format.isFloat) {
                if (format.bitsPerSample == 32u) {
                    std::memcpy(dst, &sample, sizeof(sample));
                } else if (format.bitsPerSample == 64u) {
                    const double value = static_cast<double>(sample);
                    std::memcpy(dst, &value, sizeof(value));
                }
            } else if (format.bitsPerSample == 8u) {
                const int value = std::clamp(128 + static_cast<int>(std::lrint(sample * 127.0f)),
                                             0, 255);
                dst[0] = static_cast<uint8_t>(value);
            } else if (format.bitsPerSample == 16u) {
                const int value = std::clamp(static_cast<int>(std::lrint(sample * 32767.0f)),
                                             -32768, 32767);
                const uint16_t bits = static_cast<uint16_t>(static_cast<int16_t>(value));
                std::memcpy(dst, &bits, sizeof(bits));
            } else if (format.bitsPerSample == 24u) {
                const int32_t value = std::clamp(
                    static_cast<int32_t>(std::llround(static_cast<double>(sample) * 8388607.0)),
                    -8388608, 8388607);
                dst[0] = static_cast<uint8_t>(value & 0xFF);
                dst[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
                dst[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
            } else if (format.bitsPerSample == 32u) {
                const int32_t value = std::clamp(
                    static_cast<int32_t>(std::llround(static_cast<double>(sample) * 2147483647.0)),
                    std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max());
                std::memcpy(dst, &value, sizeof(value));
            }
        }
    }
}

// ------------------------------------------------------------
// WASAPI shared-mode event-driven render backend
// ------------------------------------------------------------
namespace {

std::string FormatHr(const char* action, HRESULT hr) {
    char buffer[160] = {};
    std::snprintf(buffer, sizeof(buffer), "WASAPI %s failed (0x%08lX)",
                  action, static_cast<unsigned long>(hr));
    return buffer;
}

struct ComInitGuard {
    HRESULT result = S_OK;
    bool initialized = false;
    ComInitGuard() {
        result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized = SUCCEEDED(result);
    }
    ~ComInitGuard() {
        if (initialized) CoUninitialize();
    }
    ComInitGuard(const ComInitGuard&) = delete;
    ComInitGuard& operator=(const ComInitGuard&) = delete;
};

struct EventGuard {
    EventGuard() = default;
    HANDLE handle = nullptr;
    bool Create() {
        handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return handle != nullptr;
    }
    ~EventGuard() {
        if (handle) CloseHandle(handle);
    }
    EventGuard(const EventGuard&) = delete;
    EventGuard& operator=(const EventGuard&) = delete;
};

struct MixFormatGuard {
    MixFormatGuard() = default;
    WAVEFORMATEX* format = nullptr;
    ~MixFormatGuard() {
        if (format) CoTaskMemFree(format);
    }
    MixFormatGuard(const MixFormatGuard&) = delete;
    MixFormatGuard& operator=(const MixFormatGuard&) = delete;
};

} // namespace

void Audio::Impl::CloseStopEvent() {
    if (stopEvent) {
        CloseHandle(stopEvent);
        stopEvent = nullptr;
    }
}

void Audio::Impl::StopWasapi() {
    if (stopEvent) SetEvent(stopEvent);
    if (audioThread.joinable()) audioThread.join();
    readyFlag.store(false, std::memory_order_release);
    deviceOpenFlag.store(false, std::memory_order_release);
}

bool Audio::Impl::StartWasapi() {
    CloseStopEvent();
    stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        SetError("unable to create WASAPI stop event");
        return false;
    }

    std::promise<bool> startupPromise;
    std::future<bool> startup = startupPromise.get_future();
    try {
        audioThread = std::thread([this, promise = std::move(startupPromise)]() mutable {
            try {
                WasapiThreadMain(std::move(promise));
            } catch (const std::exception& e) {
                SetError(std::string("WASAPI thread failure: ") + e.what());
            } catch (...) {
                SetError("WASAPI thread failed with an unknown exception");
            }
            readyFlag.store(false, std::memory_order_release);
            deviceOpenFlag.store(false, std::memory_order_release);
        });
    } catch (...) {
        SetError("unable to start WASAPI audio thread");
        CloseStopEvent();
        return false;
    }

    bool started = false;
    try {
        started = startup.get();
    } catch (...) {
        started = false;
    }
    if (!started) {
        StopWasapi();
        CloseStopEvent();
        if (GetError().empty()) SetError("WASAPI startup failed");
        return false;
    }

    initialized = true;
    initializedFlag.store(true, std::memory_order_release);
    return true;
}

void Audio::Impl::WasapiThreadMain(std::promise<bool> startup) {
    bool startupSent = false;
    auto failStartup = [&](const std::string& message) {
        SetError(message);
        readyFlag.store(false, std::memory_order_release);
        deviceOpenFlag.store(false, std::memory_order_release);
        if (!startupSent) {
            startupSent = true;
            startup.set_value(false);
        }
    };

    ComInitGuard com;
    if (!com.initialized) {
        failStartup(FormatHr("COM initialization", com.result));
        return;
    }

    DWORD mmcssTask = 0;
    const HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTask);
    if (mmcssHandle) AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_HIGH);

    struct MmcssGuard {
        HANDLE handle = nullptr;
        ~MmcssGuard() {
            if (handle) AvRevertMmThreadCharacteristics(handle);
        }
    };
    MmcssGuard mmcss;
    mmcss.handle = mmcssHandle;

    try {
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(enumerator.Put()));
        if (FAILED(hr)) {
            failStartup(FormatHr("device enumerator", hr));
            return;
        }

        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.Put());
        if (FAILED(hr)) {
            failStartup(FormatHr("default render endpoint", hr));
            return;
        }

        ComPtr<IAudioClient> client;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client.Put()));
        if (FAILED(hr)) {
            failStartup(FormatHr("audio client activation", hr));
            return;
        }

        MixFormatGuard mix;
        hr = client->GetMixFormat(&mix.format);
        if (FAILED(hr) || !mix.format) {
            failStartup(FAILED(hr) ? FormatHr("mix format query", hr)
                                   : "WASAPI returned no mix format");
            return;
        }
        DeviceFormat format;
        if (!ParseDeviceFormat(mix.format, format)) {
            failStartup("unsupported WASAPI device mix format");
            return;
        }

        EventGuard deviceEvent;
        if (!deviceEvent.Create()) {
            failStartup("unable to create WASAPI render event");
            return;
        }

        const REFERENCE_TIME requestedDuration =
            static_cast<REFERENCE_TIME>(config.bufferDurationMs) * 10000ll;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                requestedDuration, 0, mix.format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            UINT32 alignedFrames = 0;
            if (SUCCEEDED(client->GetBufferSize(&alignedFrames)) && alignedFrames > 0) {
                const REFERENCE_TIME alignedDuration = static_cast<REFERENCE_TIME>(
                    (10000000.0 * static_cast<double>(alignedFrames) /
                     static_cast<double>(format.sampleRate)) + 0.5);
                ComPtr<IAudioClient> alignedClient;
                const HRESULT activateHr = device->Activate(
                    __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void**>(alignedClient.Put()));
                if (SUCCEEDED(activateHr)) {
                    client = std::move(alignedClient);
                    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                            alignedDuration, 0, mix.format, nullptr);
                } else {
                    hr = activateHr;
                }
            }
        }
        if (FAILED(hr)) {
            failStartup(FormatHr("stream initialization", hr));
            return;
        }

        hr = client->SetEventHandle(deviceEvent.handle);
        if (FAILED(hr)) {
            failStartup(FormatHr("event handle setup", hr));
            return;
        }

        UINT32 deviceBufferFrames = 0;
        hr = client->GetBufferSize(&deviceBufferFrames);
        if (FAILED(hr) || deviceBufferFrames == 0) {
            failStartup(FAILED(hr) ? FormatHr("buffer size query", hr)
                                   : "WASAPI returned an empty buffer");
            return;
        }

        ComPtr<IAudioRenderClient> renderClient;
        hr = client->GetService(__uuidof(IAudioRenderClient),
                                reinterpret_cast<void**>(renderClient.Put()));
        if (FAILED(hr)) {
            failStartup(FormatHr("render client query", hr));
            return;
        }

        deviceScratch.assign(static_cast<size_t>(deviceBufferFrames) * 2u, 0.0f);
        config.sampleRate = format.sampleRate;
        outputSampleRate.store(format.sampleRate, std::memory_order_relaxed);
        outputChannels.store(format.channels, std::memory_order_relaxed);
        bufferFrames.store(deviceBufferFrames, std::memory_order_relaxed);
        controlSmoothingCoeff = 1.0f - std::exp(
            -1.0f / ((static_cast<float>(format.sampleRate) * 0.001f) *
                     kControlSmoothingMs));
        UpdateCompressorCoefficients();

        BYTE* initialData = nullptr;
        hr = renderClient->GetBuffer(deviceBufferFrames, &initialData);
        if (FAILED(hr) || !initialData) {
            failStartup(FAILED(hr) ? FormatHr("initial buffer acquisition", hr)
                                   : "WASAPI returned an empty initial buffer");
            return;
        }
        std::memset(initialData, 0,
                    static_cast<size_t>(deviceBufferFrames) * format.blockAlign);
        hr = renderClient->ReleaseBuffer(deviceBufferFrames, 0);
        if (FAILED(hr)) {
            failStartup(FormatHr("initial buffer release", hr));
            return;
        }

        hr = client->Start();
        if (FAILED(hr)) {
            failStartup(FormatHr("stream start", hr));
            return;
        }

        readyFlag.store(true, std::memory_order_release);
        deviceOpenFlag.store(true, std::memory_order_release);
        startupSent = true;
        startup.set_value(true);

        HANDLE waitHandles[2] = { stopEvent, deviceEvent.handle };
        bool running = true;
        while (running) {
            const DWORD wait = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
            if (wait == WAIT_OBJECT_0) {
                break;
            }
            if (wait == WAIT_FAILED) {
                SetError("WASAPI wait failed");
                break;
            }
            if (wait != WAIT_OBJECT_0 + 1) continue;

            UINT32 padding = 0;
            hr = client->GetCurrentPadding(&padding);
            if (FAILED(hr)) {
                SetError(FormatHr("padding query", hr));
                break;
            }
            if (padding >= deviceBufferFrames) continue;
            const UINT32 available = deviceBufferFrames - padding;

            BYTE* destination = nullptr;
            hr = renderClient->GetBuffer(available, &destination);
            if (hr == AUDCLNT_S_BUFFER_EMPTY) continue;
            if (FAILED(hr) || !destination) {
                SetError(FAILED(hr) ? FormatHr("render buffer acquisition", hr)
                                    : "WASAPI returned an empty render buffer");
                break;
            }

            ProcessDeviceBuffer(format, destination, available);
            hr = renderClient->ReleaseBuffer(available, 0);
            if (FAILED(hr)) {
                SetError(FormatHr("render buffer release", hr));
                break;
            }
        }

        client->Stop();
    } catch (const std::exception& e) {
        failStartup(std::string("WASAPI initialization exception: ") + e.what());
        return;
    } catch (...) {
        failStartup("WASAPI initialization unknown exception");
        return;
    }

    readyFlag.store(false, std::memory_order_release);
    deviceOpenFlag.store(false, std::memory_order_release);
}

// ------------------------------------------------------------
// Public Audio facade
// ------------------------------------------------------------
Audio::Audio() : m_impl(std::make_unique<Impl>()) {}
Audio::~Audio() = default;

bool Audio::Initialize(const AudioConfig& config) {
    return m_impl->InitializeImpl(config);
}

void Audio::Shutdown() {
    m_impl->ShutdownImpl();
}

bool Audio::IsReady() const noexcept {
    return m_impl->readyFlag.load(std::memory_order_acquire);
}

bool Audio::IsOffline() const noexcept {
    return m_impl->offlineFlag.load(std::memory_order_acquire);
}

AudioConfig Audio::Config() const {
    return m_impl->config;
}

std::string Audio::LastError() const {
    return m_impl->GetError();
}

SoundId Audio::CreateSound(const float* interleavedSamples, uint64_t frames,
                           uint32_t channels, uint32_t sampleRate) {
    m_impl->ReapDestroyedSounds();
    if (!IsReady()) {
        m_impl->SetError("audio subsystem is not initialized");
        return InvalidSound;
    }
    if (!interleavedSamples || frames == 0 || channels == 0 || channels > 8 ||
        sampleRate < 1000u || sampleRate > 384000u) {
        m_impl->SetError("invalid sound description");
        return InvalidSound;
    }
    constexpr uint64_t kMaxSamples = 134217728ull;
    if (frames > kMaxSamples / channels) {
        m_impl->SetError("sound sample data is too large");
        return InvalidSound;
    }
    auto* data = new (std::nothrow) SoundData();
    if (!data) {
        m_impl->SetError("out of memory while creating sound");
        return InvalidSound;
    }
    const size_t sampleCount = static_cast<size_t>(frames * channels);
    try {
        data->samples.resize(sampleCount);
    } catch (...) {
        delete data;
        m_impl->SetError("out of memory while copying sound samples");
        return InvalidSound;
    }
    for (size_t i = 0; i < sampleCount; ++i) {
        data->samples[i] = ClampFinite(interleavedSamples[i], -8.0f, 8.0f, 0.0f);
    }
    data->sampleRate = sampleRate;
    data->channels = channels;
    data->frames = frames;
    return m_impl->RegisterSound(data);
}

SoundId Audio::LoadWav(const std::string& path) {
    m_impl->ReapDestroyedSounds();
    if (!IsReady()) {
        m_impl->SetError("audio subsystem is not initialized");
        return InvalidSound;
    }
    if (path.empty()) {
        m_impl->SetError("empty WAV path");
        return InvalidSound;
    }
    std::wstring wide;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(),
                                    static_cast<int>(path.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (count <= 0) {
        codePage = CP_ACP;
        flags = 0;
        count = MultiByteToWideChar(codePage, flags, path.c_str(),
                                    static_cast<int>(path.size()), nullptr, 0);
    }
    if (count <= 0) {
        m_impl->SetError("invalid WAV path encoding");
        return InvalidSound;
    }
    try {
        wide.resize(static_cast<size_t>(count));
    } catch (...) {
        m_impl->SetError("out of memory while converting WAV path");
        return InvalidSound;
    }
    if (MultiByteToWideChar(codePage, flags, path.c_str(), static_cast<int>(path.size()),
                            wide.data(), count) != count) {
        m_impl->SetError("unable to convert WAV path");
        return InvalidSound;
    }
    return m_impl->LoadFile(wide.c_str());
}

SoundId Audio::LoadWav(const std::wstring& path) {
    m_impl->ReapDestroyedSounds();
    if (!IsReady()) {
        m_impl->SetError("audio subsystem is not initialized");
        return InvalidSound;
    }
    return m_impl->LoadFile(path.c_str());
}

SoundId Audio::LoadWavMemory(const void* bytes, size_t size) {
    m_impl->ReapDestroyedSounds();
    if (!IsReady()) {
        m_impl->SetError("audio subsystem is not initialized");
        return InvalidSound;
    }
    return m_impl->LoadMemory(bytes, size);
}

bool Audio::DestroySound(SoundId sound) {
    return m_impl->DestroySoundImpl(sound);
}

bool Audio::IsSoundValid(SoundId sound) const {
    m_impl->ReapDestroyedSounds();
    return m_impl->FindSound(sound) != nullptr;
}

VoiceId Audio::PlayVoice(SoundId sound, const AudioPlaybackParams& params) {
    return m_impl->PlayImpl(sound, params);
}

VoiceId Audio::PlaySpatial(SoundId sound, const AudioVec3& position,
                           const AudioPlaybackParams& params) {
    AudioPlaybackParams spatial = params;
    spatial.position = position;
    spatial.spatialBlend = 1.0f;
    return m_impl->PlayImpl(sound, spatial);
}

bool Audio::UpdateVoice(VoiceId voice, const AudioVoiceUpdate& update) {
    return m_impl->UpdateVoiceImpl(voice, update);
}

bool Audio::PauseVoice(VoiceId voice, bool paused) {
    return m_impl->PauseVoiceImpl(voice, paused);
}

bool Audio::StopVoice(VoiceId voice, float fadeOutMs) {
    return m_impl->StopVoiceImpl(voice, fadeOutMs);
}

void Audio::StopAllVoices(float fadeOutMs) {
    m_impl->StopAllVoicesImpl(fadeOutMs);
}

void Audio::SetListener(const AudioListener& listener) {
    if (!IsReady()) return;
    const AudioListener clean = SanitizeListener(listener);
    AudioCommand command;
    command.type = CommandType::SetListener;
    command.listener = clean;
    if (m_impl->PushCommand(command)) m_impl->shadowListener = clean;
}

AudioListener Audio::Listener() const {
    return m_impl->shadowListener;
}

bool Audio::SetMasterGain(float gain) {
    if (!IsReady()) return false;
    const float clean = ClampFinite(gain, 0.0f, 4.0f, m_impl->shadowMasterGain);
    AudioCommand command;
    command.type = CommandType::SetMasterGain;
    command.scalar = clean;
    if (!m_impl->PushCommand(command)) return false;
    m_impl->shadowMasterGain = clean;
    return true;
}

float Audio::MasterGain() const {
    return m_impl->shadowMasterGain;
}

void Audio::SetMasterMute(bool muted) {
    if (!IsReady()) return;
    AudioCommand command;
    command.type = CommandType::SetMasterMute;
    command.flag = muted;
    if (m_impl->PushCommand(command)) m_impl->shadowMasterMute = muted;
}

bool Audio::IsMasterMuted() const {
    return m_impl->shadowMasterMute;
}

bool Audio::SetBusGain(AudioBus bus, float gain) {
    if (!IsReady() || !IsValidBus(bus)) return false;
    const float clean = ClampFinite(gain, 0.0f, 4.0f, 1.0f);
    const uint32_t index = static_cast<uint32_t>(bus);
    AudioCommand command;
    command.type = CommandType::SetBusGain;
    command.slot = index;
    command.scalar = clean;
    if (!m_impl->PushCommand(command)) return false;
    m_impl->shadowBuses[index].gain = clean;
    return true;
}

bool Audio::SetBusMute(AudioBus bus, bool muted) {
    if (!IsReady() || !IsValidBus(bus)) return false;
    const uint32_t index = static_cast<uint32_t>(bus);
    AudioCommand command;
    command.type = CommandType::SetBusMute;
    command.slot = index;
    command.flag = muted;
    if (!m_impl->PushCommand(command)) return false;
    m_impl->shadowBuses[index].muted = muted;
    return true;
}

bool Audio::SetBusSolo(AudioBus bus, bool soloed) {
    if (!IsReady() || !IsValidBus(bus)) return false;
    const uint32_t index = static_cast<uint32_t>(bus);
    AudioCommand command;
    command.type = CommandType::SetBusSolo;
    command.slot = index;
    command.flag = soloed;
    if (!m_impl->PushCommand(command)) return false;
    m_impl->shadowBuses[index].soloed = soloed;
    return true;
}

void Audio::ClearBusSolo() {
    if (!IsReady()) return;
    AudioCommand command;
    command.type = CommandType::ClearBusSolo;
    if (m_impl->PushCommand(command)) {
        for (auto& bus : m_impl->shadowBuses) bus.soloed = false;
    }
}

bool Audio::SetCompressor(const AudioCompressorParams& params) {
    if (!IsReady()) return false;
    const AudioCompressorParams clean = SanitizeCompressor(params);
    AudioCommand command;
    command.type = CommandType::SetCompressor;
    command.compressor = clean;
    if (!m_impl->PushCommand(command)) return false;
    m_impl->shadowCompressor = clean;
    return true;
}

AudioCompressorParams Audio::Compressor() const {
    return m_impl->shadowCompressor;
}

bool Audio::RenderOffline(float* interleavedStereo, size_t frames) {
    if (!IsOffline() || !IsReady()) return false;
    if (frames == 0) {
        m_impl->DrainCommands();
        uint32_t active = 0;
        for (const auto& voice : m_impl->voices) if (voice.active) ++active;
        m_impl->statActiveVoices.store(active, std::memory_order_relaxed);
        m_impl->ReapDestroyedSounds();
        return true;
    }
    if (!interleavedStereo) return false;
    m_impl->ProcessInterleaved(interleavedStereo, frames);
    m_impl->ReapDestroyedSounds();
    return true;
}

AudioStats Audio::Stats() const {
    AudioStats out;
    out.initialized = m_impl->initializedFlag.load(std::memory_order_acquire);
    out.deviceOpen = m_impl->deviceOpenFlag.load(std::memory_order_acquire);
    out.outputSampleRate = m_impl->outputSampleRate.load(std::memory_order_relaxed);
    out.outputChannels = m_impl->outputChannels.load(std::memory_order_relaxed);
    out.bufferFrames = m_impl->bufferFrames.load(std::memory_order_relaxed);
    out.activeVoices = m_impl->statActiveVoices.load(std::memory_order_relaxed);
    out.framesRendered = m_impl->statFramesRendered.load(std::memory_order_relaxed);
    out.droppedCommands = m_impl->statDroppedCommands.load(std::memory_order_relaxed);
    out.droppedVoices = m_impl->statDroppedVoices.load(std::memory_order_relaxed);
    out.stolenVoices = m_impl->statStolenVoices.load(std::memory_order_relaxed);
    out.limitedSamples = m_impl->statLimitedSamples.load(std::memory_order_relaxed);
    out.peakLeft = m_impl->statPeakLeft.load(std::memory_order_relaxed);
    out.peakRight = m_impl->statPeakRight.load(std::memory_order_relaxed);
    out.rmsLeft = m_impl->statRmsLeft.load(std::memory_order_relaxed);
    out.rmsRight = m_impl->statRmsRight.load(std::memory_order_relaxed);
    out.compressorGainReductionDb =
        m_impl->statCompressionReductionDb.load(std::memory_order_relaxed);
    return out;
}

} // namespace lightfeather
