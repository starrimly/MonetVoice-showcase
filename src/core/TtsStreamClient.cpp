#include "core/TtsStreamClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QUuid>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "audio/StreamAudioPlayer.h"

namespace monetvoice {

namespace {
// Sample aggregate load during the current utterance. No polling thread.
int cpuSince(quint64& total, quint64& idle) {
#ifdef Q_OS_WIN
    FILETIME i, k, u;
    if (!GetSystemTimes(&i, &k, &u)) return -1;
    const auto ticks = [](FILETIME t) { return (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    const auto next = ticks(k) + ticks(u);
    const auto free = ticks(i);
    const int result = total && next > total && free >= idle && free - idle <= next - total
        ? 100 - int(100 * (free - idle) / (next - total)) : -1;
    total = next;
    idle = free;
    return result;
#else
    Q_UNUSED(total)
    Q_UNUSED(idle)
    return -1;
#endif
}

void abortReply(QNetworkReply*& reply, QObject* receiver) {
    if (!reply) return;
    auto* old = reply;
    reply = nullptr;
    old->disconnect(receiver);
    old->abort();
    old->deleteLater();
}
} // namespace

TtsStreamClient::TtsStreamClient(StreamAudioPlayer* player, QObject* parent)
    : QObject(parent), m_player(player) {
    m_resume.setSingleShot(true);
    m_joinDeadline.setSingleShot(true);
    connect(&m_joinDeadline, &QTimer::timeout, this, &TtsStreamClient::startNextQueuedClause);
    m_resume.setInterval(80);
    connect(&m_resume, &QTimer::timeout, this, &TtsStreamClient::startNextQueuedClause);
}

void TtsStreamClient::fetchVoices() {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/voices")));
    req.setTransferTimeout(6000);
    QNetworkReply* reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) { emit catalogFailed(); return; }
        const QJsonObject root = QJsonDocument::fromJson(reply->readAll()).object();
        const QString currentKey = root.value(QStringLiteral("current_character")).toString();

        QVector<VoiceCharacter> chars;
        for (const QJsonValue& v : root.value(QStringLiteral("characters")).toArray()) {
            const QJsonObject o = v.toObject();
            VoiceCharacter c;
            c.key = o.value(QStringLiteral("key")).toString();
            c.provider = o.value("provider").toString(c.key.contains(':') ? c.key.section(':', 0, 0) : "gsv");
            c.references = o.value("references").toArray();
            for (const auto& lang : o.value("languages").toArray()) c.languages.append(lang.toString());
            c.name = o.value(QStringLiteral("name")).toString();
            c.hasDefaultRef = o.value(QStringLiteral("has_default_ref")).toBool();
            c.defaultRefWav = o.value(QStringLiteral("default_ref_wav")).toString();
            c.defaultRefText = o.value(QStringLiteral("default_ref_text")).toString();
            for (const QJsonValue& ev : o.value(QStringLiteral("emotions")).toArray()) {
                c.emotions.append(ev.toString());
            }
            chars.append(c);
        }

        QStringList presets;
        const QJsonObject presetObj = root.value(QStringLiteral("emotion_presets")).toObject();
        for (auto it = presetObj.constBegin(); it != presetObj.constEnd(); ++it) {
            presets.append(it.key());
        }
        emit voicesLoaded(chars, presets, currentKey);
    });
}

void TtsStreamClient::switchCharacter(const QString& charKey) {
    if (charKey.isEmpty()) return;
    if (m_switching) {
        m_pendingVoice = charKey;
        return;
    }
    m_switching = true;
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/voice/switch")));
    req.setTransferTimeout(60000);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    QJsonObject body;
    body[QStringLiteral("character")] = charKey;
    QNetworkReply* reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        m_switching = false;
        if (!m_pendingVoice.isEmpty()) {
            const QString next = m_pendingVoice;
            m_pendingVoice.clear();
            switchCharacter(next);
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            const auto detail = QJsonDocument::fromJson(reply->readAll()).object().value("detail").toString();
            emit errorOccurred(QStringLiteral("切换音色失败 · ") + (detail.isEmpty() ? reply->errorString() : detail));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        emit characterSwitched(obj.value(QStringLiteral("character")).toString(),
                               obj.value(QStringLiteral("name")).toString(),
                               obj.value(QStringLiteral("switch_ms")).toDouble());
    });
}

void TtsStreamClient::interrupt() {
    emit interrupted();
    m_resume.stop();
    m_joinDeadline.stop();
    const QString oldId = m_requestId;
    m_requestId.clear();
    m_dialogueMode = false;
    m_dialogueTextFinished = true;
    m_clauseQueue.clear();

    abortReply(m_activeReply, this);
    abortReply(m_asrReply, this);
    abortReply(m_searchReply, this);
    if (m_player) {
        m_player->interrupt();
    }

    // Only notify backend to cancel when a stream was actually active (avoids race with new turn)
    if (!oldId.isEmpty()) {
        QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/tts/cancel")));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
        const QJsonObject cancel{{QStringLiteral("request_id"), oldId}};
        QNetworkReply* cancelReply = m_nam.post(req, QJsonDocument(cancel).toJson(QJsonDocument::Compact));
        connect(cancelReply, &QNetworkReply::finished, cancelReply, &QObject::deleteLater);
    }
}

void TtsStreamClient::prepareVoice(const TtsParams& params) {
    cpuSince(m_cpuTotal, m_cpuIdle);
    if (params.character.isEmpty() || params.character.contains(':') || !params.customRefWav.isEmpty()) return;
    QNetworkRequest req(QUrl(m_baseUrl + "/api/v1/voice/prepare"));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setTransferTimeout(6000);
    const QJsonObject payload{{"character", params.character}};
    auto* reply = m_nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}

void TtsStreamClient::speakRealtime(const QString& text, const TtsParams& params) {
    interrupt();
    if (text.trimmed().isEmpty()) return;
    if (m_player) m_player->startStream();
    sendStreamRequest(text, params, true, false);
}

void TtsStreamClient::beginDialogueSession(const TtsParams& params) {
    interrupt();
    m_dialogueMode = true;
    m_dialogueTextFinished = false;
    m_dialogueFirstSent = false;
    m_dialogueBytes = m_dialogueMs = 0;
    if (params.character != m_dialogueParams.character) m_lastCostMs = 0;
    m_dialogueParams = params;
    m_joinedClauses = 0;
    m_cpuLoad = params.liveSpeech ? cpuSince(m_cpuTotal, m_cpuIdle) : -1;
    m_prefetchMs = params.liveSpeech ? qBound(2400, m_lastCostMs + 1000, 6000) : 2400;
    if (m_cpuLoad >= 90) m_prefetchMs = qMax(m_prefetchMs, 4100);
    m_clauseQueue.clear();
    if (m_player) {
        m_player->startStream();
        if (params.liveSpeech) m_player->preopenOutput(m_cpuLoad >= 90 || m_lastCostMs >= 1350);
    }
}

void TtsStreamClient::enqueueDialogueClause(const QString& clause, const QString& emotionOverride, const QString& characterOverride) {
    if (!m_dialogueMode || clause.trimmed().isEmpty()) return;
    m_clauseQueue.enqueue({clause.trimmed(), emotionOverride.trimmed(), characterOverride.trimmed()});
    if (!m_activeReply) {
        // Under sustained load two tiny, separately generated phrases can leave
        // a long gap. Give an immediately following phrase a bounded window to
        // arrive. EOS, another clause or a new utterance always ends the wait.
        if (m_dialogueParams.liveSpeech && !m_dialogueFirstSent && !m_dialogueTextFinished &&
            m_clauseQueue.size() == 1 && m_dialogueParams.followEmotion &&
            !m_dialogueParams.character.contains(':') && m_clauseQueue.head().text.size() <= 9 &&
            (m_cpuLoad >= 90 || m_lastCostMs >= 1350)) {
            m_joinDeadline.start(160);
            return;
        }
        startNextQueuedClause();
    }
}

void TtsStreamClient::finishDialogueSession() {
    if (!m_dialogueMode) return;
    m_dialogueTextFinished = true;
    if (!m_activeReply) startNextQueuedClause();
}

void TtsStreamClient::cancelTranscription() { abortReply(m_asrReply, this); }

void TtsStreamClient::transcribePcm16k(const QByteArray& pcm16k, bool recoverStream) {
    abortReply(m_asrReply, this);
    if (pcm16k.size() < 1600) {
        emit asrNoSpeech(0.0);
        return;
    }
    QUrl url(m_baseUrl + QStringLiteral("/api/v1/asr/transcribe"));
    if (recoverStream) url.setQuery("recover_stream=true");
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    req.setTransferTimeout(45000);
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());

    m_asrReply = m_nam.post(req, pcm16k);
    auto* reply = m_asrReply;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        m_asrReply = nullptr;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto err = reply->error();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        if (err != QNetworkReply::NoError) {
            if (httpStatus == 401) emit authMismatchDetected();
            emit errorOccurred(QStringLiteral("本机语音识别失败 (HTTP %1): %2 %3")
                                   .arg(httpStatus)
                                   .arg(reply->errorString(), QString::fromUtf8(body).left(120)));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        const QString text = obj.value(QStringLiteral("text")).toString().trimmed();
        const double asrMs = obj.value(QStringLiteral("asr_ms")).toDouble();
        if (!text.isEmpty()) {
            emit asrTranscribed(text, asrMs);
        } else {
            emit asrNoSpeech(asrMs);
        }
    });
}

void TtsStreamClient::runDoctor(bool live, std::function<void(bool allOk, const QString& reportText)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + (live ? QStringLiteral("/api/v1/doctor") :
                                                QStringLiteral("/api/v1/doctor?live=false"))));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(35000);
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());

    QNetworkReply* reply = m_nam.post(req, QByteArrayLiteral("{}"));
    connect(reply, &QNetworkReply::finished, this, [this, reply, callback]() {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto err = reply->error();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        if (err != QNetworkReply::NoError) {
            if (status == 401) emit authMismatchDetected();
            callback(false, QStringLiteral("❌ 自检连接失败 (HTTP %1): %2").arg(status).arg(reply->errorString()));
            return;
        }
        const QJsonObject root = QJsonDocument::fromJson(body).object();
        const bool allOk = root.value(QStringLiteral("ok")).toBool();
        QStringList lines;
        for (const QJsonValue& v : root.value(QStringLiteral("checks")).toArray()) {
            const QJsonObject c = v.toObject();
            lines.append(QStringLiteral("%1 %2：%3")
                             .arg(c.value(QStringLiteral("ok")).toBool() ? QStringLiteral("✅") : QStringLiteral("❌"),
                                  c.value(QStringLiteral("name")).toString(),
                                  c.value(QStringLiteral("detail")).toString()));
        }
        callback(allOk, lines.join(QStringLiteral("\n")));
    });
}

void TtsStreamClient::registerVoice(const QString& key, const QString& name, const QString& gptPath,
                                    const QString& sovitsPath, const QString& refWav, const QString& refText,
                                    std::function<void(bool ok, const QString& msg)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/voice/register")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());

    QJsonObject body;
    body[QStringLiteral("key")] = key;
    body[QStringLiteral("name")] = name;
    body[QStringLiteral("gpt_path")] = gptPath;
    body[QStringLiteral("sovits_path")] = sovitsPath;
    body[QStringLiteral("ref_wav")] = refWav;
    body[QStringLiteral("ref_text")] = refText;

    QNetworkReply* reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        if (err != QNetworkReply::NoError) {
            callback(false, QStringLiteral("注册失败: ") + QString::fromUtf8(raw));
            return;
        }
        callback(true, QStringLiteral("已成功注册到 voice_config.json 并热加载！"));
    });
}

void TtsStreamClient::bindReference(const TtsParams& params, std::function<void(bool, const QString&)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/voice/reference")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(10000);
    req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    const QJsonObject body{{QStringLiteral("character"), params.character},
                           {QStringLiteral("emotion"), params.emotion},
                           {QStringLiteral("ref_wav"), params.customRefWav},
                           {QStringLiteral("ref_text"), params.customRefText},
                           {QStringLiteral("prompt_lang"), params.promptLang}};
    auto* reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        reply->deleteLater();
        const auto result = QJsonDocument::fromJson(reply->readAll()).object();
        callback(result.value(QStringLiteral("ok")).toBool(),
                 result.value(QStringLiteral("detail")).toString(reply->errorString()));
    });
}

void TtsStreamClient::deleteVoice(const QString& key, std::function<void(bool ok, const QString& msg)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/voice/delete")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    QJsonObject body;
    body[QStringLiteral("key")] = key;
    QNetworkReply* reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        if (err != QNetworkReply::NoError) {
            const QJsonObject obj = QJsonDocument::fromJson(raw).object();
            const QString detail = obj.value(QStringLiteral("detail")).toString();
            callback(false, detail.isEmpty() ? QStringLiteral("移除角色失败: ") + QString::fromUtf8(raw) : detail);
            return;
        }
        callback(true, QStringLiteral("已从音色库移除该自定义角色！"));
    });
}

void TtsStreamClient::parseEbook(const QString& filePath, std::function<void(bool ok, const QJsonObject& bookOrErr)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/ebook/parse")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(20000);
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    QJsonObject body;
    body[QStringLiteral("file_path")] = filePath;
    QNetworkReply* reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        const QJsonObject obj = QJsonDocument::fromJson(raw).object();
        if (err != QNetworkReply::NoError) {
            QJsonObject eo = obj;
            if (!eo.contains(QStringLiteral("detail"))) eo[QStringLiteral("detail")] = reply->errorString();
            callback(false, eo);
            return;
        }
        callback(true, obj);
    });
}

void TtsStreamClient::exportAudiobook(const QJsonObject& payload, std::function<void(bool ok, const QJsonObject& jobOrErr)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/ebook/export")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());
    QNetworkReply* reply = m_nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        const QJsonObject obj = QJsonDocument::fromJson(raw).object();
        callback(err == QNetworkReply::NoError, obj);
    });
}

void TtsStreamClient::pollAudiobookJob(const QString& jobId, std::function<void(bool ok, const QJsonObject& job)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/ebook/jobs/") + jobId));
    req.setTransferTimeout(4000);
    QNetworkReply* reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        callback(err == QNetworkReply::NoError, QJsonDocument::fromJson(raw).object());
    });
}

void TtsStreamClient::pollNotifications(std::function<void(const QJsonArray& items)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/notify/poll")));
    req.setTransferTimeout(2000);
    QNetworkReply* reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        if (err != QNetworkReply::NoError) return;
        const QJsonArray arr = QJsonDocument::fromJson(raw).object().value(QStringLiteral("items")).toArray();
        if (!arr.isEmpty()) callback(arr);
    });
}

void TtsStreamClient::webSearch(const QString& query, std::function<void(const QString& formattedContext)> callback) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/web/search")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(6500);
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());

    QJsonObject body;
    body[QStringLiteral("query")] = query;
    body[QStringLiteral("max_results")] = 4;
    abortReply(m_searchReply, this);
    m_searchReply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    auto* reply = m_searchReply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, callback]() {
        m_searchReply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            callback(QString());
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString date = obj.value(QStringLiteral("date")).toString();
        const QJsonArray arr = obj.value(QStringLiteral("results")).toArray();
        if (arr.isEmpty()) {
            callback(QString());
            return;
        }
        QString ctx = QStringLiteral("【联网实时检索结果 · 日期 %1】\n").arg(date);
        for (int i = 0; i < arr.size(); ++i) {
            const QJsonObject r = arr[i].toObject();
            ctx += QStringLiteral("%1. %2：%3\n")
                       .arg(i + 1)
                       .arg(r.value(QStringLiteral("title")).toString(),
                            r.value(QStringLiteral("snippet")).toString());
        }
        callback(ctx);
    });
}

void TtsStreamClient::startNextQueuedClause() {
    if (!m_dialogueMode || m_activeReply) return;
    m_joinDeadline.stop();
    if (m_clauseQueue.isEmpty()) {
        if (m_dialogueTextFinished) {
            m_dialogueMode = false;
            if (m_player) m_player->markStreamEnd();
        }
        return;
    }
    // Only prefetch the next clause while the playback buffer is modest.
    if (m_player && m_player->bufferedMs() > m_prefetchMs) {
        m_resume.start();
        return;
    }
    m_resume.stop();
    QueuedClause nextClause = m_clauseQueue.dequeue();
    const bool preempt = !m_dialogueFirstSent;
    m_dialogueFirstSent = true;
    // Retain all original punctuation and never cross a voice or mood change.
    if (m_dialogueParams.liveSpeech && m_dialogueParams.followEmotion &&
        !m_dialogueParams.character.contains(':')) {
        const int maxChars = preempt ? 20 : 26;
        while (!m_clauseQueue.isEmpty()) {
            const auto& following = m_clauseQueue.head();
            if (nextClause.character != following.character || nextClause.emotion != following.emotion ||
                nextClause.text.size() + following.text.size() > maxChars ||
                (!preempt && nextClause.text.size() > 10 && following.text.size() > 10)) break;
            if (following.text.front().script() == QChar::Script_Latin) nextClause.text += QLatin1Char(' ');
            nextClause.text += m_clauseQueue.dequeue().text;
            ++m_joinedClauses;
        }
    }
    TtsParams effective = m_dialogueParams;
    if (!nextClause.character.isEmpty()) {
        effective.character = nextClause.character;
        effective.customRefWav.clear();
        effective.customRefText.clear();
        effective.promptLang.clear();
        effective.language = QStringLiteral("auto");
    }
    if (!nextClause.emotion.isEmpty()) {
        effective.emotion = nextClause.emotion;
    }
    sendStreamRequest(nextClause.text, effective, preempt, true);
}

void TtsStreamClient::sendStreamRequest(const QString& text, const TtsParams& params, bool preempt, bool keepPlayerOpen) {
    QNetworkRequest req(QUrl(m_baseUrl + QStringLiteral("/api/v1/tts/stream")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(60000);
    if (!m_authToken.isEmpty()) req.setRawHeader("X-Monet-Token", m_authToken.toUtf8());

    QJsonObject body;
    body[QStringLiteral("text")] = text;
    body[QStringLiteral("character")] = params.character;
    body[QStringLiteral("emotion")] = params.emotion;
    body[QStringLiteral("text_lang")] = params.textLang;
    body[QStringLiteral("language")] = params.language;
    if (!params.turnId.isEmpty()) body[QStringLiteral("turn_id")] = params.turnId;
    m_requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    body[QStringLiteral("request_id")] = m_requestId;
    body[QStringLiteral("presegmented")] = keepPlayerOpen;
    if (!params.promptLang.isEmpty()) body[QStringLiteral("prompt_lang")] = params.promptLang;
    if (!params.customRefWav.isEmpty()) {
        body[QStringLiteral("ref_audio_path")] = params.customRefWav;
        body[QStringLiteral("prompt_text")] = params.customRefText;
    }
    if (!params.followEmotion) {
        body[QStringLiteral("speed_factor")] = params.speedFactor;
        body[QStringLiteral("temperature")] = params.temperature;
        body[QStringLiteral("top_k")] = params.topK;
        body[QStringLiteral("fragment_interval")] = params.fragmentInterval;
    }
    body[QStringLiteral("first_chunk_chars")] = params.firstChunkChars;
    body[QStringLiteral("next_chunk_chars")] = params.nextChunkChars;
    body[QStringLiteral("preempt")] = preempt;

    m_firstChunkSeen = keepPlayerOpen && m_dialogueBytes > 0;
    m_firstByteMs = -1;
    m_bytesReceived = 0;
    m_reqTimer.restart();
    if (!m_firstChunkSeen) emit synthesisStarted();

    m_activeReply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QNetworkReply* reply = m_activeReply;

    // Bound direct long-form playback too. Qt will suspend network reads
    // while the device queue is ahead. The timer is owned by this request.
    reply->setReadBufferSize(128000);
    auto* resume = new QTimer(reply);
    resume->setSingleShot(true);
    auto drain = [this, reply, resume, keepPlayerOpen]() {
        if (reply != m_activeReply || resume->isActive()) return;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (httpStatus >= 400) return;

        if (m_firstByteMs < 0 && reply->bytesAvailable() > 0) m_firstByteMs = m_reqTimer.elapsed();
        const int limit = keepPlayerOpen ? m_prefetchMs + 600 : 3000;
        if (m_player && m_player->bufferedMs() >= limit) {
            resume->start(60);
            return;
        }
        const QByteArray chunk = reply->read(64000);
        if (reply->bytesAvailable() > 0) resume->start(1);
        if (chunk.isEmpty()) return;

        if (!m_firstChunkSeen) {
            m_firstChunkSeen = true;
            emit firstAudioArrived(static_cast<double>(m_reqTimer.elapsed()));
        }
        m_bytesReceived += chunk.size();
        if (m_player) {
            m_player->enqueuePcm(chunk);
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, drain);
    connect(resume, &QTimer::timeout, this, drain);

    connect(reply, &QNetworkReply::finished, this, [this, reply, keepPlayerOpen]() {
        const bool isCurrent = (reply == m_activeReply);
        if (isCurrent) {
            m_activeReply = nullptr;
            m_requestId.clear();
        }

        const auto err = reply->error();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray trailing = reply->readAll();
        reply->deleteLater();

        if (!isCurrent) return;

        if (err != QNetworkReply::NoError || httpStatus != 200 || (m_bytesReceived + trailing.size()) % 2 ||
            m_bytesReceived + trailing.size() == 0) {
            m_dialogueMode = false;
            m_clauseQueue.clear();
            // markStreamEnd() can synchronously report a successful empty turn.
            // Drop any partial PCM before publishing the failure.
            if (m_player) m_player->interrupt();
            if (httpStatus == 401) emit authMismatchDetected();
            const QString detail = QJsonDocument::fromJson(trailing).object().value(QStringLiteral("detail")).toString();
            const auto reason = err == QNetworkReply::NoError ? QStringLiteral("音频为空或不完整") : reply->errorString();
            emit errorOccurred(QStringLiteral("语音流失败 (HTTP %1) · %2").arg(httpStatus).arg(detail.isEmpty() ? reason : detail));
            return;
        }

        if (!trailing.isEmpty() && m_player) {
            if (!m_firstChunkSeen) {
                m_firstChunkSeen = true;
                emit firstAudioArrived(static_cast<double>(m_reqTimer.elapsed()));
            }
            m_bytesReceived += trailing.size();
            m_player->enqueuePcm(trailing);
        }

        if (keepPlayerOpen) {
            if (m_dialogueParams.liveSpeech) {
                // Don't count time spent paused by local backpressure as synthesis.
                const int cost = int(m_firstByteMs < 0 ? m_reqTimer.elapsed() : m_firstByteMs);
                m_lastCostMs = qMax(cost, m_lastCostMs * 2 / 3);
                m_prefetchMs = qMax(m_prefetchMs, qBound(2400, m_lastCostMs + 1000, 6000));
            }
            m_dialogueMs += m_reqTimer.elapsed();
            m_dialogueBytes += m_bytesReceived;
        }
        const double totalMs = keepPlayerOpen ? m_dialogueMs : m_reqTimer.elapsed();
        const double audioSec = (keepPlayerOpen ? m_dialogueBytes : m_bytesReceived) / 64000.0;
        const double rtf = (audioSec > 0.01) ? ((totalMs / 1000.0) / audioSec) : 0.0;
        emit synthesisFinished(totalMs, audioSec, rtf);

        if (keepPlayerOpen) {
            startNextQueuedClause();
        } else if (m_player) {
            m_player->markStreamEnd();
        }
    });
}

} // namespace monetvoice
