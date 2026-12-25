#include "lightfeather_audio.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace lightfeather;

int main() {
    constexpr uint32_t kRate = 48000;
    constexpr uint32_t kVoices = 64;
    constexpr size_t kBlockFrames = 480;
    constexpr int kBlocks = 2000;

    AudioConfig config;
    config.backend = AudioBackend::Offline;
    config.sampleRate = kRate;
    config.maxVoices = kVoices;
    config.masterGain = 0.5f;
    config.compressor.enabled = true;

    Audio audio;
    if (!audio.Initialize(config)) {
        std::printf("Audio benchmark init failed: %s\n", audio.LastError().c_str());
        return 1;
    }

    constexpr uint32_t kClipFrames = kRate;
    std::vector<float> sine(static_cast<size_t>(kClipFrames) * 2u);
    for (uint32_t i = 0; i < kClipFrames; ++i) {
        const float sample = 0.05f * std::sin(
            6.28318530718f * 220.0f * static_cast<float>(i) / static_cast<float>(kRate));
        sine[static_cast<size_t>(i) * 2u] = sample;
        sine[static_cast<size_t>(i) * 2u + 1u] = sample;
    }
    SoundId sound = audio.CreateSound(sine.data(), kClipFrames, 2, kRate);
    if (sound == Audio::InvalidSound) {
        std::printf("Audio benchmark sound creation failed: %s\n", audio.LastError().c_str());
        return 1;
    }

    AudioListener listener;
    listener.forward = { 0.0f, 0.0f, 1.0f };
    listener.up = { 0.0f, 1.0f, 0.0f };
    audio.SetListener(listener);

    for (uint32_t i = 0; i < kVoices; ++i) {
        AudioPlaybackParams params;
        params.loop = true;
        params.gain = 1.0f / static_cast<float>(kVoices);
        params.bus = (i & 1u) ? AudioBus::Music : AudioBus::Sfx;
        if (i & 2u) {
            const float angle = static_cast<float>(i) * 0.19f;
            params.spatialBlend = 1.0f;
            params.position = { std::sin(angle) * 12.0f, 0.0f,
                                std::cos(angle) * 12.0f };
            params.minDistance = 2.0f;
            params.maxDistance = 40.0f;
        }
        audio.PlayVoice(sound, params);
    }

    std::vector<float> block(kBlockFrames * 2u, 0.0f);
    if (!audio.RenderOffline(block.data(), kBlockFrames)) return 2;

    const auto begin = std::chrono::steady_clock::now();
    double checksum = 0.0;
    for (int i = 0; i < kBlocks; ++i) {
        if (!audio.RenderOffline(block.data(), kBlockFrames)) return 3;
        checksum += block[0] + block[block.size() - 1u];
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - begin).count();
    const double frames = static_cast<double>(kBlockFrames) * static_cast<double>(kBlocks);
    const double realtime = frames / static_cast<double>(kRate) / seconds;

    std::printf("Audio benchmark: %u voices, %dx%zu-frame blocks\n",
                kVoices, kBlocks, kBlockFrames);
    std::printf("  wall: %.3f ms\n  throughput: %.2fM voice-frames/s\n"
                "  realtime factor: %.1fx (%.1f ns/frame)\n",
                seconds * 1000.0, frames * kVoices / seconds / 1.0e6,
                realtime, seconds * 1.0e9 / frames);
    std::printf("  checksum: %.6f\n", checksum);
    audio.Shutdown();
    return 0;
}
