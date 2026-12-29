#pragma once

// In-memory PCM only. Do not start the capture worker or open any audio device.
void TestGameAudioCapture() {
    using namespace bsi_ds;
    using game_audio::Analyzer;
    g_currentSuite = "Game-only audio features, channel isolation, dialogue and feedback rejection";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    constexpr unsigned n = Analyzer::kBlockFrames;
    std::array<int16_t, n * 6> buffer{};
    uint64_t now = 1000;
    uint32_t seed = 0x95af31u;
    auto noise = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    };
    auto wave = [](unsigned sample, double hz) {
        return static_cast<float>(std::sin(6.283185307179586 * hz * sample / Analyzer::kRate));
    };
    auto pcm = [](float level) { return static_cast<int16_t>(std::clamp(level, -1.0f, 1.0f) * 32767.0f); };
    auto quiet = [](const GameAudioLevels& levels) {
        return levels.lowLeft == 0 && levels.lowRight == 0 && levels.rain == 0;
    };
    auto process = [&](Analyzer& analyzer, unsigned channels) {
        now += 10;
        return analyzer.Process(buffer.data(), n, channels, now);
    };

    for (const unsigned channels : {6u, 4u, 2u}) {
        Analyzer analyzer;
        buffer.fill(0);
        CHECK(quiet(process(analyzer, channels)));
        if (channels >= 4) {
            // Even extremely loud bass + hiss in the grip channels is ignored.
            bool isolated = true;
            for (unsigned b = 0; b < 110; ++b) {
                for (unsigned i = 0; i < n; ++i) {
                    buffer[channels * i + 2] = pcm(0.5f * wave(i, 88) + 0.25f * noise());
                    buffer[channels * i + 3] = pcm(0.5f * wave(i, 116) + 0.25f * noise());
                }
                isolated &= quiet(process(analyzer, channels));
            }
            CHECK(isolated);
        }
        for (unsigned side = 0; side < 2; ++side) {
            analyzer.Reset();
            buffer.fill(0);
            for (unsigned i = 0; i < n; ++i)
                buffer[i * channels + side] = pcm(0.26f * wave(i, 86) + 0.11f * noise());
            const auto result = process(analyzer, channels);
            const auto hit = side ? result.lowRight : result.lowLeft;
            CHECK(hit > 0.08f && hit <= (channels == 2 ? 0.34f : 0.46f));
            CHECK((side ? result.lowLeft : result.lowRight) == 0 && result.rain == 0);
            CHECK(result.updatedMs == now);

            // WASAPI need not split its packets on analysis window boundaries.
            Analyzer split;
            CHECK(split.Process(buffer.data(), 127, channels, now).updatedMs == 0);
            const auto rest = split.Process(buffer.data() + 127 * channels, n - 127, channels, now);
            CHECK(rest.lowLeft == result.lowLeft && rest.lowRight == result.lowRight);
            CHECK(quiet(split.Process(nullptr, n, channels, now)));
            buffer.fill(0);
            for (int b = 0; b < 27; ++b) process(analyzer, channels);
            CHECK(quiet(process(analyzer, channels)));
        }

        analyzer.Reset();
        GameAudioLevels levels{};
        for (unsigned b = 0; b < 130; ++b) {
            for (unsigned i = 0; i < n; ++i) {
                buffer[channels * i] = pcm(0.055f * noise());
                buffer[channels * i + 1] = pcm(0.055f * noise());
            }
            levels = process(analyzer, channels);
            if (b == 39) CHECK(levels.rain == 0);
        }
        CHECK(levels.rain > 0.03f && levels.rain <= (channels == 2 ? 0.18f : 0.25f));
        CHECK(levels.lowLeft == 0 && levels.lowRight == 0);
        buffer.fill(0);
        now += 150;
        CHECK(quiet(process(analyzer, channels))); // stale texture cannot reappear
    }

    // No independent high-frequency onset in a sustained bass, single tone,
    // or a downmixed controller-like pair, even at high amplitude.
    for (const int hz : {68, 120, 220, 1200, 7300}) {
        Analyzer analyzer;
        bool rejected = true;
        for (unsigned b = 0; b < 100; ++b) {
            for (unsigned i = 0; i < n; ++i) {
                const float x = 0.45f * wave(i + n*b, hz);
                buffer[2*i] = pcm(x);
                buffer[2*i + 1] = pcm(-x);
            }
            rejected &= quiet(process(analyzer, 2));
        }
        CHECK(rejected);
    }

    // Worst-case stereo fold-down of the actual environmental synthesizer:
    // deliberately put both rear grips into the front pair at unity gain.
    Analyzer folded;
    audio::ImmersiveSynth grips;
    bool rejectedFeedback = true;
    for (unsigned b = 0; b < 140; ++b) {
        grips.SetEnvironment(0.46f, 0.34f, 0.25f);
        for (unsigned i = 0; i < n; ++i) {
            float l = 0, r = 0;
            grips.Mix(1.0f / Analyzer::kRate, l, r);
            buffer[2*i] = pcm(l);
            buffer[2*i + 1] = pcm(r);
        }
        rejectedFeedback &= quiet(process(folded, 2));
    }
    CHECK(rejectedFeedback);

    Analyzer speech, panned;
    bool dialogueQuiet = true;
    GameAudioLevels mixed{};
    for (unsigned b = 0; b < 169; ++b) {
        for (unsigned i = 0; i < n; ++i) {
            const unsigned t = b*n + i;
            // Harmonic voice surrogate with strong formants and centered breath
            // noise. A distinct impact arrives on the left at the very end.
            const float voice = (b % 24 < 18 ? 1.0f : 0.3f) *
                (0.085f * wave(t, 150) + 0.085f * wave(t, 900) + 0.050f * wave(t, 1350) +
                 0.025f * wave(t, 2700) + 0.018f * noise());
            const float separate = b == 168 ? 0.32f * wave(i, 90) + 0.19f * noise() : 0.0f;
            buffer[2*i] = pcm(voice + separate);
            buffer[2*i + 1] = pcm(voice);
        }
        mixed = process(speech, 2);
        if (b != 168) {
            dialogueQuiet &= quiet(mixed);
            for (unsigned i = 0; i < n; ++i) buffer[2*i+1] = 0;
            dialogueQuiet &= quiet(process(panned, 2));
        }
    }
    CHECK(dialogueQuiet);
    CHECK(mixed.lowLeft > 0.08f && mixed.lowRight == 0 && mixed.rain == 0);

    Analyzer sustained;
    bool quietTail = true;
    for (unsigned b = 0; b < 120; ++b) {
        for (unsigned i = 0; i < n; ++i) {
            const float bass = 0.28f * wave(b * n + i, 80);
            buffer[i*2] = pcm(bass + 0.04f * noise());
            buffer[i*2 + 1] = pcm(bass + 0.04f * noise());
        }
        const auto level = process(sustained, 2);
        if (b > 40) quietTail &= quiet(level);
    }
    CHECK(quietTail);
    CHECK(quiet(sustained.Process(buffer.data(), n, 1, now)));
    CHECK(quiet(sustained.Process(buffer.data(), n, 8, now)));
}
