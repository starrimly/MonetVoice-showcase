#pragma once

#include "audio/EchoCanceller.h"
#include "audio/NativeAudioInput.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QByteArray>
#include <QObject>
#include <QVector>

namespace monetvoice {

// Native capture and external PCM share the same 10 ms echo/VAD pipeline.
class MicVoiceCapturer : public QObject {
    Q_OBJECT
public:
    explicit MicVoiceCapturer(QObject* parent = nullptr);
    ~MicVoiceCapturer() override;

    void setInputDevice(const QAudioDevice& device);
    void setVadThreshold(float threshold);
    void setSilenceTimeoutMs(int ms);
    void setStableEnding(bool stable) { m_stableEnding = stable; }
    void setEchoDucking(bool aiSpeaking);
    void setEchoCancellationEnabled(bool enabled);
    void setHeadphoneMode(bool enabled);
    void addPlaybackReference(const QByteArray& pcm16kMono);

    bool startListening();
    void stopListening();
    bool startManualCapture();
    void finishManualCapture();

    // External PCM16/16k/mono source for embedding or deterministic offline tests.
    void startPcmStream(bool manual = false);
    void feedPcm16(const QByteArray& pcm16kMono);
    bool isOpening() const { return m_opening; }
    bool isListening() const { return m_listening; }
    bool isManualCapturing() const { return m_manualMode && m_listening; }
    quint64 currentUtteranceId() const { return m_utteranceId; }
    int endpointSilenceMs() const { return m_endpointSilenceMs; }
    QString activeFormatSummary() const;

signals:
    void captureReady();
    void speechStarted();
    void speechChunk(quint64 utteranceId, const QByteArray& pcm16kMono);
    void speechEnded(quint64 utteranceId, bool accepted);
    void speechCaptured(const QByteArray& pcm16kMono);
    void speechRejected();
    void micLevelUpdated(float rms, const QVector<float>& bars);
    void vadMetricsUpdated(float rawRms, float effectiveThresh, bool inSpeech);
    void echoMetricsUpdated(float reductionDb, int delayMs, bool locked);
    void errorOccurred(const QString& message);

private:
    void initializeCapture();
    void finishManualBuffer();
    void processPcm(const QByteArray& bytes);
    void processFrame(std::array<int16_t, EchoCanceller::frameSamples>& frame);
    void beginUtterance();
    void publishChunks(bool flush);
    void completeUtterance(bool accepted);

    QAudioDevice m_device;
    QAudioFormat m_nativeFormat;
    NativeAudioInput m_native;
    bool m_externalPcm = false;
    bool m_opening = false;

    EchoCanceller m_echo;
    bool m_listening = false;
    bool m_manualMode = false;
    bool m_echoDucking = false;
    bool m_echoEnabled = true;
    bool m_headphones = false;
    bool m_inSpeech = false;
    float m_vadThreshold = 0.018f;
    float m_noiseFloor = 0.005f;
    float m_speechPeakRms = 0.0f;
    float m_meterPeak = 0;
    int m_frameNumber = 0;
    int m_attackMs = 0;
    int m_silenceTimeoutMs = 480;
    bool m_stableEnding = false;
    int m_silenceAccumMs = 0;
    int m_endpointSilenceMs = 0;
    int m_speechAccumMs = 0;

    quint64 m_utteranceId = 0;
    qsizetype m_published = 0;
    QByteArray m_frameRemainder;
    QByteArray m_preRoll;
    QByteArray m_speechBuf;
};

} // namespace monetvoice
