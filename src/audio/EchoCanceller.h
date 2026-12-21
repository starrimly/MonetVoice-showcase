#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace monetvoice {

// Mono 16 kHz adaptive acoustic echo cancellation. All calls are on the same
// thread. Render samples must follow the device's write clock.
class EchoCanceller {
public:
    static constexpr int frameSamples = 160; // 10 ms

    struct Metrics {
        bool renderActive = false;
        bool locked = false;
        float reductionDb = 0;
        int delayMs = 0;
        float confidence = 0;
    };

    void reset();
    void pushRender(std::span<const int16_t> samples);
    void stopRender();
    Metrics process(std::span<int16_t, frameSamples> microphone);

private:
    static constexpr int kHistory = 8192;
    static constexpr int kMaxLag = 16 * 320;
    static constexpr int kTaps = 128;
    static constexpr int kLookBack = 16;

    // Mirrored history keeps every search/filter window contiguous.
    std::array<float, 2 * kHistory> m_render{};
    std::array<float, kTaps> m_weights{};
    int64_t m_captureCursor = 0;
    int64_t m_renderCursor = 0;
    int64_t m_lastRenderEnd = -kMaxLag - kTaps;
    int m_delay = -1;
    int m_uncertainFrames = 0;
    int m_searchWait = 0;

    const float* renderAt(int64_t index) const;
    void append(float sample);
    void findDelay(const float* microphone, float power);
};

} // namespace monetvoice
