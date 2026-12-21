#include "core/ConversationController.h"

#include "audio/MicVoiceCapturer.h"
#include "audio/StreamAudioPlayer.h"
#include "core/LlmChatClient.h"
#include "core/SecurityAndLog.h"
#include "core/TtsStreamClient.h"
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

namespace monetvoice {
static QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

ConversationController::ConversationController(MicVoiceCapturer* mic, StreamAudioPlayer* player,
        LlmChatClient* llm, TtsStreamClient* tts, QObject* parent)
    : QObject(parent), m_tts(tts), m_mic(mic), m_player(player) {
    connect(player, &StreamAudioPlayer::playbackReference, mic, &MicVoiceCapturer::addPlaybackReference);
    connect(tts, &TtsStreamClient::interrupted, this, [this] {
        cancelRecognition();
        finish("interrupted");
    });
    connect(mic, &MicVoiceCapturer::speechStarted, this, [this, mic, llm] {
        m_speech.start();
        m_firstPartial = -1;
        m_lastPartial.clear();
        const bool speaking = m_player->isPlaying();
        m_tts->interrupt();
        llm->abort();
        if (speaking) AppLogger::instance().info("MIC", QStringLiteral("检测到插话，已停止上一轮"));
        m_capture = mic->currentUtteranceId();
        m_final = false;
        m_seq = m_sent = 0;
        if (m_available && m_enabled) m_sid = newId();
        m_mode = m_sid.isEmpty() ? "batch" : "streaming";
    });
    connect(mic, &MicVoiceCapturer::speechChunk, this, [this](quint64 id, const QByteArray& pcm) {
        if (id != m_capture || m_final) return;
        m_pcm.append(pcm);
        // The partial tail is emitted synchronously just before speechEnded.
        // Send it in the final request, avoiding a separate empty HTTP round trip.
        if (pcm.size() >= 3200) pump();
    });
    connect(mic, &MicVoiceCapturer::speechEnded, this, [this, mic](quint64 id, bool accepted) {
        if (id != m_capture) return;
        if (!accepted) { cancelRecognition(); return; }
        m_endpoint.start();
        m_endpointSilence = mic->endpointSilenceMs();
        m_final = true;
        emit recognitionPending();
        pump();
    });
    connect(tts, &TtsStreamClient::asrTranscribed, this, [this](const QString& text, double) { complete(text); });
    connect(tts, &TtsStreamClient::asrNoSpeech, this, [this](double) { complete({}); });
    connect(llm, &LlmChatClient::requestStarted, this, [this] { stamp("llm_start_ms"); });
    connect(llm, &LlmChatClient::requestSent, this, [this] { stamp("llm_sent_ms"); });
    connect(llm, &LlmChatClient::headersReceived, this, [this] { stamp("llm_headers_ms"); });
    connect(llm, &LlmChatClient::thinkingDeltaReceived, this, [this] { stamp("thinking_ms"); });
    connect(llm, &LlmChatClient::deltaReceived, this, [this] { stamp("first_token_ms"); });
    connect(llm, &LlmChatClient::clauseReady, this, [this](const QString& clause, const QString& emotion) {
        if (m_record.isEmpty()) return;
        stamp("first_clause_ms");
        const QString mood = m_followEmotionTags ? emotion : QString();
        if (!m_record.contains("first_emotion") && !mood.isEmpty()) m_record["first_emotion"] = mood;
        m_tts->enqueueDialogueClause(clause, mood);
    });
    connect(llm, &LlmChatClient::responseFinished, this, [this] {
        if (!m_record.isEmpty()) m_tts->finishDialogueSession();
    });
    connect(tts, &TtsStreamClient::firstAudioArrived, this, [this] { stamp("first_audio_ms"); });
    connect(player, &StreamAudioPlayer::playbackStarted, this, [this] { stamp("playback_ms"); });
    connect(player, &StreamAudioPlayer::playbackFinished, this, [this] { finish("completed"); });
    connect(player, &StreamAudioPlayer::outputError, this, [this] { finish("output_error"); });
    connect(tts, &TtsStreamClient::errorOccurred, this, [this] { finish("error"); });
}

QNetworkRequest ConversationController::request(const QString& suffix) const {
    QNetworkRequest req(QUrl(m_url + "/api/v1/asr/stream/" + m_sid + suffix));
    req.setRawHeader("X-Monet-Token", m_token.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    req.setTransferTimeout(2500);
    return req;
}

void ConversationController::discardRemote() {
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    if (!m_sid.isEmpty() && m_sent > 0) {
        auto* reply = m_net.deleteResource(request());
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    }
    m_sid.clear();
}

void ConversationController::cancelRecognition() {
    discardRemote();
    m_capture = 0;
    m_pcm.clear();
    m_final = false;
    m_tts->cancelTranscription();
}

void ConversationController::pump() {
    if (m_reply || !m_capture) return;
    if (m_sid.isEmpty()) {
        if (m_final) m_tts->transcribePcm16k(m_pcm, m_mode == "fallback");
        return;
    }
    // One outstanding request. Coalesce chunks if the CPU falls behind.
    const auto bytes = m_pcm.mid(m_sent, 32000);
    const bool last = m_final && m_sent + bytes.size() == m_pcm.size();
    if (!last && bytes.isEmpty()) return;
    auto req = request(QStringLiteral("?seq=%1&final=%2").arg(m_seq).arg(last ? "true" : "false"));
    // A backlogged decoder may be consuming several queued frames. Let it
    // finish once instead of enqueuing a duplicate full turn behind it.
    if (last || bytes.size() > 3200 || m_firstPartial >= 900) req.setTransferTimeout(5200);
    m_sent += bytes.size();
    m_reply = m_net.post(req, bytes);
    connect(m_reply, &QNetworkReply::finished, this, [this, reply = m_reply, last] {
        reply->deleteLater();
        if (m_reply != reply) return;
        m_reply = nullptr;
        const auto result = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError || result["utterance_id"].toString() != m_sid ||
            result["seq"].toInt(-1) != m_seq || result["final"].toBool(!last) != last || !result["text"].isString()) {
            discardRemote();
            m_mic->setStableEnding(false);
            m_mode = "fallback";
            AppLogger::instance().warn("ASR", QStringLiteral("增量识别中断，本轮重放 · HTTP %1 · 网络状态 %2 · 序号 %3 · 末块 %4")
                .arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt())
                .arg(int(reply->error())).arg(m_seq).arg(last));
            pump();
            return;
        }
        ++m_seq;
        const auto text = result["text"].toString().trimmed();
        if (last) {
            m_sid.clear();
            complete(text);
        } else {
            static const QRegularExpression ending(QStringLiteral(
                R"((?:[啦呀啊哦呐嘛呢吧吗了]|谢谢|再见|晚安|好累|辛苦|真棒|怎么办|可以吗)[。！？，!?]?$)"));
            m_mic->setStableEnding(m_fastSpeech && !m_final && text.size() >= 4 &&
                                   text == m_lastPartial && ending.match(text).hasMatch());
            m_lastPartial = text;
            if (!text.isEmpty()) {
                if (m_firstPartial < 0) m_firstPartial = m_speech.elapsed();
                emit partialText(text);
            }
            pump();
        }
    });
}

void ConversationController::complete(const QString& text) {
    if (!m_capture || !m_final) return;
    m_capture = 0;
    m_pcm.clear();
    m_final = false;
    const auto elapsed = m_endpoint.elapsed();
    if (text.isEmpty()) emit noSpeech(elapsed);
    else emit transcribed(text, elapsed);
}

void ConversationController::beginReply(TtsParams params, bool fromMic, bool followEmotionTags) {
    params.turnId = newId();
    params.liveSpeech = fromMic && m_fastSpeech;
    m_tts->beginDialogueSession(params);
    m_followEmotionTags = followEmotionTags;
    m_turn.start();
    if (fromMic && m_endpoint.isValid()) m_turn = m_endpoint;
    m_record = {{"turn_id", params.turnId}, {"voice", params.character},
                {"input", fromMic ? m_mode : "text"}, {"asr_ms", m_turn.elapsed()}};
    if (fromMic) {
        m_record["silence_ms"] = m_endpointSilence;
        if (m_firstPartial >= 0) m_record["partial_ms"] = m_firstPartial;
    }
}

void ConversationController::stamp(const QString& key) {
    if (!m_record.isEmpty() && !m_record.contains(key)) m_record[key] = m_turn.elapsed();
}

void ConversationController::finish(const QString& status) {
    if (m_record.isEmpty()) return;
    m_record["status"] = status;
    m_record["total_ms"] = m_turn.elapsed();
    if (m_record.contains("silence_ms") && m_record.contains("playback_ms"))
        m_record["voice_to_playback_ms"] = m_record["silence_ms"].toInt() + m_record["playback_ms"].toInt();
    m_record["underruns"] = m_player->underrunCount();
    m_record["underrun_ms"] = m_player->underrunMs();
    m_record["merged_clauses"] = m_tts->joinedClauses();
    m_record["prefetch_ms"] = m_tts->prefetchMs();
    if (m_tts->speechLoadPercent() >= 0) m_record["cpu_pct"] = m_tts->speechLoadPercent();
    auto span = [&](const char* name, const char* from, const char* to) {
        if (m_record.contains(from) && m_record.contains(to))
            m_record[name] = m_record.value(to).toInt() - m_record.value(from).toInt();
    };
    span("llm_first_ms", "llm_start_ms", "first_token_ms");
    span("llm_setup_ms", "llm_start_ms", "llm_sent_ms");
    span("llm_wait_ms", "llm_sent_ms", "llm_headers_ms");
    span("llm_body_ms", "llm_headers_ms", "first_token_ms");
    span("clause_audio_ms", "first_clause_ms", "first_audio_ms");
    span("audio_write_ms", "first_audio_ms", "playback_ms");
    m_record["time"] = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    const auto record = m_record;
    m_record = {};
    // Keep disk and table updates off the synchronous barge-in path.
    QMetaObject::invokeMethod(this, [this, record] {
        const QString path = AppLogger::instance().logDirPath() + "/turns-" +
            record["time"].toString().left(10) + ".jsonl";
        QFile file(path);
        if (file.open(QIODevice::Append)) file.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
        emit measured(record);
    }, Qt::QueuedConnection);
}
} // namespace monetvoice
