#pragma once

#include "audio/Pcm16kConverter.h"
#include "audio/PlaybackArchive.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QByteArray>
#include <QElapsedTimer>
#include <QIODevice>
#include <QMutex>
#include <QObject>
#include <QTimer>
#include <QVector>
#include <memory>

namespace monetvoice {

// Qt6 QAudioSink player with automatic Windows WASAPI format
// negotiation & resampling (32kHz Int16 Mono -> device native format if needed).
class StreamAudioPlayer : public QObject {
    Q_OBJECT
public:
    explicit StreamAudioPlayer(int inputSampleRate = 32000, QObject* parent = nullptr);
    ~StreamAudioPlayer() override;

    // One-way opt-in, before the first stream. The device receives only zeros.
    bool enableSilentTestMode();
    bool silentTestModeEnabled() const { return m_silentTest; }
    // Per-turn telemetry in silent mode. A new stream resets these, interrupt does not.
    int inputPeakPcm16() const { return m_inputPeakPcm16; }
    qint64 silentBytesWritten() const { return m_silentBytesWritten; }

    void setOutputDevice(const QAudioDevice& device);
    // Queue endpoint preparation without writing samples or starting playback.
    void preopenOutput(bool underLoad = false);
    void startStream();
    void enqueuePcm(const QByteArray& pcm32kMonoInt16);
    void markStreamEnd();
    void interrupt();

    bool isPlaying() const { return m_playing; }
    double lastDurationSeconds() const;
    int bufferedMs() const;
    QAudioFormat outputFormat() const { return m_sinkFormat; }
    qint64 processedMicroseconds() const { return m_sink ? m_sink->processedUSecs() : 0; }
    // Only gaps bounded by successful writes within this turn are counted.
    int underrunCount() const { return m_underruns; }
    qint64 underrunMs() const { return m_underrunUs / 1000; }
    bool saveLastAsWav(const QString& filePath) const;

signals:
    void playbackReference(const QByteArray& pcm16kMono);
    void playbackStarted();
    void playbackFinished();
    void playbackInterrupted();
    void outputError();
    void audioLevelUpdated(float rms, const QVector<float>& bars);

private:
    friend struct StreamAudioPlayerTest;
    QByteArray acceptInput(const QByteArray& raw);
    qint64 writeToDevice(QIODevice& device, QByteArray& chunk);
    void ensureSink();
    void releaseSink();
    void observeDevice(qint64 nowUs, bool idleAndEmpty, qint64 queuedUs);
    void recordWrite(qint64 nowUs, qint64 bufferedUs);
    QByteArray convertToSinkFormat(const QByteArray& pcm32kMonoInt16) const;
    void pumpAudio();
    void publishReference(const QByteArray& accepted);

    int m_inputRate = 32000;
    QAudioDevice m_outputDevice;
    QAudioFormat m_sinkFormat;
    std::unique_ptr<QAudioSink> m_sink;
    QIODevice* m_audioIo = nullptr;

    mutable QMutex m_mutex;
    QByteArray m_pendingOddByte; // Guards against TCP chunk splits on odd byte boundaries!
    QByteArray m_ringBuffer;     // already converted to m_sinkFormat
    PlaybackArchive m_lastRecording;  // raw 32kHz Int16 Mono for WAV export
    bool m_everStarted = false;
    bool m_silentTest = false;
    int m_inputPeakPcm16 = 0;
    qint64 m_silentInputBytes = 0;
    qint64 m_silentBytesWritten = 0;
    bool m_streamEnded = false;
    bool m_outputFailed = false;
    bool m_playing = false;
    bool m_startedEmitted = false;
    int m_idleTicks = 0;
    int m_underruns = 0;
    QElapsedTimer m_playbackClock;
    qint64 m_underrunUs = 0;
    qint64 m_expectedDrainUs = -1;
    qint64 m_gapStartUs = -1;
    Pcm16kConverter m_outputReference;
    int m_visualFrames = 0;

    QTimer m_preopenTimer;
    int m_targetBufferMs = 90;
    int m_openedBufferMs = 0;
    QTimer m_preopenExpiry;
    QTimer m_pumpTimer;
};

} // namespace monetvoice
