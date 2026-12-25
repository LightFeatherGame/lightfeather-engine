#include "lightfeather_audio.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using namespace lightfeather;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, expression);
    }
}
#define CHECK(expr) Check((expr), #expr, __LINE__)

bool Near(float a, float b, float epsilon = 1.0e-5f) {
    return std::fabs(a - b) <= epsilon;
}

AudioConfig OfflineConfig(uint32_t rate = 1000) {
    AudioConfig config;
    config.backend = AudioBackend::Offline;
    config.sampleRate = rate;
    config.masterGain = 1.0f;
    config.masterMute = false;
    config.compressor.enabled = false;
    return config;
}

std::vector<float> Render(Audio& audio, size_t frames) {
    std::vector<float> output(frames * 2u, 0.0f);
    CHECK(audio.RenderOffline(output.data(), frames));
    return output;
}

SoundId MakeConstant(Audio& audio, uint32_t frames, uint32_t channels,
                     float left, float right) {
    std::vector<float> samples(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i) {
        if (channels == 1) samples[i] = left;
        else {
            samples[static_cast<size_t>(i) * channels] = left;
            samples[static_cast<size_t>(i) * channels + 1u] = right;
        }
    }
    return audio.CreateSound(samples.data(), frames, channels, audio.Config().sampleRate);
}

void AppendU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void AppendU32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

void AppendTag(std::vector<uint8_t>& out, const char* tag) {
    out.insert(out.end(), tag, tag + 4);
}

void AppendChunk(std::vector<uint8_t>& out, const char* tag, const std::vector<uint8_t>& body) {
    AppendTag(out, tag);
    AppendU32(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    if (body.size() & 1u) out.push_back(0);
}

std::vector<uint8_t> MakeWav(uint16_t formatTag, uint16_t channels, uint32_t sampleRate,
                             uint16_t bits, const std::vector<uint8_t>& data,
                             bool extensible = false) {
    const uint16_t bytesPerSample = static_cast<uint16_t>((bits + 7u) / 8u);
    const uint16_t blockAlign = static_cast<uint16_t>(channels * bytesPerSample);
    std::vector<uint8_t> fmt;
    AppendU16(fmt, extensible ? 0xFFFEu : formatTag);
    AppendU16(fmt, channels);
    AppendU32(fmt, sampleRate);
    AppendU32(fmt, sampleRate * blockAlign);
    AppendU16(fmt, blockAlign);
    AppendU16(fmt, bits);
    if (extensible) {
        AppendU16(fmt, 22);
        AppendU16(fmt, bits);
        AppendU32(fmt, 0);
        const uint8_t guidTail[12] = {
            0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
            0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        AppendU32(fmt, formatTag);
        fmt.insert(fmt.end(), guidTail, guidTail + 12);
    }

    std::vector<uint8_t> body;
    AppendTag(body, "WAVE");
    AppendChunk(body, "fmt ", fmt);
    AppendChunk(body, "data", data);
    std::vector<uint8_t> file;
    AppendTag(file, "RIFF");
    AppendU32(file, static_cast<uint32_t>(body.size()));
    file.insert(file.end(), body.begin(), body.end());
    return file;
}

void Test2DAndFades() {
    Audio audio;
    CHECK(audio.Initialize(OfflineConfig()));
    CHECK(audio.IsReady());
    CHECK(audio.IsOffline());

    SoundId mono = MakeConstant(audio, 8, 1, 1.0f, 1.0f);
    CHECK(mono != Audio::InvalidSound);
    AudioPlaybackParams params;
    params.bus = AudioBus::Sfx;
    CHECK(audio.PlayVoice(mono, params) != Audio::InvalidVoice);
    auto out = Render(audio, 8);
    for (size_t i = 0; i < 8; ++i) {
        CHECK(Near(out[i * 2u], 0.70710678f));
        CHECK(Near(out[i * 2u + 1u], 0.70710678f));
    }
    CHECK(audio.Stats().activeVoices == 0);

    SoundId stereo = MakeConstant(audio, 4, 2, 0.5f, -0.25f);
    CHECK(audio.PlayVoice(stereo, params) != Audio::InvalidVoice);
    out = Render(audio, 4);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(Near(out[i * 2u], 0.5f));
        CHECK(Near(out[i * 2u + 1u], -0.25f));
    }

    SoundId fadeClip = MakeConstant(audio, 64, 2, 0.5f, 0.5f);
    AudioPlaybackParams fadeParams;
    fadeParams.fadeInMs = 10.0f; // 10 frames at 1000 Hz
    VoiceId fadeVoice = audio.PlayVoice(fadeClip, fadeParams);
    CHECK(fadeVoice != Audio::InvalidVoice);
    out = Render(audio, 14);
    CHECK(Near(out[0], 0.05f, 1.0e-4f));
    CHECK(Near(out[20], 0.5f, 1.0e-4f));
    CHECK(Near(out[21], 0.5f, 1.0e-4f));
    AudioVoiceUpdate panUpdate;
    panUpdate.fields = AudioVoiceUpdate::Gain;
    panUpdate.gain = 0.5f;
    CHECK(audio.UpdateVoice(fadeVoice, panUpdate));
    out = Render(audio, 2);
    CHECK(Near(out[0], 0.25f));
    CHECK(audio.StopVoice(fadeVoice, 10.0f));
    out = Render(audio, 12);
    CHECK(Near(out[0], 0.25f, 1.0e-4f));
    CHECK(Near(out[18], 0.025f, 1.0e-4f));
    CHECK(Near(out[20], 0.0f, 1.0e-5f));
    CHECK(audio.Stats().activeVoices == 0);

    SoundId stopClip = MakeConstant(audio, 128, 2, 0.5f, 0.5f);
    VoiceId repeated = audio.PlayVoice(stopClip);
    CHECK(repeated != Audio::InvalidVoice);
    CHECK(audio.StopVoice(repeated, 20.0f));
    Render(audio, 10);
    CHECK(audio.Stats().activeVoices == 1);
    CHECK(audio.StopVoice(repeated, 20.0f)); // must not restart/extend fade
    out = Render(audio, 10);
    CHECK(Near(out[0], 0.25f, 2.0e-2f));
    CHECK(Near(out[18], 0.025f, 2.0e-2f));
    CHECK(audio.Stats().activeVoices == 0);

    repeated = audio.PlayVoice(stopClip);
    CHECK(repeated != Audio::InvalidVoice);
    CHECK(audio.StopVoice(repeated, 20.0f));
    Render(audio, 10);
    CHECK(audio.StopVoice(repeated, 10.0f)); // shorten without a level jump
    out = Render(audio, 10);
    CHECK(Near(out[0], 0.25f, 2.0e-2f));
    CHECK(audio.Stats().activeVoices == 0);

    repeated = audio.PlayVoice(stopClip);
    CHECK(repeated != Audio::InvalidVoice);
    audio.StopAllVoices(20.0f);
    Render(audio, 5);
    audio.StopAllVoices(20.0f);
    Render(audio, 15);
    CHECK(audio.Stats().activeVoices == 0);

    CHECK(audio.DestroySound(mono));
    CHECK(!audio.IsSoundValid(mono));
    CHECK(audio.RenderOffline(nullptr, 0));
    CHECK(audio.Stats().droppedCommands == 0);
    audio.Shutdown();
    CHECK(!audio.IsReady());
}

void TestBusesAndVoiceStealing() {
    Audio audio;
    AudioConfig config = OfflineConfig();
    config.maxVoices = 2;
    CHECK(audio.Initialize(config));
    CHECK(audio.SetBusGain(AudioBus::Music, 0.25f));
    Render(audio, 1000); // settle the click-free ramp

    SoundId stereo = MakeConstant(audio, 16, 2, 0.4f, 0.4f);
    AudioPlaybackParams music;
    music.bus = AudioBus::Music;
    CHECK(audio.PlayVoice(stereo, music) != Audio::InvalidVoice);
    auto out = Render(audio, 4);
    CHECK(Near(out[0], 0.1f, 1.0e-4f));
    CHECK(Near(out[1], 0.1f, 1.0e-4f));

    CHECK(audio.SetBusMute(AudioBus::Music, true));
    Render(audio, 1000);
    CHECK(audio.PlayVoice(stereo, music) != Audio::InvalidVoice);
    out = Render(audio, 4);
    CHECK(Near(out[0], 0.0f, 1.0e-5f));
    CHECK(Near(out[1], 0.0f, 1.0e-5f));

    CHECK(audio.SetBusMute(AudioBus::Music, false));
    CHECK(audio.SetBusGain(AudioBus::Music, 1.0f));
    Render(audio, 1000);
    AudioPlaybackParams low;
    low.priority = 0;
    AudioPlaybackParams high = low;
    high.priority = 10;
    CHECK(audio.PlayVoice(stereo, low) != Audio::InvalidVoice);
    CHECK(audio.PlayVoice(stereo, low) != Audio::InvalidVoice);
    CHECK(audio.PlayVoice(stereo, high) != Audio::InvalidVoice);
    Render(audio, 1);
    AudioStats stats = audio.Stats();
    CHECK(stats.stolenVoices == 1);
    CHECK(stats.droppedVoices == 0);

    AudioPlaybackParams reject = low;
    reject.priority = -5;
    CHECK(audio.PlayVoice(stereo, reject) != Audio::InvalidVoice);
    Render(audio, 1);
    CHECK(audio.Stats().droppedVoices == 1);

    audio.StopAllVoices(0.0f);
    CHECK(audio.RenderOffline(nullptr, 0));
    CHECK(audio.Stats().activeVoices == 0);

    Audio qAudio;
    AudioConfig qConfig = OfflineConfig();
    qConfig.maxCommands = 32;
    CHECK(qAudio.Initialize(qConfig));
    for (uint32_t i = 0; i < 32; ++i) {
        CHECK(qAudio.SetBusGain(AudioBus::Sfx, 1.0f));
    }
    CHECK(!qAudio.SetMasterGain(0.25f));
    CHECK(Near(qAudio.MasterGain(), 1.0f));
    AudioListener rejectedListener;
    rejectedListener.position.x = 42.0f;
    qAudio.SetListener(rejectedListener);
    CHECK(Near(qAudio.Listener().position.x, 0.0f));
    qAudio.SetMasterMute(true);
    CHECK(!qAudio.IsMasterMuted());
    CHECK(qAudio.RenderOffline(nullptr, 0));
    CHECK(qAudio.SetMasterGain(0.25f));
    CHECK(Near(qAudio.MasterGain(), 0.25f));
    qAudio.Shutdown();
    audio.Shutdown();
}

void TestSpatial() {
    Audio audio;
    CHECK(audio.Initialize(OfflineConfig()));
    SoundId mono = MakeConstant(audio, 64, 1, 1.0f, 1.0f);

    AudioPlaybackParams right;
    right.minDistance = 1.0f;
    right.maxDistance = 100.0f;
    right.rolloff = 1.0f;
    VoiceId spatialVoice = audio.PlaySpatial(mono, { 10.0f, 0.0f, 0.0f }, right);
    CHECK(spatialVoice != Audio::InvalidVoice);
    auto out = Render(audio, 4);
    CHECK(Near(out[0], 0.0f, 1.0e-4f));
    CHECK(Near(out[1], 0.1f, 1.0e-4f));

    AudioPlaybackParams left = right;
    CHECK(audio.StopVoice(spatialVoice, 0.0f));
    spatialVoice = audio.PlaySpatial(mono, { -10.0f, 0.0f, 0.0f }, left);
    CHECK(spatialVoice != Audio::InvalidVoice);
    out = Render(audio, 4);
    CHECK(Near(out[0], 0.1f, 1.0e-4f));
    CHECK(Near(out[1], 0.0f, 1.0e-4f));

    AudioPlaybackParams linear;
    linear.minDistance = 2.0f;
    linear.maxDistance = 20.0f;
    linear.rolloffMode = AudioRolloff::Linear;
    CHECK(audio.StopVoice(spatialVoice, 0.0f));
    spatialVoice = audio.PlaySpatial(mono, { 10.0f, 0.0f, 0.0f }, linear);
    CHECK(spatialVoice != Audio::InvalidVoice);
    out = Render(audio, 2);
    CHECK(Near(out[1], 10.0f / 18.0f, 1.0e-4f));

    AudioListener listener;
    listener.position = { 100.0f, 0.0f, 0.0f };
    audio.SetListener(listener);
    CHECK(audio.StopVoice(spatialVoice, 0.0f));
    spatialVoice = audio.PlaySpatial(mono, { 110.0f, 0.0f, 0.0f }, right);
    CHECK(spatialVoice != Audio::InvalidVoice);
    out = Render(audio, 2);
    CHECK(Near(out[1], 0.1f, 1.0e-4f));
    CHECK(audio.Listener().position.x == 100.0f);

    audio.Shutdown();
}

void TestPitchLoopAndOcclusion() {
    Audio audio;
    CHECK(audio.Initialize(OfflineConfig()));

    std::vector<float> ramp = { 0.1f, 0.1f, 0.2f, 0.2f, 0.3f, 0.3f, 0.4f, 0.4f };
    SoundId rampId = audio.CreateSound(ramp.data(), 4, 2, 1000);
    AudioPlaybackParams fast;
    fast.pitch = 2.0f;
    CHECK(audio.PlayVoice(rampId, fast) != Audio::InvalidVoice);
    auto out = Render(audio, 4);
    CHECK(Near(out[0], 0.1f));
    CHECK(Near(out[2], 0.3f));
    CHECK(Near(out[4], 0.0f));
    CHECK(audio.Stats().activeVoices == 0);

    std::vector<float> highRate(1000u * 2u, 0.0f);
    highRate[0] = 0.1f; highRate[1] = 0.1f;
    highRate[8u * 2u] = 0.2f; highRate[8u * 2u + 1u] = 0.2f;
    highRate[768u * 2u] = 0.4f; highRate[768u * 2u + 1u] = 0.4f;
    SoundId highRateId = audio.CreateSound(highRate.data(), 1000, 2, 192000);
    AudioPlaybackParams highPitch;
    highPitch.pitch = 4.0f; // 192000 / 1000 * 4 = step 768
    CHECK(audio.PlayVoice(highRateId, highPitch) != Audio::InvalidVoice);
    out = Render(audio, 2);
    CHECK(Near(out[0], 0.1f));
    CHECK(Near(out[2], 0.4f));
    CHECK(audio.Stats().activeVoices == 0);

    std::vector<float> flip = { 0.5f, 0.5f, -0.5f, -0.5f };
    SoundId loopId = audio.CreateSound(flip.data(), 2, 2, 1000);
    AudioPlaybackParams loop;
    loop.loop = true;
    VoiceId loopVoice = audio.PlayVoice(loopId, loop);
    out = Render(audio, 6);
    CHECK(Near(out[0], 0.5f));
    CHECK(Near(out[2], -0.5f));
    CHECK(Near(out[4], 0.5f));
    CHECK(audio.Stats().activeVoices == 1);
    CHECK(audio.StopVoice(loopVoice, 0.0f));
    Render(audio, 1);
    CHECK(audio.Stats().activeVoices == 0);

    AudioPlaybackParams occluded;
    occluded.spatialBlend = 1.0f;
    occluded.position = { 0.0f, 0.0f, 0.0f };
    occluded.occlusion = 1.0f;
    CHECK(audio.PlayVoice(loopId, occluded) != Audio::InvalidVoice);
    out = Render(audio, 200);
    double energy = 0.0;
    for (size_t i = 180; i < 200; ++i) energy += out[i * 2u] * out[i * 2u];
    CHECK(std::sqrt(energy / 20.0) < 0.1);
    audio.Shutdown();
}

void TestCompressorAndLimiter() {
    AudioConfig immediateConfig = OfflineConfig();
    immediateConfig.compressor.enabled = true;
    immediateConfig.compressor.thresholdDb = -12.0f;
    immediateConfig.compressor.ratio = 4.0f;
    immediateConfig.compressor.attackMs = 0.0f;
    immediateConfig.compressor.releaseMs = 10000.0f;
    immediateConfig.compressor.kneeDb = 0.0f;
    immediateConfig.compressor.makeupDb = 4.5f;
    Audio immediate;
    CHECK(immediate.Initialize(immediateConfig));
    SoundId immediateClip = MakeConstant(immediate, 8, 2, 0.5f, 0.0f);
    CHECK(immediate.PlayVoice(immediateClip) != Audio::InvalidVoice);
    auto immediateOut = Render(immediate, 4);
    CHECK(immediateOut[0] > 0.45f);
    immediate.Shutdown();

    AudioConfig config = OfflineConfig();
    config.compressor.enabled = true;
    config.compressor.thresholdDb = -12.0f;
    config.compressor.ratio = 4.0f;
    config.compressor.attackMs = 0.0f;
    config.compressor.releaseMs = 0.0f;
    config.compressor.kneeDb = 0.0f;
    config.compressor.makeupDb = 0.0f;
    Audio audio;
    CHECK(audio.Initialize(config));

    SoundId half = MakeConstant(audio, 200, 2, 0.5f, 0.0f);
    CHECK(audio.PlayVoice(half) != Audio::InvalidVoice);
    auto out = Render(audio, 200);
    const float expectedDb = -6.0206f - 4.48455f;
    CHECK(Near(out[398], std::pow(10.0f, expectedDb / 20.0f), 1.0e-3f));
    CHECK(Near(audio.Stats().compressorGainReductionDb, 4.48455f, 1.0e-2f));

    AudioCompressorParams makeup = config.compressor;
    makeup.makeupDb = 4.5f;
    CHECK(audio.SetCompressor(makeup));
    CHECK(audio.PlayVoice(half) != Audio::InvalidVoice);
    out = Render(audio, 200);
    CHECK(Near(out[398], 0.5f, 2.0e-3f));

    AudioCompressorParams knee = makeup;
    knee.makeupDb = 0.0f;
    knee.kneeDb = 6.0f;
    CHECK(audio.SetCompressor(knee));
    const float atThreshold = std::pow(10.0f, -12.0f / 20.0f);
    SoundId threshold = MakeConstant(audio, 100, 2, atThreshold, 0.0f);
    CHECK(audio.PlayVoice(threshold) != Audio::InvalidVoice);
    out = Render(audio, 100);
    const float expectedKnee = atThreshold * std::pow(10.0f, -0.5625f / 20.0f);
    CHECK(Near(out[198], expectedKnee, 3.0e-3f));

    AudioConfig limiterConfig = OfflineConfig();
    limiterConfig.masterGain = 4.0f;
    Audio limiter;
    CHECK(limiter.Initialize(limiterConfig));
    SoundId hot = MakeConstant(limiter, 16, 2, 0.5f, -0.5f);
    CHECK(limiter.PlayVoice(hot) != Audio::InvalidVoice);
    auto limited = Render(limiter, 16);
    for (float sample : limited) {
        CHECK(std::isfinite(sample));
        CHECK(std::fabs(sample) <= 1.0f);
    }
    CHECK(std::fabs(limited[0]) > 0.99f);
    CHECK(limiter.Stats().limitedSamples > 0);
    CHECK(limiter.Stats().peakLeft <= 1.0f);
    limiter.Shutdown();
    audio.Shutdown();
}

void TestWavLoader() {
    Audio audio;
    CHECK(audio.Initialize(OfflineConfig()));

    std::vector<uint8_t> pcm16;
    AppendU16(pcm16, 0x0000); AppendU16(pcm16, 0xC000);
    AppendU16(pcm16, 0x2000); AppendU16(pcm16, 0xF000);
    auto wav16 = MakeWav(1, 2, 1000, 16, pcm16);
    SoundId id = audio.LoadWavMemory(wav16.data(), wav16.size());
    CHECK(id != Audio::InvalidSound);
    CHECK(audio.PlayVoice(id) != Audio::InvalidVoice);
    auto out = Render(audio, 2);
    CHECK(Near(out[0], 0.0f));
    CHECK(Near(out[1], -0.5f));
    CHECK(Near(out[2], 0.25f));
    CHECK(Near(out[3], -0.125f));

    std::vector<uint8_t> pcm8 = { 192, 64 };
    auto wav8 = MakeWav(1, 2, 1000, 8, pcm8);
    SoundId id8 = audio.LoadWavMemory(wav8.data(), wav8.size());
    CHECK(id8 != Audio::InvalidSound);
    CHECK(audio.PlayVoice(id8) != Audio::InvalidVoice);
    out = Render(audio, 1);
    CHECK(Near(out[0], 0.5f));
    CHECK(Near(out[1], -0.5f));

    std::vector<uint8_t> pcm24;
    pcm24.push_back(0x00); pcm24.push_back(0x00); pcm24.push_back(0x20);
    pcm24.push_back(0x00); pcm24.push_back(0x00); pcm24.push_back(0xE0);
    auto wav24 = MakeWav(1, 2, 1000, 24, pcm24);
    SoundId id24 = audio.LoadWavMemory(wav24.data(), wav24.size());
    CHECK(id24 != Audio::InvalidSound);
    CHECK(audio.PlayVoice(id24) != Audio::InvalidVoice);
    out = Render(audio, 1);
    CHECK(Near(out[0], 0.25f, 1.0e-5f));
    CHECK(Near(out[1], -0.25f, 1.0e-5f));

    std::vector<uint8_t> floatData;
    AppendU32(floatData, 0x7FC00000u); // NaN must become silence
    float value = 0.25f;
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    AppendU32(floatData, bits);
    auto wavFloat = MakeWav(3, 2, 1000, 32, floatData, true);
    SoundId idFloat = audio.LoadWavMemory(wavFloat.data(), wavFloat.size());
    CHECK(idFloat != Audio::InvalidSound);
    CHECK(audio.PlayVoice(idFloat) != Audio::InvalidVoice);
    out = Render(audio, 1);
    CHECK(Near(out[0], 0.0f));
    CHECK(Near(out[1], 0.25f));

    auto truncated = wav16;
    truncated.resize(truncated.size() - 3);
    CHECK(audio.LoadWavMemory(truncated.data(), truncated.size()) == Audio::InvalidSound);
    CHECK(!audio.LastError().empty());

    auto badWav = wav16;
    badWav[32] = 0; badWav[33] = 0; // zero block alignment in fmt chunk
    CHECK(audio.LoadWavMemory(badWav.data(), badWav.size()) == Audio::InvalidSound);

    const char* filePath = "lightfeather_audio_test.wav";
    FILE* file = std::fopen(filePath, "wb");
    CHECK(file != nullptr);
    if (file) {
        CHECK(std::fwrite(wav16.data(), 1, wav16.size(), file) == wav16.size());
        std::fclose(file);
        SoundId fileSound = audio.LoadWav(filePath);
        CHECK(fileSound != Audio::InvalidSound);
        CHECK(audio.DestroySound(fileSound));
        std::remove(filePath);
    }
    audio.Shutdown();
}

void TestWasapiSmoke() {
    AudioConfig config;
    config.backend = AudioBackend::Auto;
    config.bufferDurationMs = 20;
    config.masterGain = 0.0f;
    config.compressor.enabled = false;
    Audio audio;
    if (!audio.Initialize(config)) {
        std::printf("WASAPI smoke: SKIPPED (%s)\n", audio.LastError().c_str());
        return;
    }
    AudioStats initial = audio.Stats();
    CHECK(initial.deviceOpen);
    CHECK(initial.outputSampleRate >= 8000);
    CHECK(initial.outputChannels >= 1);
    CHECK(initial.bufferFrames > 0);
    AudioStats later = audio.Stats();
    for (int attempt = 0; attempt < 100 && later.framesRendered <= initial.framesRendered; ++attempt) {
        Sleep(10);
        later = audio.Stats();
    }
    CHECK(later.framesRendered > initial.framesRendered);
    audio.Shutdown();
    CHECK(!audio.IsReady());
}

} // namespace

int main() {
    Test2DAndFades();
    TestBusesAndVoiceStealing();
    TestSpatial();
    TestPitchLoopAndOcclusion();
    TestCompressorAndLimiter();
    TestWavLoader();
    TestWasapiSmoke();

    if (g_failures != 0) {
        std::printf("Audio tests: %d/%d checks failed.\n", g_failures, g_checks);
        return 1;
    }
    std::printf("Audio tests: %d checks passed.\n", g_checks);
    return 0;
}
