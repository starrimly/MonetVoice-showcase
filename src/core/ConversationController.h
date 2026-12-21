#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>

namespace monetvoice {
class MicVoiceCapturer;
class StreamAudioPlayer;
class LlmChatClient;
class TtsStreamClient;
struct TtsParams;

class ConversationController final : public QObject {
    Q_OBJECT
public:
    ConversationController(MicVoiceCapturer* mic, StreamAudioPlayer* player, LlmChatClient* llm,
                           TtsStreamClient* tts, QObject* parent = nullptr);
    void configureEndpoint(const QString& url, const QString& token) { m_url = url; m_token = token; }
    void setStreamingAvailable(bool enabled) { m_available = enabled; }
    void setStreamingEnabled(bool enabled) { m_enabled = enabled; }
    void setFastSpeech(bool enabled) { m_fastSpeech = enabled; }
    void beginReply(TtsParams params, bool fromMic, bool followEmotionTags = true);
    void cancelRecognition();
    void replyFailed() { finish(QStringLiteral("llm_error")); }

signals:
    void partialText(const QString& text);
    void recognitionPending();
    void transcribed(const QString& text, double elapsed);
    void noSpeech(double elapsed);
    void measured(const QJsonObject& record);

private:
    void pump();
    void discardRemote();
    void complete(const QString& text);
    void stamp(const QString& key);
    void finish(const QString& status);
    QNetworkRequest request(const QString& suffix = {}) const;
    TtsStreamClient* m_tts;
    MicVoiceCapturer* m_mic;
    StreamAudioPlayer* m_player;
    QNetworkAccessManager m_net;
    QNetworkReply* m_reply = nullptr;
    QString m_url, m_token, m_sid, m_mode;
    QByteArray m_pcm;
    quint64 m_capture = 0;
    int m_sent = 0;
    int m_seq = 0;
    bool m_available = false, m_enabled = true, m_final = false;
    QElapsedTimer m_endpoint, m_turn, m_speech;
    qint64 m_firstPartial = -1;
    int m_endpointSilence = 0;
    bool m_followEmotionTags = true;
    bool m_fastSpeech = false;
    QString m_lastPartial;
    QJsonObject m_record;
};
} // namespace monetvoice
