#pragma once

#include <QAudioFormat>
#include <QByteArray>
#include <cmath>
#include <cstring>

namespace monetvoice {

// Use the same mono downmix and rate conversion for speaker reference and
// microphone. Integrating over each output sample avoids dropping arbitrary
// samples and keeps phase across 44.1 / 48 kHz packets and short device writes.
class Pcm16kConverter {
public:
    void reset() {
        m_remainder.clear();
        m_phase = 0;
        m_sum = 0;
    }

    qsizetype partialFrameBytes() const { return m_remainder.size(); }

    QByteArray convert(const QByteArray& input, const QAudioFormat& format) {
        constexpr int outputRate = 16000;
        const int rate = format.sampleRate();
        const int channels = format.channelCount();
        const int bytes = format.bytesPerSample();
        const int frame = format.bytesPerFrame();
        if (!format.isValid() || rate <= 0 || bytes <= 0 || frame <= 0 || channels <= 0) return {};

        m_remainder.append(input);
        const auto complete = m_remainder.size() / frame * frame;
        QByteArray pcm;
        pcm.reserve(2 * (complete / frame * outputRate / rate + 1));
        for (qsizetype i = 0; i < complete; i += frame) {
            double sample = 0;
            for (int c = 0; c < channels; ++c)
                sample += decode(m_remainder.constData() + i + c * bytes, format.sampleFormat());
            sample /= channels;
            int remaining = outputRate;
            while (remaining > 0) {
                const int count = qMin(remaining, rate - m_phase);
                m_sum += sample * count;
                m_phase += count;
                remaining -= count;
                if (m_phase == rate) {
                    const qint16 value = static_cast<qint16>(qBound(-32768., m_sum / rate, 32767.));
                    pcm.append(reinterpret_cast<const char*>(&value), sizeof(value));
                    m_sum = 0;
                    m_phase = 0;
                }
            }
        }
        m_remainder.remove(0, complete);
        return pcm;
    }

private:
    static double decode(const char* src, QAudioFormat::SampleFormat format) {
        switch (format) {
        case QAudioFormat::Int16: {
            qint16 s;
            std::memcpy(&s, src, sizeof(s));
            return s;
        }
        case QAudioFormat::Int32: {
            qint32 s;
            std::memcpy(&s, src, sizeof(s));
            return s / 65536.0;
        }
        case QAudioFormat::UInt8:
            return (static_cast<unsigned char>(*src) - 128) * 256.0;
        case QAudioFormat::Float: {
            float s;
            std::memcpy(&s, src, sizeof(s));
            return std::isfinite(s) ? s * 32768.0 : 0;
        }
        default:
            return 0;
        }
    }

    QByteArray m_remainder;
    int m_phase = 0;
    double m_sum = 0;
};

} // namespace monetvoice
