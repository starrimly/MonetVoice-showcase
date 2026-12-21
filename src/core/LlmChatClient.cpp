#include "core/LlmChatClient.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>

#include "core/SecurityAndLog.h"

namespace monetvoice {

namespace {
bool looksLikeModelError(int httpStatus, const QString& body) {
    if (httpStatus == 404) return true;
    const QString lower = body.toLower();
    return lower.contains(QStringLiteral("model_not_found")) ||
           lower.contains(QStringLiteral("model not found")) ||
           lower.contains(QStringLiteral("invalid model")) ||
           lower.contains(QStringLiteral("does not exist")) ||
           lower.contains(QStringLiteral("deprecated")) ||
           lower.contains(QStringLiteral("unknown model")) ||
           lower.contains(QStringLiteral("not supported"));
}
} // namespace

void LlmConfig::applyLiveSpeechStyle(bool emotions) {
    liveSpeech = true;
    // Only change automatic reasoning on the tested provider. Keep explicit choices.
    if (providerId == "opencode_go" && model == "deepseek-v4.1-flash" && reasoningEffort == "auto")
        reasoningEffort = "none";
    systemPrompt += QStringLiteral("\n这是实时通话。沿用当前语言和人设。开头用一句有实际内容的短句直接接话，"
                                   "用自然的标点停顿。中文首句尽量五到十个字。避免复述问题、固定开场白和舞台动作。");
    if (emotions)
        systemPrompt += QStringLiteral("根据语境在句首选用 [开心]、[温柔]、[激动]、[悲伤]、[平静] 或 [自然]。"
                                       "对方累了或难过时先温柔回应。语气不变时无需重复标注。");
    else systemPrompt += QStringLiteral("省略情绪标签。");
}

LlmChatClient::LlmChatClient(QObject* parent)
    : QObject(parent), m_sessionId(QStringLiteral("mv-") + QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    m_firstDeadline.setSingleShot(true);
    connect(&m_firstDeadline, &QTimer::timeout, this, [this]() {
        if (!m_reply || !m_speech.waitingForFirst()) return;
        m_firstOverdue = true;
        for (const auto& clause : m_speech.flushFirst()) emit clauseReady(clause.text, clause.emotion);
    });
}

QVector<AiProviderPreset> LlmChatClient::presets() {
    return {
        {QStringLiteral("deepseek"), QStringLiteral("DeepSeek 官方"),
         QStringLiteral("https://api.deepseek.com/v1"), QStringLiteral("deepseek-chat"),
         QStringLiteral("填写 DeepSeek 平台 API Key (sk-...)，自动同步最新模型")},
        {QStringLiteral("ollama"), QStringLiteral("本地 Ollama"),
         QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen2.5:7b"),
         QStringLiteral("本地 Ollama 免 API Key，点击「拉取模型」自动发现本机已安装模型")},
        {QStringLiteral("opencode_go"), QStringLiteral("OpenCode Go 订阅"),
         QStringLiteral("https://opencode.ai/zen/go/v1"), QStringLiteral("deepseek-v4.1-flash"),
         QStringLiteral("填写 OpenCode Go Personal API Key (oc_sk_...)，自动下拉同步在线模型")},
        {QStringLiteral("command_goat"), QStringLiteral("Command Goat 订阅"),
         QStringLiteral("https://api.commandcode.ai/provider/v1"), QStringLiteral("deepseek/deepseek-v4-flash"),
         QStringLiteral("填写 Command Code GOAT 订阅 API Key，自动从 /provider/v1/models 下拉获取模型")},
        {QStringLiteral("custom"), QStringLiteral("自定义 OpenAI 兼容"),
         QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen2.5"),
         QStringLiteral("支持 Ollama / LM Studio / SiliconFlow / OpenRouter 等任意 OpenAI 兼容接口")},
    };
}

AiProviderPreset LlmChatClient::presetById(const QString& id) {
    for (const auto& p : presets()) {
        if (p.id == id) return p;
    }
    return presets().first();
}

bool LlmChatClient::isLocalEndpoint(const QString& providerId, const QString& baseUrl) {
    if (providerId == QStringLiteral("ollama")) return true;
    const QString lower = baseUrl.toLower();
    return lower.contains(QStringLiteral("127.0.0.1")) || lower.contains(QStringLiteral("localhost")) ||
           lower.contains(QStringLiteral("::1")) || lower.contains(QStringLiteral(":11434"));
}

QString LlmChatClient::normalizeBaseUrl(QString url, const QString& providerId) {
    url = url.trimmed();
    while (url.endsWith(QLatin1Char('/'))) url.chop(1);
    if (url.endsWith(QStringLiteral("/chat/completions"))) {
        url.chop(QStringLiteral("/chat/completions").size());
    }
    if (url.endsWith(QStringLiteral("/api/tags"))) {
        url.chop(QStringLiteral("/api/tags").size());
    }
    if ((providerId == QStringLiteral("ollama") || url.contains(QStringLiteral(":11434"))) &&
        !url.endsWith(QStringLiteral("/v1"))) {
        if (url.endsWith(QStringLiteral("/api"))) url.chop(4);
        url += QStringLiteral("/v1");
    }
    return url;
}

QString LlmChatClient::ollamaNativeTagsUrl(QString url) {
    url = url.trimmed();
    while (url.endsWith(QLatin1Char('/'))) url.chop(1);
    if (url.endsWith(QStringLiteral("/chat/completions"))) {
        url.chop(QStringLiteral("/chat/completions").size());
    }
    if (url.endsWith(QStringLiteral("/v1"))) {
        url.chop(3);
    }
    if (url.endsWith(QStringLiteral("/api/tags"))) {
        return url;
    }
    if (url.endsWith(QStringLiteral("/api"))) {
        return url + QStringLiteral("/tags");
    }
    return url + QStringLiteral("/api/tags");
}

QStringList LlmChatClient::parseModelIds(const QByteArray& body) {
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    QStringList ids;
    auto collectArray = [&ids](const QJsonArray& arr) {
        for (const QJsonValue& v : arr) {
            if (v.isString()) {
                ids.append(v.toString());
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                QString id = o.value(QStringLiteral("id")).toString();
                if (id.isEmpty()) id = o.value(QStringLiteral("name")).toString();
                if (id.isEmpty()) id = o.value(QStringLiteral("model")).toString();
                if (!id.isEmpty()) ids.append(id);
            }
        }
    };

    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.contains(QStringLiteral("data"))) collectArray(root.value(QStringLiteral("data")).toArray());
        else if (root.contains(QStringLiteral("models"))) collectArray(root.value(QStringLiteral("models")).toArray());
    } else if (doc.isArray()) {
        collectArray(doc.array());
    }
    ids.removeDuplicates();
    std::sort(ids.begin(), ids.end());
    return ids;
}

void LlmChatClient::clearHistory() {
    abort();
    m_history = QJsonArray();
    m_sessionId = QStringLiteral("mv-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void LlmChatClient::setHistory(const QJsonArray& history) {
    abort();
    m_history = history;
    m_sessionId = QStringLiteral("mv-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void LlmChatClient::abort() {
    m_firstDeadline.stop();
    if (m_reply) {
        if (!m_history.isEmpty()) m_history.removeLast();
        QNetworkReply* old = m_reply;
        m_reply = nullptr;
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    m_sseBuffer.clear();
    m_tagFragment.clear();
    m_hiddenTags.clear();
    m_channelHeader.clear();
    m_inHeader = m_hiddenChannel = m_streamEnded = m_firstOverdue = false;
    m_speech = DialogueSpeech();
}

void LlmChatClient::fetchModels(const QString& providerId, const QString& baseUrl, const QString& apiKey) {
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply->deleteLater();
        m_modelsReply = nullptr;
    }
    const QString norm = normalizeBaseUrl(baseUrl, providerId);
    if (norm.isEmpty()) {
        emit modelsFetchFailed(providerId, QStringLiteral("Base URL 不能为空"));
        return;
    }

    const bool maybeOllama = (providerId == QStringLiteral("ollama") || norm.contains(QStringLiteral(":11434")));

    QNetworkRequest req{QUrl(norm + QStringLiteral("/models"))};
    req.setTransferTimeout(maybeOllama ? 5000 : 12000);
    if (!apiKey.trimmed().isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + apiKey.trimmed()).toUtf8());
    }
    if (providerId == QStringLiteral("opencode_go") || norm.contains(QStringLiteral("opencode.ai"), Qt::CaseInsensitive)) {
        req.setRawHeader("x-opencode-session", m_sessionId.toUtf8());
    }

    AppLogger::instance().info(QStringLiteral("LLM"),
                               QStringLiteral("正在拉取 [%1] 可用模型列表: %2/models").arg(providerId, norm));
    m_modelsReply = m_nam.get(req);
    QNetworkReply* reply = m_modelsReply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, providerId, baseUrl, maybeOllama]() {
        const bool isCurrent = (reply == m_modelsReply);
        if (isCurrent) m_modelsReply = nullptr;
        const auto err = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        if (!isCurrent) return;

        if (err != QNetworkReply::NoError) {
            if (maybeOllama) {
                fetchOllamaNativeTags(providerId, baseUrl);
                return;
            }
            const QString msg = SecurityUtils::redactSecrets(
                QStringLiteral("拉取模型失败 (HTTP %1): %2").arg(status).arg(reply->errorString()));
            AppLogger::instance().warn(QStringLiteral("LLM"), msg);
            emit modelsFetchFailed(providerId, msg);
            return;
        }

        const QStringList ids = parseModelIds(body);
        if (ids.isEmpty()) {
            if (maybeOllama) {
                fetchOllamaNativeTags(providerId, baseUrl);
                return;
            }
            emit modelsFetchFailed(providerId, QStringLiteral("接口返回成功但未解析到模型 ID，可直接手动输入模型名"));
            return;
        }

        AppLogger::instance().info(QStringLiteral("LLM"),
                                   QStringLiteral("[%1] 成功同步 %2 个可用模型").arg(providerId).arg(ids.size()));
        emit modelsFetched(providerId, ids);
    });
}

void LlmChatClient::fetchOllamaNativeTags(const QString& providerId, const QString& baseUrl) {
    const QString tagsUrl = ollamaNativeTagsUrl(baseUrl);
    QNetworkRequest req{QUrl(tagsUrl)};
    req.setTransferTimeout(5000);
    AppLogger::instance().info(QStringLiteral("LLM"),
                               QStringLiteral("尝试通过 Ollama 原生接口拉取本地模型: %1").arg(tagsUrl));
    m_modelsReply = m_nam.get(req);
    QNetworkReply* reply = m_modelsReply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, providerId]() {
        const bool isCurrent = (reply == m_modelsReply);
        if (isCurrent) m_modelsReply = nullptr;
        const auto err = reply->error();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        if (!isCurrent) return;

        if (err != QNetworkReply::NoError) {
            emit modelsFetchFailed(
                providerId,
                QStringLiteral("未检测到本机 Ollama 服务（请先启动 ollama serve，默认端口 11434）"));
            return;
        }
        const QStringList ids = parseModelIds(body);
        if (ids.isEmpty()) {
            emit modelsFetchFailed(
                providerId,
                QStringLiteral("本机 Ollama 已在线，但尚未拉取任何模型（可运行 ollama pull qwen2.5:7b）"));
            return;
        }
        AppLogger::instance().info(QStringLiteral("LLM"),
                                   QStringLiteral("[ollama] 已发现 %1 个本地模型").arg(ids.size()));
        emit modelsFetched(providerId, ids);
    });
}

void LlmChatClient::sendUserMessage(const QString& userText, const LlmConfig& cfg) {
    abort();
    const QString norm = normalizeBaseUrl(cfg.baseUrl, cfg.providerId);
    if (norm.isEmpty() || cfg.model.trimmed().isEmpty()) {
        emit errorOccurred(QStringLiteral("请先选择或填写接口地址与模型名称。"));
        return;
    }

    QJsonObject userMsg;
    userMsg[QStringLiteral("role")] = QStringLiteral("user");
    userMsg[QStringLiteral("content")] = userText;
    m_history.append(userMsg);

    QJsonArray messages;
    if (!cfg.systemPrompt.trimmed().isEmpty()) {
        QJsonObject sysMsg;
        sysMsg[QStringLiteral("role")] = QStringLiteral("system");
        sysMsg[QStringLiteral("content")] = cfg.systemPrompt.trimmed();
        messages.append(sysMsg);
    }
    const int startIdx = qMax(0, m_history.size() - 12);
    for (int i = startIdx; i < m_history.size(); ++i) {
        messages.append(m_history[i]);
    }

    const bool isLocal = isLocalEndpoint(cfg.providerId, norm);
    QJsonObject payload;
    payload[QStringLiteral("model")] = cfg.model.trimmed();
    payload[QStringLiteral("messages")] = messages;
    payload[QStringLiteral("stream")] = true;
    if (cfg.maxTokens > 0) payload[QStringLiteral("max_tokens")] = cfg.maxTokens;
    const QString effort = cfg.reasoningEffort.trimmed().toLower();
    if (!isLocal && !effort.isEmpty() && effort != QStringLiteral("auto")) {
        payload[QStringLiteral("reasoning_effort")] = effort;
    }
    const bool goVoice = cfg.liveSpeech && cfg.providerId == "opencode_go"
        && cfg.model.trimmed() == "deepseek-v4.1-flash";
    if (goVoice && effort == "none")
        payload["thinking"] = QJsonObject{{"type", "disabled"}};

    QNetworkRequest req{QUrl(norm + QStringLiteral("/chat/completions"))};
    if (goVoice) {
        req.setRawHeader("Accept", "text/event-stream");
        req.setRawHeader("Accept-Encoding", "identity");
        req.setPriority(QNetworkRequest::HighPriority);
    }
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    req.setTransferTimeout(isLocal ? 90000 : 30000);
    if (!cfg.apiKey.trimmed().isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + cfg.apiKey.trimmed()).toUtf8());
    }
    if (cfg.providerId == QStringLiteral("opencode_go") || norm.contains(QStringLiteral("opencode.ai"), Qt::CaseInsensitive)) {
        req.setRawHeader("x-opencode-session", m_sessionId.toUtf8());
    }

    m_fullAssistantText.clear();
    m_speech = DialogueSpeech(cfg.firstChunkChars);
    m_firstDeadline.setInterval(cfg.liveSpeech ? 220 : 320);
    m_sseBuffer.clear();

    AppLogger::instance().info(QStringLiteral("LLM"),
                               QStringLiteral("发起流式对话 provider=%1 model=%2").arg(cfg.providerId, cfg.model.trimmed()));
    emit requestStarted();
    m_reply = m_nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QNetworkReply* reply = m_reply;
    connect(reply, &QNetworkReply::requestSent, this, &LlmChatClient::requestSent);
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
        if (m_reply == reply && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() >= 200)
            emit headersReceived();
    });
    const QString providerId = cfg.providerId;
    const QString reqModel = cfg.model.trimmed();

    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (reply != m_reply) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 400) return;

        consumeEvents(reply->readAll(), false);
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply, providerId, reqModel]() {
        const bool isCurrent = (reply == m_reply);
        if (isCurrent) { m_reply = nullptr; m_firstDeadline.stop(); }
        const auto err = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray extra = reply->readAll();
        reply->deleteLater();
        if (!isCurrent) return;

        if (err != QNetworkReply::NoError && err != QNetworkReply::OperationCanceledError) {
            // Roll back failed user turn so history stays clean
            if (!m_history.isEmpty()) m_history.removeLast();
            const QString rawDetail = SecurityUtils::redactSecrets(QString::fromUtf8(extra).left(260));
            if (looksLikeModelError(status, rawDetail)) {
                AppLogger::instance().warn(QStringLiteral("LLM"),
                                           QStringLiteral("检测到模型不可用/已改名 (%1): %2").arg(reqModel, rawDetail));
                emit modelUnavailableDetected(providerId, reqModel, rawDetail);
            } else {
                const QString msg = SecurityUtils::redactSecrets(
                    QStringLiteral("对话请求失败 (HTTP %1): %2 %3").arg(status).arg(reply->errorString(), rawDetail));
                AppLogger::instance().error(QStringLiteral("LLM"), msg);
                emit errorOccurred(msg);
            }
            return;
        }
        consumeEvents(extra, true);
        if (m_fullAssistantText.trimmed().isEmpty()) {
            if (!m_history.isEmpty()) m_history.removeLast();
            emit errorOccurred(QStringLiteral("模型没有返回可朗读的正文，请检查模型和流式接口。"));
            return;
        }
        if (!m_fullAssistantText.trimmed().isEmpty()) {
            QJsonObject assistantMsg;
            assistantMsg[QStringLiteral("role")] = QStringLiteral("assistant");
            assistantMsg[QStringLiteral("content")] = m_fullAssistantText;
            m_history.append(assistantMsg);
            AppLogger::instance().recordChatTurn(providerId, reqModel, QStringLiteral("assistant"), m_fullAssistantText);
        }
        emit responseFinished(m_fullAssistantText);
    });
}

QString LlmChatClient::visibleContent(const QString& content, bool& thinking) {
    // Some OpenAI-compatible servers put reasoning and tool calls inside the content field.
    // Withhold only a possible split marker. Do not buffer the hidden text or delay ordinary speech.
    if (m_tagFragment.isEmpty() && m_hiddenTags.isEmpty() && !m_inHeader && !m_hiddenChannel &&
        !content.contains('<')) return content;
    static const QRegularExpression control(
        QStringLiteral(R"(<(/?)(think|thinking|reasoning|analysis|tool_call|function_call|tool_response|final|answer)(?:\s[^<>]{0,128})?>|<[|｜]([^|｜<>\r\n]{1,64})[|｜]>)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto chunk = m_tagFragment + content;
    m_tagFragment.clear();
    QString visible;
    auto append = [&](QStringView piece) {
        if (m_inHeader) {
            m_channelHeader.append(piece.left(qMax<qsizetype>(0, 32 - m_channelHeader.size())));
        } else if (!m_hiddenChannel && m_hiddenTags.isEmpty()) {
            visible.append(piece);
        }
    };
    qsizetype offset = 0;
    while (offset < chunk.size()) {
        const auto match = control.match(chunk, offset, QRegularExpression::PartialPreferCompleteMatch);
        if (!match.hasMatch() && !match.hasPartialMatch()) {
            append(QStringView(chunk).mid(offset));
            break;
        }
        append(QStringView(chunk).mid(offset, match.capturedStart() - offset));
        if (match.hasPartialMatch()) {
            m_tagFragment = chunk.mid(match.capturedStart());
            break;
        }
        offset = match.capturedEnd();
        const auto name = match.captured(2).toLower();
        if (!name.isEmpty()) {
            if (name == "final" || name == "answer") continue;
            if (match.captured(1).isEmpty()) {
                m_hiddenTags.append(name);
                thinking = true;
            } else if (!m_hiddenTags.isEmpty() && m_hiddenTags.last() == name) {
                m_hiddenTags.removeLast();
            }
            continue;
        }
        const auto marker = match.captured(3).toLower();
        if (marker == "begin_of_thought" || marker == "tool_call_begin") {
            m_hiddenChannel = true;
            thinking = true;
        } else if (marker == "channel" || marker == "start") {
            m_inHeader = true;
            m_channelHeader.clear();
        } else if (marker == "message" && m_inHeader) {
            m_inHeader = false;
            m_hiddenChannel = m_channelHeader.trimmed() != "final";
            m_channelHeader.clear();
            thinking |= m_hiddenChannel;
        } else if (marker == "end" || marker == "return" || marker == "end_of_thought" ||
                   marker == "tool_call_end") {
            m_inHeader = m_hiddenChannel = false;
        }
    }
    return visible;
}

void LlmChatClient::consumeEvents(const QByteArray& bytes, bool final) {
    if (m_streamEnded) return;
    m_sseBuffer.append(bytes);
    if (final) m_sseBuffer.append('\n');
    qsizetype nl;
    while ((nl = m_sseBuffer.indexOf('\n')) != -1) {
        const auto line = m_sseBuffer.left(nl).trimmed();
        m_sseBuffer.remove(0, nl + 1);
        if (!line.startsWith("data:")) continue;
        const QByteArray data = line.mid(5).trimmed();
        if (data == "[DONE]") {
            final = true;
            break;
        }
        const auto choices = QJsonDocument::fromJson(data).object().value(QStringLiteral("choices")).toArray();
        if (choices.isEmpty()) continue;
        const auto delta = choices.first().toObject().value(QStringLiteral("delta")).toObject();
        bool thinking = !delta["reasoning_content"].toString().isEmpty() ||
                        !delta["reasoning"].toString().isEmpty() || !delta["thinking"].toString().isEmpty();
        const auto body = delta["content"];
        QString raw = body.toString();
        if (body.isArray()) {
            for (const auto& part : body.toArray()) {
                const auto item = part.toObject();
                const auto type = item["type"].toString();
                if (type == "text" || type == "output_text") raw += item["text"].toString();
                if (type == "reasoning" || type == "thinking") thinking = true;
            }
        }
        const QString content = visibleContent(raw, thinking);
        if (thinking) emit thinkingDeltaReceived();
        if (content.isEmpty() || (m_fullAssistantText.isEmpty() && content.trimmed().isEmpty())) continue;
        m_fullAssistantText += content;
        emit deltaReceived(content);
        for (const auto& clause : m_speech.push(content)) emit clauseReady(clause.text, clause.emotion);
        if (!final && m_speech.waitingForFirst()) {
            if (m_firstOverdue) {
                for (const auto& clause : m_speech.flushFirst()) emit clauseReady(clause.text, clause.emotion);
            } else if (!m_firstDeadline.isActive()) {
                m_firstDeadline.start();
            }
        }
    }
    if (final) {
        m_firstDeadline.stop();
        m_streamEnded = true;
        m_sseBuffer.clear();
        for (const auto& clause : m_speech.push({}, true)) emit clauseReady(clause.text, clause.emotion);
    }
}

} // namespace monetvoice
