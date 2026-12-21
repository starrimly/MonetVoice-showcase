#include "audio/EchoCanceller.h"

#include <algorithm>
#include <cmath>

namespace monetvoice {

namespace {
constexpr float kMinPower = .0015f * .0015f * EchoCanceller::frameSamples;

struct Fit {
    float score = 0;
    float gain = 0;
};

// Squared normalized correlation, invariant to unknown output volume/polarity.
template<int stride>
Fit fit(const float* mic, const float* ref, float micPower) {
    float dot = 0, refPower = 0;
    for (int i = 0; i < EchoCanceller::frameSamples; i += stride) {
        dot += mic[i] * ref[i];
        refPower += ref[i] * ref[i];
    }
    if (refPower < kMinPower / stride || micPower < kMinPower / stride) return {};
    return {dot * dot / (refPower * micPower), dot / refPower};
}
} // namespace

void EchoCanceller::reset() {
    m_render.fill(0);
    m_weights.fill(0);
    m_captureCursor = m_renderCursor = 0;
    m_lastRenderEnd = -kMaxLag - kTaps;
    m_delay = -1;
    m_uncertainFrames = m_searchWait = 0;
}

const float* EchoCanceller::renderAt(int64_t index) const {
    return m_render.data() + (static_cast<uint64_t>(index) & (kHistory - 1));
}

void EchoCanceller::append(float sample) {
    const int i = static_cast<int>(m_renderCursor++ & (kHistory - 1));
    m_render[i] = m_render[i + kHistory] = sample;
}

void EchoCanceller::pushRender(std::span<const int16_t> samples) {
    if (samples.empty()) return;
    for (int16_t sample : samples) append(sample / 32768.f);
    m_lastRenderEnd = m_renderCursor;
    // Recover if the capture driver stopped delivering samples during playback.
    constexpr int maxAhead = kHistory - kMaxLag - kTaps - frameSamples;
    if (m_renderCursor - m_captureCursor > maxAhead) {
        m_captureCursor = m_renderCursor - 8 * frameSamples;
        m_delay = -1;
        m_searchWait = 0;
    }
}

void EchoCanceller::stopRender() {
    // An interrupted sink discards queued frames. Keep the history for acoustic decay.
    m_renderCursor = m_captureCursor;
    m_lastRenderEnd = std::min(m_lastRenderEnd, m_captureCursor);
}

void EchoCanceller::findDelay(const float* microphone, float power) {
    // Screen *every* possible lag on a subset of samples. Confirm the winner
    // against the entire 10 ms frame before touching the acoustic path.
    float sparsePower = 0;
    for (int i = 0; i < frameSamples; i += 4) sparsePower += microphone[i] * microphone[i];
    int best = 0;
    float score = 0;
    for (int lag = 0; lag <= kMaxLag; ++lag) {
        const float candidate = fit<4>(microphone, renderAt(m_captureCursor - lag), sparsePower).score;
        if (candidate > score) {
            best = lag;
            score = candidate;
        }
    }
    const auto match = fit<1>(microphone, renderAt(m_captureCursor - best), power);
    if (match.score < .42f || std::abs(match.gain) > 3.f) return;
    m_delay = best;
    m_weights.fill(0);
    m_weights[std::min(kLookBack, best)] = match.gain;
    m_uncertainFrames = 0;
}

EchoCanceller::Metrics EchoCanceller::process(std::span<int16_t, frameSamples> microphone) {
    Metrics metrics;
    const auto end = m_captureCursor + frameSamples;
    // Silence when WASAPI stalls or between clauses. Never reuse old samples.
    while (m_renderCursor < end) append(0);
    metrics.renderActive = m_captureCursor < m_lastRenderEnd + kMaxLag + kTaps;
    if (!metrics.renderActive) {
        m_delay = -1;
        m_searchWait = 0;
        m_captureCursor = end;
        return metrics;
    }

    std::array<float, frameSamples> mic{};
    float power = 0;
    for (int i = 0; i < frameSamples; ++i) {
        mic[i] = microphone[i] / 32768.f;
        power += mic[i] * mic[i];
    }
    if (power < kMinPower) {
        m_captureCursor = end;
        return metrics;
    }

    auto correlation = [&] {
        return m_delay < 0 ? 0.f : fit<1>(mic.data(), renderAt(m_captureCursor - m_delay), power).score;
    };
    float score = correlation();
    if (score < .22f) {
        ++m_uncertainFrames;
        if (m_searchWait-- <= 0) {
            findDelay(mic.data(), power);
            score = correlation();
            m_searchWait = 1;
        }
    } else {
        m_uncertainFrames = m_searchWait = 0;
    }
    if (m_delay < 0 || m_uncertainFrames > 60) {
        m_delay = -1;
        m_captureCursor = end;
        return metrics;
    }

    // Normalized LMS with a short FIR around the measured bulk delay.
    // Freeze learning during double-talk so the user's voice stays in the residual.
    const auto* ref = renderAt(m_captureCursor - std::max(0, m_delay - kLookBack) - kTaps + 1);
    const bool adapt = score >= .58f;
    std::array<float, frameSamples> residual{};
    float errorPower = 0;
    for (int i = 0; i < frameSamples; ++i) {
        const float* x = ref + i + kTaps - 1;
        float estimate = 0, norm = .002f;
        for (int k = 0; k < kTaps; ++k) {
            estimate += m_weights[k] * x[-k];
            norm += x[-k] * x[-k];
        }
        const float error = mic[i] - estimate;
        residual[i] = error;
        errorPower += error * error;
        if (adapt) {
            const float step = .35f * error / norm;
            for (int k = 0; k < kTaps; ++k) m_weights[k] += step * x[-k];
        }
    }
    m_captureCursor = end;
    // A mismatched reference must never amplify the microphone signal.
    if (errorPower < power && std::isfinite(errorPower)) {
        for (int i = 0; i < frameSamples; ++i)
            microphone[i] = static_cast<int16_t>(std::clamp(residual[i] * 32768.f, -32768.f, 32767.f));
        metrics.reductionDb = 10.f * std::log10(power / std::max(1.e-9f, errorPower));
        metrics.locked = score >= .22f && metrics.reductionDb > 1.f;
    }
    metrics.delayMs = (m_delay + 8) / 16;
    metrics.confidence = std::sqrt(score);
    return metrics;
}

} // namespace monetvoice
