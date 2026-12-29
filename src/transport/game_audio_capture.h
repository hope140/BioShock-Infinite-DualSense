#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

namespace bsi_ds {

struct GameAudioLevels {
    float lowLeft = 0;
    float lowRight = 0;
    float rain = 0;
    uint64_t updatedMs = 0;
};

namespace game_audio {

// Stateful but platform-independent feature extraction. Only 48 kHz PCM16
// layouts negotiated below are accepted. Only a short band-limited history for pitch rejection.
class Analyzer {
public:
    static constexpr unsigned kRate = 48000;
    static constexpr unsigned kBlockFrames = kRate / 100;
    GameAudioLevels Process(const int16_t* pcm, unsigned frames, unsigned channels, uint64_t nowMs);
    void Reset() { *this = {}; }

private:
    struct Biquad {
        float z1 = 0, z2 = 0;
        float Run(float sample, const std::array<float, 5>& coeff);
    };
    struct Channel {
        Biquad dc, bass, midLo, midHi, presenceLo, presenceHi, air;
        float lowSq = 0, midSq = 0, highSq = 0, airSq = 0, firstHalf = 0;
        float peak = 0, previousAir = 0, lastLow = 0, lastTexture = 0;
        unsigned crossings = 0, cooldown = 0;
        float envelope = 0, midSample = 0;
        std::array<float, 256> midHistory{};
        unsigned historyAt = 0, historyUsed = 0;
        bool Periodic() const;
        float Sample(float value, unsigned frame);
        bool Finish(bool stereo, bool centered);
    };

    Channel left_, right_;
    unsigned channels_ = 0;
    unsigned buffered_ = 0;
    unsigned diffuseBlocks_ = 0;
    float rainEnvelope_ = 0;
    float correlation_ = 0, midCorrelation_ = 0;
    GameAudioLevels levels_{};
};

} // namespace game_audio

// Owner-driven lifetime. Activation, capture, buffer release and COM teardown
// all happen off the game thread. Read never waits for WASAPI or the worker.
class GameAudioCapture {
public:
    GameAudioCapture() = default;
    ~GameAudioCapture();
    GameAudioCapture(const GameAudioCapture&) = delete;
    GameAudioCapture& operator=(const GameAudioCapture&) = delete;

    void Start();
    void Stop();
    GameAudioLevels Read() const;
    bool Available() const { return available_.load(std::memory_order_acquire); }

private:
    void Run();
    void Publish(const GameAudioLevels& levels);
    std::mutex lifecycle_;
    std::thread worker_;
    void* stopEvent_ = nullptr;
    std::atomic<bool> available_{false};
    mutable std::mutex levelsLock_;
    GameAudioLevels levels_{};
};

} // namespace bsi_ds
