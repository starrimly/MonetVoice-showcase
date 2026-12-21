#include "ui/MainWindow.h"
#include "ui/CompanionTools.h"
#include "ui/EnginePanel.h"
#include "ui/ProsodyTools.h"
#include <QFile>
#include <QSignalBlocker>
#include <QTabWidget>

#include <algorithm>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMediaDevices>
#include <QMenu>
#include <QMessageBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QUuid>
#include <QSettings>
#include <QShortcut>
#include <QUrl>
#include <QVBoxLayout>

#include "core/SecurityAndLog.h"
#include "theme/MaterialIcons.h"
#include "theme/ThemeManager.h"
#include "theme/WindowBackdrop.h"

namespace monetvoice {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("MonetVoice · 本地语音工作台"));
    resize(1160, 780);
    setMinimumSize(980, 660);

    m_player = new StreamAudioPlayer(32000, this);
    m_mic = new MicVoiceCapturer(this);
    m_backend = new BackendManager(this);
    m_tts = new TtsStreamClient(m_player, this);
    m_tts->setAuthToken(m_backend->sessionToken());
    m_llm = new LlmChatClient(this);
    m_conversation = new ConversationController(m_mic, m_player, m_llm, m_tts, this);
    m_conversation->configureEndpoint(m_backend->baseUrl(), m_backend->sessionToken());
    connect(m_backend, &BackendManager::sessionTokenUpdated, this, [this](const QString& token) {
        m_conversation->configureEndpoint(m_backend->baseUrl(), token);
    });

    setupUi();
    loadSavedSettings();
    applyThemeVisuals();

    // Always keep TtsStreamClient auth token synced with BackendManager (prevents 401 on re-attach!)
    connect(m_backend, &BackendManager::sessionTokenUpdated, m_tts, &TtsStreamClient::setAuthToken);
    connect(m_tts, &TtsStreamClient::authMismatchDetected, this, [this]() {
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 正在同步会话..."));
        m_orb->setSubtitle(QStringLiteral("检测到旧版语音后端，正在自动重启并同步会话令牌..."));
        m_voicesFetched = false;
        m_backend->restartBackend();
    });

    // Global shortcuts: Esc (barge-in), Ctrl+M (continuous mic call), Ctrl+Shift+N (new session)
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, &MainWindow::onInterruptClicked);
    auto* micSc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+M")), this);
    connect(micSc, &QShortcut::activated, this, &MainWindow::onToggleMicCallClicked);
    auto* newSessSc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+N")), this);
    connect(newSessSc, &QShortcut::activated, this, &MainWindow::startNewSession);

    m_saveSettingsTimer.setSingleShot(true);
    m_saveSettingsTimer.setInterval(1200);
    connect(&m_saveSettingsTimer, &QTimer::timeout, this, &MainWindow::saveSettings);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &MainWindow::applyThemeVisuals);

    // Wire AppLogger -> Settings Log Console
    connect(&AppLogger::instance(), &AppLogger::entryLogged, this, [this](const QString& line) {
        if (!m_logView) return;
        m_logView->appendPlainText(line);
        if (m_logView->document()->blockCount() > 500) {
            QTextCursor c(m_logView->document());
            c.movePosition(QTextCursor::Start);
            c.movePosition(QTextCursor::Down, QTextCursor::KeepAnchor, 100);
            c.removeSelectedText();
        }
    });
    m_chatHtmlTimer.setSingleShot(true);
    m_chatHtmlTimer.setInterval(40);
    connect(&m_chatHtmlTimer, &QTimer::timeout, this, &MainWindow::refreshChatHtml);

    AppLogger::instance().info(QStringLiteral("APP"),
                               QStringLiteral("MonetVoice %1 启动").arg(QCoreApplication::applicationVersion()));

    // Wire Audio Playback Visualizer -> Voice Orb
    connect(m_player, &StreamAudioPlayer::audioLevelUpdated, this, [this](float rms, const QVector<float>& bars) {
        if (m_player->isPlaying()) {
            m_orb->pushAudioLevel(rms, bars);
        }
    });
    connect(m_player, &StreamAudioPlayer::playbackInterrupted, m_mic, [mic = m_mic]() { mic->setEchoDucking(false); });
    connect(m_player, &StreamAudioPlayer::outputError, this, [this]() {
        m_orb->setSubtitle(QStringLiteral("播放设备不可用，请检查输出设备。已接收的语音仍可保存。"));
    });
    connect(m_player, &StreamAudioPlayer::playbackStarted, this, [this]() {
        m_mic->setEchoDucking(true);
        m_orb->setState(VoiceOrbWidget::State::Speaking);
        m_orb->setSubtitle(m_mic->isListening()
                               ? QStringLiteral("实时流式通话中 · 直接开口或按 Esc 可瞬间打断")
                               : QStringLiteral("正在实时流式发声 · 按 Esc 可随时打断"));
        updateStudioVadBadge(QStringLiteral("● 正在流式发声"), true);
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 正在实时流式播报"));
    });
    connect(m_player, &StreamAudioPlayer::playbackFinished, this, [this]() {
        m_mic->setEchoDucking(false);
        const bool micOn = m_mic->isListening();
        m_orb->setState(micOn ? VoiceOrbWidget::State::Listening : VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(micOn
                               ? QStringLiteral("麦克风聆听中 · 请直接自然说话...")
                               : QStringLiteral("实时流式待命 · 点击上方麦克风通话或输入文本按 Enter"));
        updateStudioVadBadge(micOn ? QStringLiteral("● 实时聆听中") : QStringLiteral("● 语音待命"), micOn);
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 实时语音就绪"));
    });

    // Wire Real-Time Microphone VAD + Local FunASR -> Live Voice GPT Loop
    connect(m_mic, &MicVoiceCapturer::micLevelUpdated, this, [this](float rms, const QVector<float>& bars) {
        if (m_micMeter) m_micMeter->setValue(qBound(0, static_cast<int>(rms * 100.0f), 100));
        if (m_mic->isListening() && !m_player->isPlaying()) {
            m_orb->pushAudioLevel(rms, bars);
        }
    });
    connect(m_mic, &MicVoiceCapturer::vadMetricsUpdated, this, [this](float rawRms, float effThresh, bool inSpeech) {
        if (m_vadDebugLbl) {
            m_vadDebugLbl->setText(QStringLiteral("RMS %1 / 门限 %2%3")
                                       .arg(rawRms, 0, 'f', 3)
                                       .arg(effThresh, 0, 'f', 3)
                                       .arg(inSpeech ? QStringLiteral(" · 拾音中") : QString()));
        }
    });
    connect(m_mic, &MicVoiceCapturer::speechStarted, this, [this]() {
        if (m_autoEmotionShift && m_fastReply->isChecked()) m_tts->prepareVoice(currentParams());
        m_orb->setState(VoiceOrbWidget::State::Listening);
        m_orb->setSubtitle(m_mic->isManualCapturing()
                               ? QStringLiteral("精准录音中 · 说完后再次点击完成发送")
                               : QStringLiteral("检测到人声 · 正在实时拾音，停顿后自动发送..."));
        updateStudioVadBadge(QStringLiteral("● 检测到人声"), true);
    });
    connect(m_mic, &MicVoiceCapturer::speechRejected, this, [this]() {
        if (!m_mic->isManualCapturing()) {
            m_pttBtn->setText(QStringLiteral("点击说话（精准整句）"));
            m_pttBtn->setVariant(MdButton::Variant::Filled);
        }
        const bool micOn = m_mic->isListening();
        m_orb->setState(micOn ? VoiceOrbWidget::State::Listening : VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(micOn ? QStringLiteral("麦克风聆听中 · 请直接自然说话...")
                                 : QStringLiteral("实时流式待命"));
        updateStudioVadBadge(micOn ? QStringLiteral("● 实时聆听中") : QStringLiteral("● 语音待命"), micOn);
    });
    connect(m_conversation, &ConversationController::partialText, this, [this](const QString& text) {
        if (m_liveUserLbl) m_liveUserLbl->setText(QStringLiteral("你（识别中）  ") + text.right(100));
    });
    connect(m_conversation, &ConversationController::recognitionPending, this, [this]() {
        m_pttBtn->setText(QStringLiteral("点击说话（精准整句）"));
        m_pttBtn->setVariant(MdButton::Variant::Filled);
        m_orb->setState(VoiceOrbWidget::State::Thinking);
        m_orb->setSubtitle(QStringLiteral("正在确认最后几个字…"));
        updateStudioVadBadge(QStringLiteral("● 语音识别中"), true);
    });
    connect(m_mic, &MicVoiceCapturer::captureReady, this, [this] {
        const bool manual = m_mic->isManualCapturing();
        m_orb->setSubtitle(manual ? QStringLiteral("正在录音 · 再次点击发送") : QStringLiteral("已连接麦克风 · 可以直接说话"));
        updateStudioVadBadge(manual ? QStringLiteral("● 精准拾音中") : QStringLiteral("● 实时聆听中"), true);
        m_liveUserLbl->setText(QStringLiteral("麦克风已就绪 · %1").arg(m_mic->activeFormatSummary()));
    });
    connect(m_mic, &MicVoiceCapturer::errorOccurred, this, [this](const QString& err) {
        m_orb->setSubtitle(err);
        m_pttBtn->setText(QStringLiteral("点击说话（精准整句）"));
        m_pttBtn->setVariant(MdButton::Variant::Filled);
        m_micCallBtn->setText(QStringLiteral("连续自动通话"));
        m_micCallBtn->setVariant(MdButton::Variant::Tonal);
        updateStudioVadBadge(QStringLiteral("⚠ 麦克风异常"), false);
        AppLogger::instance().error(QStringLiteral("MIC"), err);
    });
    connect(m_conversation, &ConversationController::transcribed, this, [this](const QString& text, double asrMs) {
        if (m_liveUserLbl) {
            m_liveUserLbl->setText(QStringLiteral("你：%1  (%2 ms)").arg(text).arg(qRound(asrMs)));
        }
        if (m_liveAiLbl) {
            m_liveAiLbl->setText(QStringLiteral("AI：正在实时生成回复并准备流式发声..."));
        }
        updateStudioVadBadge(QStringLiteral("● AI 流式思考"), true);
        AppLogger::instance().perf(QStringLiteral("ASR"), QStringLiteral("判停至最终结果 %1 ms").arg(qRound(asrMs)));
        sendDialogueTurn(text, true);
    });
    connect(m_conversation, &ConversationController::noSpeech, this, [this](double asrMs) {
        const bool micOn = m_mic->isListening();
        m_orb->setState(micOn ? VoiceOrbWidget::State::Listening : VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(QStringLiteral("未识别到清晰人声 (%1 ms) · 请靠近麦克风或在系统设置检查设备").arg(qRound(asrMs)));
        updateStudioVadBadge(micOn ? QStringLiteral("● 实时聆听中") : QStringLiteral("● 未检测到人声"), micOn);
        if (m_liveUserLbl) {
            m_liveUserLbl->setText(QStringLiteral("提示：说话时观察上方拾音音量条是否跳动；若不跳动请在「系统设置」切换正确麦克风。"));
        }
    });

    // Wire TTS Client
    connect(m_tts, &TtsStreamClient::synthesisStarted, this, [this]() {
        m_orb->setState(VoiceOrbWidget::State::Thinking);
        m_orb->setSubtitle(QStringLiteral("正在合成首段语音..."));
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 首句极速解码中..."));
    });
    connect(m_tts, &TtsStreamClient::firstAudioArrived, this, [this](double ttfaMs) {
        m_ttfaValue->setText(QStringLiteral("%1 ms").arg(qRound(ttfaMs)));
        if (m_chatVoiceStatusLbl) {
            m_chatVoiceStatusLbl->setText(QStringLiteral("● 实时播报中 · 首包 %1 ms").arg(qRound(ttfaMs)));
        }
        AppLogger::instance().perf(QStringLiteral("TTS"), QStringLiteral("首包延迟 TTFA = %1 ms").arg(qRound(ttfaMs)));
    });
    connect(m_tts, &TtsStreamClient::synthesisFinished, this, [this](double totalMs, double audioSec, double rtf) {
        if (audioSec > 0.01) {
            m_durValue->setText(QStringLiteral("%1 s").arg(audioSec, 0, 'f', 2));
            m_rtfValue->setText(QStringLiteral("%1x").arg(rtf > 0.001 ? (1.0 / rtf) : 0.0, 0, 'f', 1));
            AppLogger::instance().perf(QStringLiteral("TTS"),
                                       QStringLiteral("合成完成: 时长=%1s 耗时=%2ms RTF=%3")
                                           .arg(audioSec, 0, 'f', 2)
                                           .arg(qRound(totalMs))
                                           .arg(rtf, 0, 'f', 3));
        }
    });
    connect(m_tts, &TtsStreamClient::errorOccurred, this, [this](const QString& err) {
        m_orb->setState(VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(err);
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("⚠ ") + err.left(48));
        AppLogger::instance().error(QStringLiteral("TTS"), err);
    });
    connect(m_tts, &TtsStreamClient::catalogFailed, this, [this] { m_voicesFetched = false; });
    connect(m_tts, &TtsStreamClient::voicesLoaded, this,
            [this](const QVector<VoiceCharacter>& chars, const QStringList& presets, const QString& currentKey) {
                m_characters = chars;
                m_emotionList = presets;

                const bool savedExists = std::any_of(chars.cbegin(), chars.cend(), [this](const VoiceCharacter& c) {
                    return c.key == m_savedCharKey;
                });
                const QString preferredKey = savedExists ? m_savedCharKey : currentKey;
                if (!presets.contains(m_selectedEmotion)) m_selectedEmotion = QStringLiteral("default");
                populateVoices(preferredKey);
                if (!m_savedCharKey.isEmpty() && m_savedCharKey != currentKey && m_charCombo &&
                    m_charCombo->currentData().toString() == m_savedCharKey) {
                    m_tts->switchCharacter(m_savedCharKey);
                }

                QStringList ordered = {QStringLiteral("default"), QStringLiteral("平静"), QStringLiteral("开心"),
                                       QStringLiteral("温柔"),    QStringLiteral("激动"), QStringLiteral("悲伤"),
                                       QStringLiteral("愤怒")};
                for (const QString& p : presets) {
                    if (!ordered.contains(p)) ordered.append(p);
                }

                // Studio emotion chips
                auto* lay = qobject_cast<QHBoxLayout*>(m_emotionBar->layout());
                if (lay) {
                    while (QLayoutItem* item = lay->takeAt(0)) {
                        if (item->widget()) item->widget()->deleteLater();
                        delete item;
                    }
                    for (const QString& emo : ordered) {
                        if (!presets.contains(emo)) continue;
                        const QString display = (emo == QStringLiteral("default")) ? QStringLiteral("自然") : emo;
                        auto* chip = new MdChip(display, m_emotionBar);
                        chip->setProperty("emotionKey", emo);
                        m_emotionGroup->addButton(chip);
                        lay->addWidget(chip);
                        if (emo == m_selectedEmotion) chip->setChecked(true);
                        connect(chip, &QPushButton::clicked, this, [this, emo]() { syncEmotionSelection(emo); });
                    }
                    lay->addStretch();
                }

                // Chat emotion dropdown
                if (m_chatEmoCombo) {
                    m_chatEmoCombo->blockSignals(true);
                    m_chatEmoCombo->clear();
                    for (const QString& emo : ordered) {
                        if (!presets.contains(emo)) continue;
                        const QString display = (emo == QStringLiteral("default")) ? QStringLiteral("自然") : emo;
                        m_chatEmoCombo->addItem(display, emo);
                    }
                    const int eIdx = m_chatEmoCombo->findData(m_selectedEmotion);
                    if (eIdx >= 0) m_chatEmoCombo->setCurrentIndex(eIdx);
                    m_chatEmoCombo->blockSignals(false);
                    m_refEmotion->blockSignals(true);
                    m_refEmotion->clear();
                    for (int i = 0; i < m_chatEmoCombo->count(); ++i)
                        m_refEmotion->addItem(m_chatEmoCombo->itemText(i), m_chatEmoCombo->itemData(i));
                    m_refEmotion->setCurrentIndex(m_chatEmoCombo->currentIndex());
                    m_refEmotion->blockSignals(false);
                }
                refreshReferenceStatus();

                AppLogger::instance().info(QStringLiteral("TTS"),
                                           QStringLiteral("已加载 %1 个音色角色与 %2 种情绪预设").arg(chars.size()).arg(presets.size()));
            });
    connect(m_tts, &TtsStreamClient::characterSwitched, this, [this](const QString& key, const QString& name, double ms) {
        m_orb->setSubtitle(QStringLiteral("已切换至 %1 · 耗时 %2 ms").arg(name).arg(qRound(ms)));
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 音色已就绪"));
        AppLogger::instance().info(QStringLiteral("TTS"), QStringLiteral("切换音色 -> %1(%2) 耗时 %3ms").arg(name, key).arg(qRound(ms)));
    });

    // Wire Backend Health
    connect(m_backend, &BackendManager::healthUpdated, this, [this](const EngineHealth& h) {
        m_conversation->setStreamingAvailable(h.online && h.streamingAsr);
        m_streamingAsr->setText(!h.online ? QStringLiteral("流式识别与实时字幕") :
            h.streamingAsr ? QStringLiteral("流式识别与实时字幕 · 已就绪") : QStringLiteral("流式识别 · 当前使用整句"));
        const auto& pal = ThemeManager::instance().palette();
        if (!h.online) {
            m_statusBadge->setText(QStringLiteral("● 正在启动引擎..."));
            m_statusBadge->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:12px;padding:4px 12px;font-weight:600;")
                                             .arg(pal.surfaceContainerHigh.name(), pal.onSurfaceVariant.name()));
            m_vramBadge->setText(QStringLiteral("设备待连接"));
        } else if (!h.warmedUp) {
            m_statusBadge->setText(QStringLiteral("● CUDA 预热中..."));
            m_statusBadge->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:12px;padding:4px 12px;font-weight:600;")
                                             .arg(pal.primaryContainer.name(), pal.onPrimaryContainer.name()));
            m_vramBadge->setText(QStringLiteral("VRAM %1 / %2 GB")
                                     .arg(h.vramUsedMb / 1024.0, 0, 'f', 2)
                                     .arg(h.vramTotalMb / 1024.0, 0, 'f', 1));
            if (!m_voicesFetched) {
                m_voicesFetched = true;
                m_tts->fetchVoices();
            }
        } else {
            m_statusBadge->setText(h.keepWarm ? QStringLiteral("● 实时就绪 · GPU保活") : QStringLiteral("● 实时就绪"));
            m_statusBadge->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:12px;padding:4px 12px;font-weight:600;")
                                             .arg(pal.successContainer.name(), pal.success.name()));
            m_vramBadge->setText(QStringLiteral("VRAM %1 / %2 GB")
                                     .arg(h.vramUsedMb / 1024.0, 0, 'f', 2)
                                     .arg(h.vramTotalMb / 1024.0, 0, 'f', 1));
            if (!m_voicesFetched) {
                m_voicesFetched = true;
                m_tts->fetchVoices();
            }
            if (!m_startupCheckDone) {
                m_startupCheckDone = true;
                runSelfCheck(true);
            }
        }
    });
    connect(m_backend, &BackendManager::logLine, this, [](const QString& line) {
        AppLogger::instance().info(QStringLiteral("ENGINE"), line);
    });

    // Wire LLM -> Real-Time Streaming TTS with Dynamic Emotion Shift
    connect(m_llm, &LlmChatClient::modelsFetched, this, [this](const QString& providerId, const QStringList& models) {
        auto& prof = m_providerProfiles[providerId];
        prof.cachedModels = models;
        if (providerId == m_activeProviderId) {
            const QString cur = m_modelCombo->currentText().trimmed();
            const QString target = models.contains(cur) ? cur : models.first();
            populateModelCombo(models, target);
            m_modelStatusLbl->setText(QStringLiteral("已同步 %1 个最新在线模型").arg(models.size()));
            saveSettings();
        }
    });
    connect(m_llm, &LlmChatClient::modelsFetchFailed, this, [this](const QString& providerId, const QString& reason) {
        if (providerId == m_activeProviderId) m_modelStatusLbl->setText(reason);
    });
    connect(m_llm, &LlmChatClient::modelUnavailableDetected, this,
            [this](const QString& providerId, const QString& badModel, const QString&) {
                appendChatBubble(QStringLiteral("系统容错"),
                                 QStringLiteral("模型「%1」可能已下架或改名，正在自动拉取最新可用模型列表，请在上方下拉框一键切换。")
                                     .arg(badModel),
                                 false);
                m_conversation->replyFailed();
                m_tts->finishDialogueSession();
                if (providerId == m_activeProviderId) onRefreshModelsClicked();
            });
    connect(m_llm, &LlmChatClient::thinkingDeltaReceived, this, [this]() {
        if (!m_thinkingNotified) {
            m_thinkingNotified = true;
            m_orb->setState(VoiceOrbWidget::State::Thinking);
            m_orb->setSubtitle(QStringLiteral("AI 正在深度思考，首句生成后立即流式发声..."));
            updateStudioVadBadge(QStringLiteral("● AI 深度思考中"), true);
            if (m_liveAiLbl && m_lastLiveAiText.isEmpty()) {
                m_liveAiLbl->setText(QStringLiteral("AI：正在思考中（可在对话页将「思考强度」设为「关闭」以获得极速首包）..."));
            }
            if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● AI 思考中..."));
        }
    });
    connect(m_llm, &LlmChatClient::deltaReceived, this, [this](const QString& delta) {
        if (!m_currentSession.messages.isEmpty() && !m_currentSession.messages.last().isUser) {
            m_currentSession.messages.last().text += delta;
            scheduleChatHtmlRefresh();
        }
        m_lastLiveAiText += delta;
        if (m_liveAiLbl) {
            const QString charName = m_charCombo->currentText().section(QLatin1Char(' '), 0, 0);
            const QString clean = m_lastLiveAiText.trimmed();
            const QString preview = (clean.size() > 160) ? (QStringLiteral("…") + clean.right(158)) : clean;
            m_liveAiLbl->setText(QStringLiteral("%1：%2").arg(charName.isEmpty() ? QStringLiteral("AI") : charName, preview));
        }
    });
    connect(m_llm, &LlmChatClient::clauseReady, this, [this](const QString&, const QString& detectedEmotion) {
        if (!m_autoSpeakInChat && !m_activeTurnFromMic) return;
        const QString emo = m_autoEmotionShift ? detectedEmotion : QString();
        if (!emo.isEmpty() && m_chatVoiceStatusLbl) {
            m_chatVoiceStatusLbl->setText(QStringLiteral("● 情感流式播报 [%1]").arg(emo));
        }
    });
    connect(m_llm, &LlmChatClient::responseFinished, this, [this](const QString&) {
        m_chatHtmlTimer.stop();
        refreshChatHtml();
        refreshStudioFeed();
        persistCurrentSession();
    });
    connect(m_llm, &LlmChatClient::errorOccurred, this, [this](const QString& err) {
        // Clean up empty placeholder assistant bubble on failure
        if (!m_currentSession.messages.isEmpty() && !m_currentSession.messages.last().isUser &&
            m_currentSession.messages.last().text.trimmed().isEmpty()) {
            m_currentSession.messages.removeLast();
            refreshChatHtml();
        }
        // Automatic primary -> backup LLM failover on 429/5xx/timeout!
        if (m_lastLiveAiText.isEmpty() && !m_failoverTried && !m_backupProviderId.isEmpty() && m_backupProviderId != m_activeProviderId &&
            !m_lastSentUserText.isEmpty()) {
            const auto& bk = m_providerProfiles[m_backupProviderId];
            const bool bkLocal = (m_backupProviderId == QStringLiteral("ollama") ||
                                  bk.baseUrl.contains(QStringLiteral("127.0.0.1")) ||
                                  bk.baseUrl.contains(QStringLiteral("localhost")));
            if (!bk.baseUrl.isEmpty() && (!bk.apiKey.isEmpty() || bkLocal)) {
                m_failoverTried = true;
                const auto bkPreset = LlmChatClient::presetById(m_backupProviderId);
                AppLogger::instance().warn(QStringLiteral("LLM"),
                                           QStringLiteral("主服务商异常，自动故障转移至备用服务商 [%1]").arg(bkPreset.displayName));
                appendChatBubble(QStringLiteral("自动容灾"),
                                 QStringLiteral("主接口异常，已自动切换至备用服务商「%1」继续回复...").arg(bkPreset.displayName),
                                 false);
                const QString charName = m_charCombo->currentText().section(QLatin1Char(' '), 0, 0);
                appendChatBubble(charName.isEmpty() ? QStringLiteral("助手") : charName, QString(), false);
                LlmConfig bkCfg = currentLlmConfig();
                bkCfg.providerId = m_backupProviderId;
                bkCfg.baseUrl = bk.baseUrl;
                bkCfg.systemPrompt = m_llmSysEdit->text().trimmed() +
                    SessionStore::instance().companionPrompt(m_savedCharKey, bkCfg.baseUrl);
                bkCfg.apiKey = bk.apiKey;
                bkCfg.model = bk.model.isEmpty() ? bkPreset.defaultModel : bk.model;
                m_llm->sendUserMessage(m_lastSentUserText, bkCfg);
                return;
            }
        }
        m_conversation->replyFailed();
        appendChatBubble(QStringLiteral("系统提示"), err, false);
        if (m_liveAiLbl) m_liveAiLbl->setText(QStringLiteral("⚠ ") + err);
        const bool micOn = m_mic->isListening();
        m_orb->setState(micOn ? VoiceOrbWidget::State::Listening : VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(err.left(68));
        updateStudioVadBadge(micOn ? QStringLiteral("● 实时聆听中") : QStringLiteral("⚠ 对话异常"), micOn);
        m_tts->finishDialogueSession();
    });

    // System Tray & Voice Notification Center poller
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        m_tray = new QSystemTrayIcon(this);
        auto* trayMenu = new QMenu(this);
        trayMenu->addAction(QStringLiteral("显示 MonetVoice"), this, [this]() { showNormal(); raise(); activateWindow(); });
        trayMenu->addAction(QStringLiteral("开启 / 停止连续语音通话 (Ctrl+M)"), this, &MainWindow::onToggleMicCallClicked);
        trayMenu->addAction(QStringLiteral("瞬间打断播报 (Esc)"), this, &MainWindow::onInterruptClicked);
        auto* dndAct = trayMenu->addAction(QStringLiteral("切换通知免打扰"));
        connect(dndAct, &QAction::triggered, this, [this]() {
            if (m_dndChip) m_dndChip->setChecked(!m_dndChip->isChecked());
            else m_dndEnabled = !m_dndEnabled;
        });
        trayMenu->addSeparator();
        trayMenu->addAction(QStringLiteral("退出程序"), qApp, &QApplication::quit);
        m_tray->setContextMenu(trayMenu);
        m_tray->setToolTip(QStringLiteral("MonetVoice %1 · 实时语音对话").arg(QCoreApplication::applicationVersion()));
        connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::DoubleClick) { showNormal(); raise(); activateWindow(); }
        });
        m_tray->show();
    }
    m_notifyPollTimer.setInterval(2500);
    connect(&m_notifyPollTimer, &QTimer::timeout, this, [this]() {
        if (!m_backend->health().online) return;
        m_tts->pollNotifications([this](const QJsonArray& items) {
            for (const QJsonValue& v : items) {
                const QJsonObject o = v.toObject();
                const QString title = o.value(QStringLiteral("title")).toString();
                const QString msg = o.value(QStringLiteral("message")).toString();
                const QString ch = o.value(QStringLiteral("character")).toString();
                const QString emo = o.value(QStringLiteral("emotion")).toString();
                AppLogger::instance().info(QStringLiteral("NOTIFY"), QStringLiteral("收到通知 · %1 字").arg(msg.size()));
                if (m_tray) m_tray->showMessage(title, msg, QSystemTrayIcon::Information, 5000);
                if (!m_dndEnabled && !msg.isEmpty() && !m_player->isPlaying() && !m_mic->isListening()) {
                    TtsParams p = currentParams();
                    if (!ch.isEmpty()) {
                        p.character = ch;
                        p.customRefWav.clear();
                        p.customRefText.clear();
                        p.language = "auto";
                    }
                    if (!emo.isEmpty()) p.emotion = emo;
                    m_tts->speakRealtime(msg, p);
                }
            }
        });
    });
    m_notifyPollTimer.start();

    m_abPollTimer.setInterval(1500);
    connect(&m_abPollTimer, &QTimer::timeout, this, [this]() {
        if (m_abActiveJobId.isEmpty()) { m_abPollTimer.stop(); return; }
        const auto jobId = m_abActiveJobId;
        m_tts->pollAudiobookJob(jobId, [this, jobId](bool ok, const QJsonObject& job) {
            if (!ok || jobId != m_abActiveJobId) return;
            const QString st = job.value(QStringLiteral("status")).toString();
            const int done = job.value(QStringLiteral("done_chapters")).toInt();
            const int total = job.value(QStringLiteral("total_chapters")).toInt();
            const QString cur = job.value(QStringLiteral("current_chapter")).toString();
            if (m_abStatusLbl) {
                m_abStatusLbl->setText(st == QStringLiteral("error")
                    ? QStringLiteral("导出失败 · %1").arg(job.value(QStringLiteral("error")).toString())
                    : QStringLiteral("导出进度：%1 / %2 章 · %3").arg(done).arg(total).arg(cur));
            }
            if (st == "cancelled") m_abStatusLbl->setText(QStringLiteral("已取消导出，已完成的章节保留"));
            if (st == "done" || st == "error" || st == "cancelled") {
                m_abPollTimer.stop();
                m_abActiveJobId.clear();
                if (st == QStringLiteral("done") && m_tray) {
                    m_tray->showMessage(QStringLiteral("有声书导出完成"),
                                        QStringLiteral("《%1》已导出至 %2").arg(m_abBookTitle, job.value(QStringLiteral("out_dir")).toString()),
                                        QSystemTrayIcon::Information, 5000);
                }
            }
        });
    });

    const auto existingSessions = SessionStore::instance().listSessions();
    if (!existingSessions.isEmpty()) {
        loadSessionById(existingSessions.first().id);
    } else {
        startNewSession();
    }
    refreshSessionLists();
    refreshDataStats();

    qApp->installEventFilter(this);
    m_backend->startOrAttach();
}

MainWindow::~MainWindow() {
    m_mic->stopListening();
    persistCurrentSession();
    saveSettings();
    m_backend->stopOwnedBackend();
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    WindowBackdrop::applyTitleBarTheme(this, ThemeManager::instance().palette());
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_studioInput && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && !(ke->modifiers() & Qt::ShiftModifier)) {
            onSpeakClicked();
            return true;
        }
    }
    // Space bar push/toggle-to-talk on Studio page when no text input has focus
    if (event->type() == QEvent::KeyPress && isActiveWindow() && m_pages && m_pages->currentIndex() == 0) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Space && !ke->isAutoRepeat() && ke->modifiers() == Qt::NoModifier) {
            QWidget* fw = QApplication::focusWidget();
            const bool inTextInput = qobject_cast<QLineEdit*>(fw) || qobject_cast<QPlainTextEdit*>(fw) ||
                                     qobject_cast<QTextEdit*>(fw);
            if (!inTextInput) {
                onTogglePttClicked();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::setupUi() {
    auto* root = new QWidget(this);
    root->setObjectName(QStringLiteral("RootCanvas"));
    auto* rootV = new QVBoxLayout(root);
    rootV->setContentsMargins(0, 0, 0, 0);
    rootV->setSpacing(0);

    rootV->addWidget(buildTopBar());

    auto* bodyH = new QHBoxLayout();
    bodyH->setContentsMargins(0, 0, 0, 0);
    bodyH->setSpacing(0);
    bodyH->addWidget(buildNavRail());

    m_pages = new QStackedWidget(root);
    auto scrollable = [this](QWidget* page) {
        auto* area = new QScrollArea(m_pages);
        area->setWidgetResizable(true);
        area->setFrameShape(QFrame::NoFrame);
        area->setBackgroundRole(QPalette::NoRole);
        area->viewport()->setAutoFillBackground(false);
        area->setWidget(page);
        page->setAutoFillBackground(false);
        return area;
    };
    m_pages->addWidget(scrollable(buildStudioPage()));
    m_pages->addWidget(buildChatPage());
    m_pages->addWidget(buildAudiobookPage());
    m_pages->addWidget(buildDataManagerPage());
    m_pages->addWidget(scrollable(buildTuningPage()));
    m_pages->addWidget(buildSystemSettingsPage());
    bodyH->addWidget(m_pages, 1);

    rootV->addLayout(bodyH, 1);
    setCentralWidget(root);
}

QWidget* MainWindow::buildTopBar() {
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("TopBar"));
    bar->setFixedHeight(60);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(18, 8, 20, 8);
    h->setSpacing(10);

    m_catLogoLbl = new QLabel(bar);
    m_catLogoLbl->setFixedSize(34, 34);
    m_catLogoLbl->setAlignment(Qt::AlignCenter);
    h->addWidget(m_catLogoLbl);

    auto* titleLbl = new QLabel(QStringLiteral("MonetVoice"), bar);
    titleLbl->setFont(ThemeManager::displayFont(18, QFont::Bold));
    auto* subLbl = new QLabel(QCoreApplication::applicationVersion() + QStringLiteral("  ·  本地语音工作台"), bar);
    subLbl->setProperty("muted", true);
    subLbl->setFont(ThemeManager::uiFont(12));

    h->addWidget(titleLbl);
    h->addWidget(subLbl);
    h->addStretch();

    m_vramBadge = new QLabel(QStringLiteral("GPU 初始化中"), bar);
    m_vramBadge->setProperty("muted", true);
    m_vramBadge->setFont(ThemeManager::monoFont(11));
    h->addWidget(m_vramBadge);

    m_statusBadge = new QLabel(QStringLiteral("● 连接引擎中..."), bar);
    m_statusBadge->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    h->addWidget(m_statusBadge);

    m_paletteCombo = new QComboBox(bar);
    m_paletteCombo->setMinimumWidth(142);
    m_paletteCombo->addItem(MonetPalette::seedDisplayName(MonetSeed::WaterLilies), static_cast<int>(MonetSeed::WaterLilies));
    m_paletteCombo->addItem(MonetPalette::seedDisplayName(MonetSeed::Sunrise), static_cast<int>(MonetSeed::Sunrise));
    m_paletteCombo->addItem(MonetPalette::seedDisplayName(MonetSeed::GivernyGarden), static_cast<int>(MonetSeed::GivernyGarden));
    m_paletteCombo->addItem(MonetPalette::seedDisplayName(MonetSeed::RouenLavender), static_cast<int>(MonetSeed::RouenLavender));
    connect(m_paletteCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        ThemeManager::instance().setSeed(static_cast<MonetSeed>(m_paletteCombo->itemData(idx).toInt()));
    });
    h->addWidget(m_paletteCombo);

    m_darkToggleBtn = new MdButton(QString(), MdButton::Variant::Outlined, icons::Id::Moon, bar);
    m_darkToggleBtn->setFixedSize(38, 38);
    m_darkToggleBtn->setToolTip(QStringLiteral("切换浅色 / 深色莫奈主题"));
    connect(m_darkToggleBtn, &QPushButton::clicked, this, []() { ThemeManager::instance().toggleDark(); });
    h->addWidget(m_darkToggleBtn);

    return bar;
}

QWidget* MainWindow::buildNavRail() {
    auto* rail = new QFrame(this);
    rail->setObjectName(QStringLiteral("NavRail"));
    rail->setFixedWidth(92);
    auto* v = new QVBoxLayout(rail);
    v->setContentsMargins(8, 18, 8, 18);
    v->setSpacing(10);
    v->setAlignment(Qt::AlignTop | Qt::AlignHCenter);

    m_navGroup = new QButtonGroup(this);
    m_navGroup->setExclusive(true);

    auto* btnStudio = new MdNavButton(QStringLiteral("语音台"), icons::Id::Waveform, rail);
    auto* btnChat = new MdNavButton(QStringLiteral("实时对话"), icons::Id::Chat, rail);
    auto* btnBook = new MdNavButton(QStringLiteral("有声书"), icons::Id::Book, rail);
    auto* btnData = new MdNavButton(QStringLiteral("历史数据"), icons::Id::Database, rail);
    auto* btnTune = new MdNavButton(QStringLiteral("语音调优"), icons::Id::Tune, rail);
    auto* btnSys = new MdNavButton(QStringLiteral("系统设置"), icons::Id::Settings, rail);

    m_navGroup->addButton(btnStudio, 0);
    m_navGroup->addButton(btnChat, 1);
    m_navGroup->addButton(btnBook, 2);
    m_navGroup->addButton(btnData, 3);
    m_navGroup->addButton(btnTune, 4);
    m_navGroup->addButton(btnSys, 5);
    btnStudio->setChecked(true);

    v->addWidget(btnStudio);
    v->addWidget(btnChat);
    v->addWidget(btnBook);
    v->addWidget(btnData);
    v->addWidget(btnTune);
    v->addStretch();
    v->addWidget(btnSys);

    connect(m_navGroup, &QButtonGroup::idClicked, this, [this](int id) {
        m_pages->setCurrentIndex(id);
        if (id == 3) {
            refreshSessionLists(m_dataSearchEdit ? m_dataSearchEdit->text() : QString());
            refreshDataStats();
        }
    });
    return rail;
}

QWidget* MainWindow::buildStudioPage() {
    auto* page = new QWidget(this);
    auto* mainV = new QVBoxLayout(page);
    mainV->setContentsMargins(28, 18, 28, 18);
    mainV->setSpacing(14);

    // Hero Orb + Quick LLM/Ollama Bar + Live Mic Call Control Card
    auto* heroCard = new QFrame(page);
    heroCard->setObjectName(QStringLiteral("MdCard"));
    auto* heroV = new QVBoxLayout(heroCard);
    heroV->setContentsMargins(20, 12, 20, 14);
    heroV->setSpacing(6);

    // Quick AI Provider (DeepSeek / Local Ollama / OpenCode Go / Command Goat) + Live Model Bar
    auto* llmQuickRow = new QHBoxLayout();
    llmQuickRow->setSpacing(8);
    auto* qProvLbl = new QLabel(QStringLiteral("对话大脑"), heroCard);
    qProvLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_studioProviderCombo = new QComboBox(heroCard);
    m_studioProviderCombo->setMinimumWidth(148);
    for (const auto& preset : LlmChatClient::presets()) {
        m_studioProviderCombo->addItem(preset.displayName, preset.id);
    }
    connect(m_studioProviderCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString pid = m_studioProviderCombo->itemData(idx).toString();
        if (pid.isEmpty() || pid == m_activeProviderId) return;
        syncCurrentProviderToMap();
        if (m_providerCombo) {
            m_providerCombo->blockSignals(true);
            const int ci = m_providerCombo->findData(pid);
            if (ci >= 0) m_providerCombo->setCurrentIndex(ci);
            m_providerCombo->blockSignals(false);
        }
        loadProviderIntoUi(pid);
        saveSettings();
    });

    m_studioModelCombo = new QComboBox(heroCard);
    m_studioModelCombo->setEditable(true);
    m_studioModelCombo->setMinimumWidth(185);
    m_studioModelCombo->setInsertPolicy(QComboBox::NoInsert);
    m_studioModelCombo->lineEdit()->setPlaceholderText(QStringLiteral("自动拉取或输入模型名"));
    connect(m_studioModelCombo, &QComboBox::currentTextChanged, this, [this](const QString& txt) {
        if (m_modelCombo && m_modelCombo->currentText() != txt) {
            m_modelCombo->blockSignals(true);
            m_modelCombo->setCurrentText(txt);
            m_modelCombo->blockSignals(false);
        }
    });

    m_studioRefreshModelsBtn = new MdButton(QStringLiteral("拉取模型"), MdButton::Variant::Outlined, icons::Id::Refresh, heroCard);
    connect(m_studioRefreshModelsBtn, &QPushButton::clicked, this, &MainWindow::onRefreshModelsClicked);

    m_studioVadBadge = new QLabel(QStringLiteral("● 语音待命"), heroCard);
    m_studioVadBadge->setFont(ThemeManager::uiFont(11, QFont::DemiBold));

    llmQuickRow->addWidget(qProvLbl);
    llmQuickRow->addWidget(m_studioProviderCombo);
    llmQuickRow->addWidget(m_studioModelCombo, 1);
    llmQuickRow->addWidget(m_studioRefreshModelsBtn);
    llmQuickRow->addStretch();
    llmQuickRow->addWidget(m_studioVadBadge);
    heroV->addLayout(llmQuickRow);

    m_orb = new VoiceOrbWidget(heroCard);
    m_orb->setMinimumHeight(152);
    m_orb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    heroV->addWidget(m_orb, 1);

    m_micMeter = new QProgressBar(heroCard);
    m_micMeter->setRange(0, 100);
    m_micMeter->setValue(0);
    m_micMeter->setTextVisible(false);
    m_micMeter->setFixedHeight(5);
    m_micMeter->setMaximumWidth(280);
    m_vadDebugLbl = new QLabel(QStringLiteral("RMS 0.000 / 门限 0.018"), heroCard);
    m_vadDebugLbl->setProperty("muted", true);
    m_vadDebugLbl->setFont(ThemeManager::monoFont(10));
    auto* meterWrap = new QHBoxLayout();
    meterWrap->setSpacing(10);
    meterWrap->addStretch();
    meterWrap->addWidget(m_micMeter);
    meterWrap->addWidget(m_vadDebugLbl);
    meterWrap->addStretch();
    heroV->addLayout(meterWrap);

    // Dual-Line Real-Time Subtitle + Live Mini Conversation Stream
    auto* subCard = new QFrame(heroCard);
    subCard->setObjectName(QStringLiteral("MdTonalCard"));
    auto* subV = new QVBoxLayout(subCard);
    subV->setContentsMargins(14, 8, 14, 8);
    subV->setSpacing(4);
    m_liveUserLbl = new QLabel(QStringLiteral("你 · 按空格录音，再按一次发送。Ctrl+M 可开启连续通话。"), subCard);
    m_liveUserLbl->setProperty("muted", true);
    m_liveUserLbl->setWordWrap(true);
    m_liveUserLbl->setFont(ThemeManager::uiFont(12));
    m_liveAiLbl = new QLabel(QStringLiteral("助手 · 对话文字会在这里同步显示。"), subCard);
    m_liveAiLbl->setWordWrap(true);
    m_liveAiLbl->setFont(ThemeManager::uiFont(12, QFont::Medium));
    m_studioFeed = new QTextBrowser(subCard);
    m_studioFeed->setOpenExternalLinks(false);
    m_studioFeed->setFrameShape(QFrame::NoFrame);
    m_studioFeed->setFixedHeight(56);
    m_studioFeed->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    subV->addWidget(m_liveUserLbl);
    subV->addWidget(m_liveAiLbl);
    subV->addWidget(m_studioFeed);
    heroV->addWidget(subCard);

    auto* callRow = new QHBoxLayout();
    callRow->setSpacing(10);
    callRow->addStretch();
    m_pttBtn = new MdButton(QStringLiteral("点击说话 (Space)"), MdButton::Variant::Filled, icons::Id::Mic, heroCard);
    m_pttBtn->setMinimumWidth(176);
    connect(m_pttBtn, &QPushButton::clicked, this, &MainWindow::onTogglePttClicked);
    callRow->addWidget(m_pttBtn);

    m_micCallBtn = new MdButton(QStringLiteral("连续自动通话"), MdButton::Variant::Tonal, icons::Id::Waveform, heroCard);
    m_micCallBtn->setMinimumWidth(148);
    connect(m_micCallBtn, &QPushButton::clicked, this, &MainWindow::onToggleMicCallClicked);
    callRow->addWidget(m_micCallBtn);

    auto* replayAiBtn = new MdButton(QStringLiteral("重播回复"), MdButton::Variant::Outlined, icons::Id::Play, heroCard);
    connect(replayAiBtn, &QPushButton::clicked, this, [this]() {
        const QString txt = m_lastLiveAiText.trimmed();
        if (!txt.isEmpty()) m_tts->speakRealtime(txt, currentParams());
    });
    callRow->addWidget(replayAiBtn);

    auto* bargeBtn = new MdButton(QStringLiteral("打断 (Esc)"), MdButton::Variant::Outlined, icons::Id::Stop, heroCard);
    connect(bargeBtn, &QPushButton::clicked, this, &MainWindow::onInterruptClicked);
    callRow->addWidget(bargeBtn);
    callRow->addStretch();
    heroV->addLayout(callRow);

    auto* metricsRow = new QHBoxLayout();
    metricsRow->setSpacing(12);
    auto makeMetric = [&](const QString& title, QLabel*& valOut) {
        auto* box = new QFrame(heroCard);
        box->setObjectName(QStringLiteral("MdTonalCard"));
        auto* bv = new QVBoxLayout(box);
        bv->setContentsMargins(14, 6, 14, 6);
        bv->setSpacing(2);
        auto* t = new QLabel(title, box);
        t->setProperty("muted", true);
        t->setFont(ThemeManager::uiFont(11));
        t->setAlignment(Qt::AlignCenter);
        valOut = new QLabel(QStringLiteral("--"), box);
        valOut->setFont(ThemeManager::monoFont(14, QFont::DemiBold));
        valOut->setAlignment(Qt::AlignCenter);
        bv->addWidget(t);
        bv->addWidget(valOut);
        metricsRow->addWidget(box, 1);
    };
    makeMetric(QStringLiteral("首包延迟 (TTFA)"), m_ttfaValue);
    makeMetric(QStringLiteral("实时倍率 (vs 1.0x)"), m_rtfValue);
    makeMetric(QStringLiteral("本次音频时长"), m_durValue);
    heroV->addLayout(metricsRow);
    mainV->addWidget(heroCard, 1);

    // Character, Emotion & Direct Text TTS Card
    auto* ctrlCard = new QFrame(page);
    ctrlCard->setObjectName(QStringLiteral("MdCard"));
    auto* ctrlV = new QVBoxLayout(ctrlCard);
    ctrlV->setContentsMargins(20, 12, 20, 12);
    ctrlV->setSpacing(10);

    auto* row1 = new QHBoxLayout();
    row1->setSpacing(10);
    auto* charLbl = new QLabel(QStringLiteral("角色音色"), ctrlCard);
    charLbl->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    m_charCombo = new QComboBox(ctrlCard);
    m_charCombo->setMinimumWidth(166);
    m_charCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    connect(m_charCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString key = m_charCombo->itemData(idx).toString();
        if (!key.isEmpty()) syncCharacterSelection(key, true);
    });
    m_engineCombo = new QComboBox(ctrlCard);
    m_languageCombo = new QComboBox(ctrlCard);
    row1->addWidget(new QLabel(QStringLiteral("合成引擎"), ctrlCard));
    row1->addWidget(m_engineCombo);
    row1->addWidget(charLbl);
    row1->addWidget(m_charCombo, 1);
    row1->addWidget(new QLabel(QStringLiteral("朗读语言"), ctrlCard));
    row1->addWidget(m_languageCombo);
    ctrlV->addLayout(row1);
    connect(m_engineCombo, &QComboBox::activated, this, [this](int index) {
        const auto provider = m_engineCombo->itemData(index).toString();
        for (const auto& c : m_characters) {
            if (c.provider != provider) continue;
            const auto key = c.key;
            m_llm->abort();
            m_tts->interrupt();
            populateVoices(key);
            syncCharacterSelection(key, true);
            break;
        }
    });
    connect(m_languageCombo, &QComboBox::activated, this, [this] {
        m_savedLanguage = m_languageCombo->currentData().toString();
        scheduleSaveSettings();
    });
    auto* emotionRow = new QHBoxLayout;
    emotionRow->addWidget(new QLabel(QStringLiteral("基础情绪"), ctrlCard));
    m_emotionBar = new QWidget(ctrlCard);
    auto* emoLay = new QHBoxLayout(m_emotionBar);
    emoLay->setContentsMargins(0, 0, 0, 0);
    emoLay->setSpacing(6);
    m_emotionGroup = new QButtonGroup(this);
    m_emotionGroup->setExclusive(true);
    emotionRow->addWidget(m_emotionBar);
    emotionRow->addStretch();
    ctrlV->addLayout(emotionRow);

    m_studioInput = new QPlainTextEdit(ctrlCard);
    m_studioInput->setPlaceholderText(QStringLiteral("输入文字，按 Enter 朗读，Shift+Enter 换行。可以在句首标注 [开心] 或 [温柔]。"));
    m_studioInput->setFixedHeight(74);
    m_studioInput->setFont(ThemeManager::uiFont(14));
    m_studioInput->installEventFilter(this);
    ctrlV->addWidget(m_studioInput);

    auto* actRow = new QHBoxLayout();
    actRow->setSpacing(10);

    const QStringList demos = {
        QStringLiteral("你好呀，今天天气真不错，我们一起聊聊天吧！"),
        QStringLiteral("[开心]太好了，终于等到你的好消息！[温柔]今天也辛苦啦，早点休息吧。"),
    };
    auto* demoBtn = new MdButton(QStringLiteral("试听示例"), MdButton::Variant::Outlined, icons::Id::Sparkles, ctrlCard);
    connect(demoBtn, &QPushButton::clicked, this, [this, demos]() {
        static int idx = 0;
        m_studioInput->setPlainText(demos[idx % demos.size()]);
        ++idx;
        onSpeakClicked();
    });
    actRow->addWidget(demoBtn);

    m_saveBtn = new MdButton(QStringLiteral("保存 WAV"), MdButton::Variant::Outlined, icons::Id::Save, ctrlCard);
    connect(m_saveBtn, &QPushButton::clicked, this, &MainWindow::onSaveWavClicked);
    actRow->addWidget(m_saveBtn);
    m_studioReference = new QLabel(ctrlCard);
    m_studioReference->setFont(ThemeManager::uiFont(12));
    actRow->addWidget(m_studioReference);

    actRow->addStretch();

    m_stopBtn = new MdButton(QStringLiteral("停止"), MdButton::Variant::Danger, icons::Id::Stop, ctrlCard);
    connect(m_stopBtn, &QPushButton::clicked, this, &MainWindow::onInterruptClicked);
    actRow->addWidget(m_stopBtn);

    m_speakBtn = new MdButton(QStringLiteral("朗读文字"), MdButton::Variant::Tonal, icons::Id::Play, ctrlCard);
    connect(m_speakBtn, &QPushButton::clicked, this, &MainWindow::onSpeakClicked);
    actRow->addWidget(m_speakBtn);

    ctrlV->addLayout(actRow);
    mainV->addWidget(ctrlCard);

    return page;
}

QWidget* MainWindow::buildChatPage() {
    auto* page = new QWidget(this);
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 18, 28, 18);
    v->setSpacing(12);

    // Compact AI Provider + Live Model + Voice Control Card
    auto* topCard = new QFrame(page);
    topCard->setObjectName(QStringLiteral("MdCard"));
    auto* tv = new QVBoxLayout(topCard);
    tv->setContentsMargins(18, 12, 18, 12);
    tv->setSpacing(10);

    // Row 1: AI Provider & Live Model
    auto* row = new QHBoxLayout();
    row->setSpacing(10);

    auto* provLbl = new QLabel(QStringLiteral("AI 服务商"), topCard);
    provLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_providerCombo = new QComboBox(topCard);
    m_providerCombo->setMinimumWidth(164);
    for (const auto& preset : LlmChatClient::presets()) {
        m_providerCombo->addItem(preset.displayName, preset.id);
    }
    connect(m_providerCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        syncCurrentProviderToMap();
        loadProviderIntoUi(m_providerCombo->itemData(idx).toString());
        saveSettings();
    });

    auto* modelLbl = new QLabel(QStringLiteral("在线模型"), topCard);
    modelLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_modelCombo = new QComboBox(topCard);
    m_modelCombo->setEditable(true);
    m_modelCombo->setMinimumWidth(200);
    m_modelCombo->setInsertPolicy(QComboBox::NoInsert);
    m_modelCombo->lineEdit()->setPlaceholderText(QStringLiteral("点击拉取或直接输入模型名"));
    connect(m_modelCombo, &QComboBox::currentTextChanged, this, [this](const QString& txt) {
        if (m_studioModelCombo && m_studioModelCombo->currentText() != txt) {
            m_studioModelCombo->blockSignals(true);
            m_studioModelCombo->setCurrentText(txt);
            m_studioModelCombo->blockSignals(false);
        }
    });

    m_refreshModelsBtn = new MdButton(QStringLiteral("拉取模型"), MdButton::Variant::Tonal, icons::Id::Refresh, topCard);
    connect(m_refreshModelsBtn, &QPushButton::clicked, this, &MainWindow::onRefreshModelsClicked);

    m_toggleDrawerBtn = new MdButton(QStringLiteral("密钥与人设"), MdButton::Variant::Outlined, icons::Id::Key, topCard);
    connect(m_toggleDrawerBtn, &QPushButton::clicked, this, [this]() {
        m_providerDrawer->setVisible(!m_providerDrawer->isVisible());
    });

    row->addWidget(provLbl);
    row->addWidget(m_providerCombo);
    row->addWidget(modelLbl);
    row->addWidget(m_modelCombo, 1);
    row->addWidget(m_refreshModelsBtn);
    row->addWidget(m_toggleDrawerBtn);
    tv->addLayout(row);

    // Row 2: Direct Voice Character, Emotion, Auto-Speak & Auto-Emotion controls right inside Chat!
    auto* voiceRow = new QHBoxLayout();
    voiceRow->setSpacing(10);

    auto* vCharLbl = new QLabel(QStringLiteral("对话音色"), topCard);
    vCharLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_chatCharCombo = new QComboBox(topCard);
    m_chatCharCombo->setMinimumWidth(142);
    connect(m_chatCharCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString key = m_chatCharCombo->itemData(idx).toString();
        if (!key.isEmpty()) syncCharacterSelection(key, true);
    });

    auto* vEmoLbl = new QLabel(QStringLiteral("默认情绪"), topCard);
    vEmoLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_chatEmoCombo = new QComboBox(topCard);
    m_chatEmoCombo->setMinimumWidth(96);
    connect(m_chatEmoCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString emo = m_chatEmoCombo->itemData(idx).toString();
        if (!emo.isEmpty()) syncEmotionSelection(emo);
    });

    m_chatAutoSpeakChip = new MdChip(QStringLiteral("实时播报"), topCard);
    m_chatAutoSpeakChip->setChecked(true);
    connect(m_chatAutoSpeakChip, &QPushButton::toggled, this, [this](bool on) { m_autoSpeakInChat = on; });

    m_chatAutoEmotionChip = new MdChip(QStringLiteral("情感切换"), topCard);
    m_chatAutoEmotionChip->setChecked(true);
    connect(m_chatAutoEmotionChip, &QPushButton::toggled, this, [this](bool on) { m_autoEmotionShift = on; });

    m_webSearchChip = new MdChip(QStringLiteral("联网搜索"), topCard);
    m_webSearchChip->setChecked(false);
    connect(m_webSearchChip, &QPushButton::toggled, this, [this](bool on) { m_webSearchEnabled = on; });

    auto* effLbl = new QLabel(QStringLiteral("思考强度"), topCard);
    effLbl->setFont(ThemeManager::uiFont(12, QFont::DemiBold));
    m_effortCombo = new QComboBox(topCard);
    m_effortCombo->setMinimumWidth(110);
    m_effortCombo->addItem(QStringLiteral("自动默认"), QStringLiteral("auto"));
    m_effortCombo->addItem(QStringLiteral("关闭(极速)"), QStringLiteral("none"));
    m_effortCombo->addItem(QStringLiteral("低 (low)"), QStringLiteral("low"));
    m_effortCombo->addItem(QStringLiteral("中 (medium)"), QStringLiteral("medium"));
    m_effortCombo->addItem(QStringLiteral("高 (high)"), QStringLiteral("high"));

    m_chatVoiceStatusLbl = new QLabel(QStringLiteral("● 实时语音就绪"), topCard);
    m_chatVoiceStatusLbl->setProperty("muted", true);
    m_chatVoiceStatusLbl->setWordWrap(true);
    m_chatVoiceStatusLbl->setMaximumWidth(145);
    m_chatVoiceStatusLbl->setFont(ThemeManager::uiFont(11, QFont::Medium));

    voiceRow->addWidget(vCharLbl);
    voiceRow->addWidget(m_chatCharCombo, 1);
    voiceRow->addWidget(vEmoLbl);
    voiceRow->addWidget(m_chatEmoCombo);
    voiceRow->addWidget(effLbl);
    voiceRow->addWidget(m_effortCombo);
    voiceRow->addWidget(m_webSearchChip);
    voiceRow->addWidget(m_chatAutoSpeakChip);
    voiceRow->addWidget(m_chatAutoEmotionChip);
    voiceRow->addWidget(m_chatVoiceStatusLbl);
    tv->addLayout(voiceRow);

    m_modelStatusLbl = new QLabel(QStringLiteral("已自动适配 OpenCode Go x-opencode-session 会话头 · 密钥经 DPAPI 加密"), topCard);
    m_modelStatusLbl->setProperty("muted", true);
    m_modelStatusLbl->setFont(ThemeManager::uiFont(11));
    tv->addWidget(m_modelStatusLbl);

    // Collapsible Key / URL / System Prompt Drawer
    m_providerDrawer = new QFrame(topCard);
    m_providerDrawer->setObjectName(QStringLiteral("MdTonalCard"));
    auto* dg = new QGridLayout(m_providerDrawer);
    dg->setContentsMargins(14, 12, 14, 12);
    dg->setSpacing(10);

    m_llmUrlEdit = new QLineEdit(m_providerDrawer);
    m_llmKeyEdit = new QLineEdit(m_providerDrawer);
    m_llmKeyEdit->setEchoMode(QLineEdit::Password);
    m_llmSysEdit = new QLineEdit(
        QStringLiteral("你是自然灵动、富有情感的实时语音对话伙伴。请用简短口语化的中文回复，不要使用 Markdown 符号；在情绪明显变化时可在句首加 [开心]、[温柔]、[激动]、[悲伤] 或 [平静] 标签。"),
        m_providerDrawer);

    dg->addWidget(new QLabel(QStringLiteral("API Base URL"), m_providerDrawer), 0, 0);
    dg->addWidget(m_llmUrlEdit, 0, 1);
    dg->addWidget(new QLabel(QStringLiteral("API Key (DPAPI加密)"), m_providerDrawer), 0, 2);
    dg->addWidget(m_llmKeyEdit, 0, 3);

    m_personaCombo = new QComboBox(m_providerDrawer);
    struct PersonaPreset { QString name; QString prompt; };
    const QVector<PersonaPreset> personas = {
        {QStringLiteral("自然闲聊伙伴（默认）"),
         QStringLiteral("你是自然灵动、富有情感的实时语音对话伙伴。请用简短口语化的中文回复，不要使用 Markdown 符号；在情绪明显变化时可在句首加 [开心]、[温柔]、[激动]、[悲伤] 或 [平静] 标签。")},
        {QStringLiteral("极速精简助手（1~2句）"),
         QStringLiteral("你是一个极速响应的语音助手。每次回复控制在 1 到 2 句自然口语内，直奔重点，不使用任何列表或 Markdown。")},
        {QStringLiteral("温柔树洞 / 睡前陪伴"),
         QStringLiteral("你是温柔耐心的倾听者与陪伴者，语气温和舒缓，多共情少说教，用温暖简短的口语安慰对方，句首可带 [温柔] 或 [平静] 标签。")},
        {QStringLiteral("英语口语陪练"),
         QStringLiteral("You are a friendly spoken English coach. Reply in natural, concise conversational English (2-3 sentences max) and gently correct grammar only when helpful.")},
        {QStringLiteral("日语口语陪练"),
         QStringLiteral("あなたは親しみやすい日本語の会話パートナーです。自然で短い話し言葉の日本語（1〜3文）で返答してください。")},
        {QStringLiteral("技术面试官（嵌入式 / ROS 2）"),
         QStringLiteral("你是一位务实的机器人与嵌入式技术面试官。用简洁口语提出追问或点评候选人回答，每次只聚焦一个核心技术点，不使用 Markdown。")},
    };
    for (const auto& pp : personas) {
        m_personaCombo->addItem(pp.name, pp.prompt);
    }
    connect(m_personaCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString pr = m_personaCombo->itemData(idx).toString();
        if (!pr.isEmpty()) {
            m_llmSysEdit->setText(pr);
            scheduleSaveSettings();
        }
    });

    dg->addWidget(new QLabel(QStringLiteral("人设模板"), m_providerDrawer), 1, 0);
    dg->addWidget(m_personaCombo, 1, 1);
    dg->addWidget(new QLabel(QStringLiteral("当前人设提示词"), m_providerDrawer), 1, 2);
    dg->addWidget(m_llmSysEdit, 1, 3);
    dg->setColumnStretch(1, 2);
    dg->setColumnStretch(3, 3);
    m_providerDrawer->setVisible(false);
    tv->addWidget(m_providerDrawer);

    v->addWidget(topCard);

    // Split Body: Left Session History Sidebar + Right Chat Transcript Card
    auto* splitRow = new QHBoxLayout();
    splitRow->setSpacing(12);

    auto* sideCard = new QFrame(page);
    sideCard->setObjectName(QStringLiteral("MdCard"));
    sideCard->setFixedWidth(236);
    auto* sv = new QVBoxLayout(sideCard);
    sv->setContentsMargins(12, 12, 12, 12);
    sv->setSpacing(8);

    auto* sideHead = new QHBoxLayout();
    auto* sideTitle = new QLabel(QStringLiteral("历史会话"), sideCard);
    sideTitle->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    auto* newSessBtn = new MdButton(QStringLiteral("新建"), MdButton::Variant::Tonal, icons::Id::Sparkles, sideCard);
    newSessBtn->setFixedHeight(32);
    connect(newSessBtn, &QPushButton::clicked, this, &MainWindow::startNewSession);
    sideHead->addWidget(sideTitle);
    sideHead->addStretch();
    sideHead->addWidget(newSessBtn);
    sv->addLayout(sideHead);

    m_chatSessionSearch = new QLineEdit(sideCard);
    m_chatSessionSearch->setPlaceholderText(QStringLiteral("搜索历史对话..."));
    connect(m_chatSessionSearch, &QLineEdit::textChanged, this, [this](const QString& kw) {
        refreshSessionLists(kw);
    });
    sv->addWidget(m_chatSessionSearch);

    m_chatSessionList = new QListWidget(sideCard);
    connect(m_chatSessionList, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString sid = item->data(Qt::UserRole).toString();
        if (!sid.isEmpty() && sid != m_currentSession.id) {
            loadSessionById(sid);
        }
    });
    sv->addWidget(m_chatSessionList, 1);

    auto* sideActs = new QHBoxLayout();
    sideActs->setSpacing(6);
    auto* renBtn = new MdButton(QStringLiteral("改名"), MdButton::Variant::Outlined, icons::Id::None, sideCard);
    renBtn->setFixedHeight(30);
    connect(renBtn, &QPushButton::clicked, this, [this]() { renameSessionInteractive(m_currentSession.id); });
    auto* expBtn = new MdButton(QStringLiteral("导出"), MdButton::Variant::Outlined, icons::Id::Save, sideCard);
    expBtn->setFixedHeight(30);
    connect(expBtn, &QPushButton::clicked, this, [this]() { exportSessionInteractive(m_currentSession.id, QStringLiteral("md")); });
    auto* delBtn = new MdButton(QStringLiteral("删除"), MdButton::Variant::Danger, icons::Id::Trash, sideCard);
    delBtn->setFixedHeight(30);
    connect(delBtn, &QPushButton::clicked, this, [this]() { deleteSessionInteractive(m_currentSession.id); });
    sideActs->addWidget(renBtn, 1);
    sideActs->addWidget(expBtn, 1);
    sideActs->addWidget(delBtn, 1);
    sv->addLayout(sideActs);
    splitRow->addWidget(sideCard);

    // Chat Transcript Card
    auto* chatCard = new QFrame(page);
    chatCard->setObjectName(QStringLiteral("MdCard"));
    auto* cv = new QVBoxLayout(chatCard);
    cv->setContentsMargins(18, 14, 18, 14);
    cv->setSpacing(12);

    m_chatView = new QTextBrowser(chatCard);
    m_chatView->setOpenExternalLinks(false);
    m_chatView->setFrameShape(QFrame::NoFrame);
    m_chatView->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    cv->addWidget(m_chatView, 1);
    sv->addWidget(CompanionTools::memoryButton(sideCard, m_charCombo, m_chatView));

    auto* inputRow = new QHBoxLayout();
    inputRow->setSpacing(10);
    m_chatInput = new QLineEdit(chatCard);
    m_chatInput->setPlaceholderText(QStringLiteral("输入消息按回车发送 — AI 边生成文字边实时流式发声，发送新消息瞬间打断..."));
    m_chatInput->setFixedHeight(42);
    connect(m_chatInput, &QLineEdit::returnPressed, this, &MainWindow::onSendChatClicked);
    inputRow->addWidget(m_chatInput, 1);

    auto* clearBtn = new MdButton(QStringLiteral("新会话"), MdButton::Variant::Outlined, icons::Id::Refresh, chatCard);
    connect(clearBtn, &QPushButton::clicked, this, &MainWindow::startNewSession);
    inputRow->addWidget(clearBtn);

    m_chatStopBtn = new MdButton(QStringLiteral("打断"), MdButton::Variant::Danger, icons::Id::Stop, chatCard);
    connect(m_chatStopBtn, &QPushButton::clicked, this, &MainWindow::onInterruptClicked);
    inputRow->addWidget(m_chatStopBtn);

    m_chatSendBtn = new MdButton(QStringLiteral("发送对话"), MdButton::Variant::Filled, icons::Id::Send, chatCard);
    connect(m_chatSendBtn, &QPushButton::clicked, this, &MainWindow::onSendChatClicked);
    inputRow->addWidget(m_chatSendBtn);

    cv->addLayout(inputRow);
    splitRow->addWidget(chatCard, 1);
    v->addLayout(splitRow, 1);
    return page;
}

QWidget* MainWindow::buildAudiobookPage() {
    auto* page = new QWidget(this);
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 18, 28, 18);
    v->setSpacing(12);

    // Top Import & Voice Binding Card
    auto* topCard = new QFrame(page);
    topCard->setObjectName(QStringLiteral("MdCard"));
    auto* tv = new QVBoxLayout(topCard);
    tv->setContentsMargins(18, 14, 18, 14);
    tv->setSpacing(10);

    auto* r1 = new QHBoxLayout();
    auto* openBookBtn = new MdButton(QStringLiteral("导入电子书 / Kindle 书摘"), MdButton::Variant::Filled, icons::Id::Folder, topCard);
    connect(openBookBtn, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择电子书或 Kindle My Clippings.txt"), QString(),
            QStringLiteral("E-Books (*.txt *.md *.epub *.docx *.pdf);;All Files (*.*)"));
        if (f.isEmpty()) return;
        m_abStatusLbl->setText(QStringLiteral("正在解析电子书章节..."));
        m_tts->parseEbook(f, [this](bool ok, const QJsonObject& obj) {
            if (!ok) {
                m_abStatusLbl->setText(QStringLiteral("解析失败: ") + obj.value(QStringLiteral("detail")).toString());
                return;
            }
            m_abBookTitle = obj.value(QStringLiteral("title")).toString();
            m_abChapters = obj.value(QStringLiteral("chapters")).toArray();
            m_abBookTitleLbl->setText(QStringLiteral("《%1》 · 共 %2 章 · %3 字")
                                          .arg(m_abBookTitle)
                                          .arg(m_abChapters.size())
                                          .arg(obj.value(QStringLiteral("total_chars")).toInt()));
            m_abChapterList->clear();
            for (const QJsonValue& cv : m_abChapters) {
                m_abChapterList->addItem(cv.toObject().value(QStringLiteral("title")).toString());
            }
            if (m_abChapterList->count() > 0) m_abChapterList->setCurrentRow(0);
            m_abStatusLbl->setText(QStringLiteral("解析完成，可直接实时流式朗读或导出 MP3/M4B 有声书！"));
        });
    });

    m_abBookTitleLbl = new QLabel(QStringLiteral("TXT · MD · EPUB · DOCX · PDF · Kindle 书摘"), topCard);
    m_abBookTitleLbl->setWordWrap(true);
    m_abBookTitleLbl->setFont(ThemeManager::uiFont(13, QFont::DemiBold));

    auto* kpwBtn = new MdButton(QStringLiteral("Kindle 伴随听书页"), MdButton::Variant::Outlined, icons::Id::Sparkles, topCard);
    connect(kpwBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("http://127.0.0.1:9890/companion")));
    });
    auto* outDirBtn = new MdButton(QStringLiteral("有声书目录"), MdButton::Variant::Outlined, icons::Id::Folder, topCard);
    connect(outDirBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(SessionStore::instance().audiobooksDirPath()));
    });

    r1->addWidget(openBookBtn);
    r1->addWidget(m_abBookTitleLbl, 1);
    r1->addWidget(kpwBtn);
    r1->addWidget(outDirBtn);
    tv->addLayout(r1);

    auto* r2 = new QHBoxLayout();
    r2->setSpacing(10);
    m_abNarratorCombo = new QComboBox(topCard);
    m_abNarratorCombo->setMinimumWidth(112);
    m_abDialogueCombo = new QComboBox(topCard);
    m_abDialogueCombo->setMinimumWidth(112);
    m_abFormatCombo = new QComboBox(topCard);
    m_abFormatCombo->addItem(QStringLiteral("MP3 (分章)"), QStringLiteral("mp3"));
    m_abFormatCombo->addItem(QStringLiteral("M4B (分章)"), QStringLiteral("m4b"));
    m_abFormatCombo->addItem(QStringLiteral("WAV (分章)"), QStringLiteral("wav"));

    auto* readChBtn = new MdButton(QStringLiteral("朗读本章"), MdButton::Variant::Tonal, icons::Id::Play, topCard);
    connect(readChBtn, &QPushButton::clicked, this, [this]() {
        const QString txt = m_abPreview->toPlainText().trimmed();
        if (txt.isEmpty()) return;
        m_llm->abort();
        CompanionTools::readChapter(m_abNarratorCombo, m_abDialogueCombo, m_backend, m_tts,
                                    currentParams(), txt, m_abBookTitle, m_abStatusLbl);
    });

    auto* exportChBtn = new MdButton(QStringLiteral("导出本章"), MdButton::Variant::Outlined, icons::Id::Save, topCard);
    auto* exportAllBtn = new MdButton(QStringLiteral("导出整本"), MdButton::Variant::Filled, icons::Id::Save, topCard);

    auto startExport = [this](bool wholeBook) {
        if (!m_abActiveJobId.isEmpty() || m_abPollTimer.property("starting").toBool()) {
            m_abStatusLbl->setText(QStringLiteral("已有导出任务，请先等待完成或取消"));
            return;
        }
        if (m_abNarratorCombo->currentIndex() < 0 || m_abDialogueCombo->currentIndex() < 0) {
            QMessageBox::information(this, QStringLiteral("有声书工坊"), QStringLiteral("请先为本地角色配置默认参考录音。"));
            return;
        }
        if (m_abChapters.isEmpty()) {
            QMessageBox::information(this, QStringLiteral("有声书工坊"), QStringLiteral("请先导入一本电子书。"));
            return;
        }
        QJsonArray target;
        if (wholeBook) {
            target = m_abChapters;
        } else {
            const int row = qMax(0, m_abChapterList->currentRow());
            if (row < m_abChapters.size()) target.append(m_abChapters[row]);
        }
        QJsonObject payload;
        payload[QStringLiteral("book_title")] = m_abBookTitle;
        payload[QStringLiteral("character_map")] = CompanionTools::cast(m_abBookTitle);
        payload[QStringLiteral("chapters")] = target;
        payload[QStringLiteral("narrator_voice")] = m_abNarratorCombo->currentData().toString();
        payload[QStringLiteral("dialogue_voice")] = m_abDialogueCombo->currentData().toString();
        payload[QStringLiteral("out_format")] = m_abFormatCombo->currentData().toString();
        m_abPollTimer.setProperty("starting", true);
        m_tts->exportAudiobook(payload, [this](bool ok, const QJsonObject& job) {
            m_abPollTimer.setProperty("starting", false);
            if (!ok) {
                m_abStatusLbl->setText(QStringLiteral("启动导出失败 · ") + job.value(QStringLiteral("detail")).toString());
                return;
            }
            m_abActiveJobId = job.value(QStringLiteral("job_id")).toString();
            m_abStatusLbl->setText(QStringLiteral("后台导出已启动（支持中断续传）..."));
            m_abPollTimer.start();
        });
    };
    connect(exportChBtn, &QPushButton::clicked, this, [startExport]() { startExport(false); });
    connect(exportAllBtn, &QPushButton::clicked, this, [startExport]() { startExport(true); });

    r2->addWidget(new QLabel(QStringLiteral("旁白"), topCard));
    r2->addWidget(m_abNarratorCombo, 1);
    r2->addWidget(new QLabel(QStringLiteral("对话"), topCard));
    r2->addWidget(m_abDialogueCombo, 1);
    r2->addWidget(m_abFormatCombo);
    r2->addWidget(readChBtn);
    r2->addWidget(exportChBtn);
    r2->addWidget(exportAllBtn);
    tv->addLayout(r2);
    tv->addWidget(CompanionTools::castBar(topCard, m_abNarratorCombo, m_abDialogueCombo, m_backend,
        [this]() { return m_abPreview->toPlainText(); }, [this]() { return m_abBookTitle; },
        [this]() { return m_abActiveJobId; }));

    m_abStatusLbl = new QLabel(QStringLiteral("导出目录  %1").arg(SessionStore::instance().audiobooksDirPath()), topCard);
    m_abStatusLbl->setWordWrap(true);
    m_abStatusLbl->setProperty("muted", true);
    m_abStatusLbl->setFont(ThemeManager::uiFont(11));
    tv->addWidget(m_abStatusLbl);
    v->addWidget(topCard);

    // Split Chapter List + Preview Card
    auto* bodyCard = new QFrame(page);
    bodyCard->setObjectName(QStringLiteral("MdCard"));
    auto* bh = new QHBoxLayout(bodyCard);
    bh->setContentsMargins(16, 14, 16, 14);
    bh->setSpacing(12);

    m_abChapterList = new QListWidget(bodyCard);
    m_abChapterList->setMaximumWidth(250);
    m_abPreview = new QPlainTextEdit(bodyCard);
    m_abPreview->setReadOnly(true);
    m_abPreview->setPlaceholderText(QStringLiteral("导入电子书后，点击左侧章节即可预览正文并实时朗读或导出..."));
    connect(m_abChapterList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < m_abChapters.size()) {
            m_abPreview->setPlainText(m_abChapters[row].toObject().value(QStringLiteral("text")).toString());
        }
    });

    bh->addWidget(m_abChapterList);
    bh->addWidget(m_abPreview, 1);
    v->addWidget(bodyCard, 1);
    return page;
}

QWidget* MainWindow::buildDataManagerPage() {
    auto* page = new QWidget(this);
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 18, 28, 18);
    v->setSpacing(12);

    // Top 4 Storage & History Stat Cards
    auto* statRow = new QHBoxLayout();
    statRow->setSpacing(12);
    auto makeStat = [&](const QString& title, QLabel*& valOut) {
        auto* card = new QFrame(page);
        card->setObjectName(QStringLiteral("MdCard"));
        auto* cv = new QVBoxLayout(card);
        cv->setContentsMargins(16, 12, 16, 12);
        cv->setSpacing(4);
        auto* t = new QLabel(title, card);
        t->setProperty("muted", true);
        t->setFont(ThemeManager::uiFont(11));
        valOut = new QLabel(QStringLiteral("--"), card);
        valOut->setFont(ThemeManager::displayFont(16, QFont::Bold));
        cv->addWidget(t);
        cv->addWidget(valOut);
        statRow->addWidget(card, 1);
    };
    makeStat(QStringLiteral("历史会话数"), m_statSessionsVal);
    makeStat(QStringLiteral("累计对话消息"), m_statMessagesVal);
    makeStat(QStringLiteral("运行日志占用"), m_statLogsVal);
    makeStat(QStringLiteral("已导出有声书"), m_statBooksVal);
    v->addLayout(statRow);

    // Middle: Full-Text History Browser & Exporter
    auto* histCard = new QFrame(page);
    histCard->setObjectName(QStringLiteral("MdCard"));
    auto* hv = new QVBoxLayout(histCard);
    hv->setContentsMargins(18, 14, 18, 14);
    hv->setSpacing(10);

    auto* searchRow = new QHBoxLayout();
    searchRow->setSpacing(10);
    m_dataSearchEdit = new QLineEdit(histCard);
    m_dataSearchEdit->setPlaceholderText(QStringLiteral("输入关键词全文检索所有历史会话标题、模型与对话内容..."));
    connect(m_dataSearchEdit, &QLineEdit::textChanged, this, [this](const QString& kw) {
        refreshSessionLists(kw);
    });
    auto* refBtn = new MdButton(QStringLiteral("刷新数据"), MdButton::Variant::Tonal, icons::Id::Refresh, histCard);
    connect(refBtn, &QPushButton::clicked, this, [this]() {
        refreshSessionLists(m_dataSearchEdit->text());
        refreshDataStats();
    });
    auto* loadIntoChatBtn = new MdButton(QStringLiteral("载入继续聊"), MdButton::Variant::Filled, icons::Id::Chat, histCard);
    connect(loadIntoChatBtn, &QPushButton::clicked, this, [this]() {
        if (m_selectedDataSessionId.isEmpty()) return;
        loadSessionById(m_selectedDataSessionId);
        m_pages->setCurrentIndex(1);
        if (auto* b = m_navGroup->button(1)) b->setChecked(true);
    });
    searchRow->addWidget(m_dataSearchEdit, 1);
    searchRow->addWidget(refBtn);
    searchRow->addWidget(loadIntoChatBtn);
    hv->addLayout(searchRow);

    auto* split = new QHBoxLayout();
    split->setSpacing(12);
    m_dataSessionList = new QListWidget(histCard);
    m_dataSessionList->setMinimumWidth(280);
    m_dataSessionList->setMaximumWidth(340);
    m_dataSessionPreview = new QTextBrowser(histCard);
    m_dataSessionPreview->setOpenExternalLinks(false);
    m_dataSessionPreview->setPlaceholderText(QStringLiteral("在左侧点击任意历史会话即可预览完整对话记录并支持导出为 Markdown / JSON / TXT..."));

    connect(m_dataSessionList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* cur, QListWidgetItem*) {
        if (!cur) {
            m_selectedDataSessionId.clear();
            m_dataSessionPreview->clear();
            return;
        }
        m_selectedDataSessionId = cur->data(Qt::UserRole).toString();
        const ChatSession s = SessionStore::instance().loadSession(m_selectedDataSessionId);
        const auto& pal = ThemeManager::instance().palette();
        QString html = QStringLiteral("<html><body style='font-family:\"Microsoft YaHei UI\"; font-size:13px; color:%1;'>")
                           .arg(pal.onSurface.name());
        html += QStringLiteral("<div style='font-size:15px;font-weight:700;margin-bottom:6px;'>%1</div>"
                               "<div style='font-size:11px;color:%2;margin-bottom:12px;'>模型：%3 / %4 · 消息：%5 条 · 更新：%6</div>")
                    .arg(s.title.toHtmlEscaped(), pal.onSurfaceVariant.name(),
                         s.providerId.toHtmlEscaped(), s.model.toHtmlEscaped())
                    .arg(s.messages.size())
                    .arg(s.updatedAt.toHtmlEscaped());
        for (const auto& m : s.messages) {
            const QString bg = m.isUser ? pal.primaryContainer.name() : pal.surfaceContainer.name();
            const QString fg = m.isUser ? pal.onPrimaryContainer.name() : pal.onSurface.name();
            html += QStringLiteral("<div style='margin:8px 0;'><div style='font-size:11px;color:%1;'>%2 %3</div>"
                                   "<div style='background:%4;color:%5;padding:8px 12px;border-radius:12px;margin-top:3px;'>%6</div></div>")
                        .arg(pal.onSurfaceVariant.name(), m.speaker.toHtmlEscaped(), m.ts.toHtmlEscaped(), bg, fg,
                             m.text.toHtmlEscaped().replace(QStringLiteral("\n"), QStringLiteral("<br>")));
        }
        html += QStringLiteral("</body></html>");
        m_dataSessionPreview->setHtml(html);
    });

    split->addWidget(m_dataSessionList);
    split->addWidget(m_dataSessionPreview, 1);
    hv->addLayout(split, 1);

    auto* expRow = new QHBoxLayout();
    expRow->setSpacing(8);
    auto* renBtn = new MdButton(QStringLiteral("重命名"), MdButton::Variant::Outlined, icons::Id::None, histCard);
    connect(renBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedDataSessionId.isEmpty()) renameSessionInteractive(m_selectedDataSessionId);
    });
    auto* mdBtn = new MdButton(QStringLiteral("导出 Markdown"), MdButton::Variant::Tonal, icons::Id::Save, histCard);
    connect(mdBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedDataSessionId.isEmpty()) exportSessionInteractive(m_selectedDataSessionId, QStringLiteral("md"));
    });
    auto* jsonBtn = new MdButton(QStringLiteral("导出 JSON"), MdButton::Variant::Outlined, icons::Id::Save, histCard);
    connect(jsonBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedDataSessionId.isEmpty()) exportSessionInteractive(m_selectedDataSessionId, QStringLiteral("json"));
    });
    auto* txtBtn = new MdButton(QStringLiteral("导出 TXT"), MdButton::Variant::Outlined, icons::Id::Save, histCard);
    connect(txtBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedDataSessionId.isEmpty()) exportSessionInteractive(m_selectedDataSessionId, QStringLiteral("txt"));
    });
    auto* delBtn = new MdButton(QStringLiteral("删除该会话"), MdButton::Variant::Danger, icons::Id::Trash, histCard);
    connect(delBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedDataSessionId.isEmpty()) deleteSessionInteractive(m_selectedDataSessionId);
    });
    expRow->addWidget(renBtn);
    expRow->addWidget(mdBtn);
    expRow->addWidget(jsonBtn);
    expRow->addWidget(txtBtn);
    expRow->addStretch();
    expRow->addWidget(delBtn);
    hv->addLayout(expRow);
    v->addWidget(histCard, 1);

    // Bottom: Storage Maintenance & Config Backup/Restore Card
    auto* opsCard = new QFrame(page);
    opsCard->setObjectName(QStringLiteral("MdCard"));
    auto* ov = new QHBoxLayout(opsCard);
    ov->setContentsMargins(18, 12, 18, 12);
    ov->setSpacing(8);

    auto* openSessDirBtn = new MdButton(QStringLiteral("打开会话目录"), MdButton::Variant::Outlined, icons::Id::Folder, opsCard);
    connect(openSessDirBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(SessionStore::instance().sessionsDirPath()));
    });
    auto* exportCfgBtn = new MdButton(QStringLiteral("导出脱敏配置"), MdButton::Variant::Tonal, icons::Id::Save, opsCard);
    connect(exportCfgBtn, &QPushButton::clicked, this, [this]() {
        saveSettings();
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("导出 MonetVoice 配置（不含密钥）"),
                                                       QStringLiteral("monetvoice_config.json"),
                                                       QStringLiteral("JSON (*.json)"));
        if (f.isEmpty()) return;
        if (SessionStore::instance().exportNonSensitiveConfig(f)) {
            QMessageBox::information(this, QStringLiteral("导出配置"), QStringLiteral("已成功导出脱敏配置至：\n") + f);
        }
    });
    auto* importCfgBtn = new MdButton(QStringLiteral("导入配置"), MdButton::Variant::Outlined, icons::Id::Folder, opsCard);
    connect(importCfgBtn, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("导入 MonetVoice 配置文件"), QString(),
                                                       QStringLiteral("JSON (*.json)"));
        if (f.isEmpty()) return;
        if (SessionStore::instance().importNonSensitiveConfig(f)) {
            loadSavedSettings();
            QMessageBox::information(this, QStringLiteral("导入配置"), QStringLiteral("配置导入成功并已立即生效！"));
        }
    });
    auto* clearLogsBtn = new MdButton(QStringLiteral("仅清日志"), MdButton::Variant::Outlined, icons::Id::Trash, opsCard);
    connect(clearLogsBtn, &QPushButton::clicked, this, [this]() {
        SessionStore::instance().clearLogsOnly();
        if (m_logView) m_logView->clear();
        refreshDataStats();
    });
    auto* clearAllSessBtn = new MdButton(QStringLiteral("清空所有会话"), MdButton::Variant::Danger, icons::Id::Trash, opsCard);
    connect(clearAllSessBtn, &QPushButton::clicked, this, [this]() {
        if (QMessageBox::question(this, QStringLiteral("确认清空"), QStringLiteral("确定永久删除本地所有历史会话记录吗？")) !=
            QMessageBox::Yes) {
            return;
        }
        SessionStore::instance().clearAllSessions();
        startNewSession();
        refreshSessionLists();
        refreshDataStats();
    });

    ov->addWidget(openSessDirBtn);
    ov->addWidget(exportCfgBtn);
    ov->addWidget(importCfgBtn);
    ov->addStretch();
    ov->addWidget(clearLogsBtn);
    ov->addWidget(clearAllSessBtn);
    v->addWidget(opsCard);

    return page;
}

QWidget* MainWindow::buildTuningPage() {
    auto* page = new QWidget(this);
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 22, 28, 22);
    v->setSpacing(16);

    auto* tuneCard = new QFrame(page);
    tuneCard->setObjectName(QStringLiteral("MdCard"));
    auto* g = new QGridLayout(tuneCard);
    g->setContentsMargins(22, 18, 22, 18);
    g->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("语音节奏与采样"), tuneCard);
    title->setFont(ThemeManager::uiFont(14, QFont::DemiBold));
    g->addWidget(title, 0, 0, 1, 2);
    m_followEmotion = new MdChip(QStringLiteral("跟随情绪预设"), tuneCard);
    m_followEmotion->setToolTip(QStringLiteral("按句使用角色库的语速、温度、Top-K 和停顿。关闭后使用下方手动值。"));
    g->addWidget(m_followEmotion, 0, 2);

    auto addSlider = [&](int row, const QString& label, int minV, int maxV, int defV,
                         QSlider*& sliderOut, QLabel*& lblOut, std::function<QString(int)> fmt) {
        auto* t = new QLabel(label, tuneCard);
        t->setFont(ThemeManager::uiFont(13, QFont::Medium));
        sliderOut = new QSlider(Qt::Horizontal, tuneCard);
        sliderOut->setRange(minV, maxV);
        sliderOut->setValue(defV);
        lblOut = new QLabel(fmt(defV), tuneCard);
        lblOut->setFont(ThemeManager::monoFont(12));
        lblOut->setMinimumWidth(68);
        lblOut->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        const bool followsPreset = row != 5;
        auto updateValue = [this, sliderOut, lblOut, fmt, followsPreset]() {
            const bool automatic = followsPreset && m_followEmotion->isChecked();
            sliderOut->setEnabled(!automatic);
            lblOut->setText(automatic ? QStringLiteral("自动") : fmt(sliderOut->value()));
        };
        connect(sliderOut, &QSlider::valueChanged, this, updateValue);
        connect(m_followEmotion, &QPushButton::toggled, this, updateValue);
        g->addWidget(t, row, 0);
        g->addWidget(sliderOut, row, 1);
        g->addWidget(lblOut, row, 2);
    };

    addSlider(1, QStringLiteral("语速倍率 (Speed)"), 70, 140, 100, m_speedSlider, m_speedLabel,
              [](int val) { return QStringLiteral("%1x").arg(val / 100.0, 0, 'f', 2); });
    addSlider(2, QStringLiteral("采样温度 (Temperature)"), 50, 140, 100, m_tempSlider, m_tempLabel,
              [](int val) { return QStringLiteral("%1").arg(val / 100.0, 0, 'f', 2); });
    addSlider(3, QStringLiteral("采样宽度 (Top-K)"), 5, 30, 15, m_topKSlider, m_topKLabel,
              [](int val) { return QString::number(val); });
    addSlider(4, QStringLiteral("句间呼吸停顿"), 4, 40, 10, m_pauseSlider, m_pauseLabel,
              [](int val) { return QStringLiteral("%1 s").arg(val / 100.0, 0, 'f', 2); });
    addSlider(5, QStringLiteral("首段目标字数"), 6, 24, 10, m_firstChunkSlider, m_firstChunkLabel,
              [](int val) { return QStringLiteral("%1 字").arg(val); });
    g->setColumnStretch(1, 1);
    v->addWidget(tuneCard);

    auto* refCard = new QFrame(page);
    refCard->setObjectName(QStringLiteral("MdCard"));
    auto* rg = new QGridLayout(refCard);
    rg->setContentsMargins(22, 16, 22, 16);
    rg->setSpacing(10);

    auto* refTitle = new QLabel(QStringLiteral("情绪参考录音 · 选择后可试听，绑定后随角色和情绪自动切换"), refCard);
    refTitle->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    rg->addWidget(refTitle, 0, 0, 1, 3);

    m_customRefWavEdit = new QLineEdit(refCard);
    m_customRefWavEdit->setClearButtonEnabled(true);
    m_customRefWavEdit->setPlaceholderText(QStringLiteral("选择 3 至 10 秒的单人干声，留空时使用角色录音"));
    auto* browseBtn = new MdButton(QStringLiteral("选择录音"), MdButton::Variant::Tonal, icons::Id::Folder, refCard);
    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("选择参考音频"), QString(),
                                                       QStringLiteral("Audio (*.wav *.mp3 *.flac)"));
        if (!f.isEmpty()) m_customRefWavEdit->setText(f);
    });
    m_customRefTextEdit = new QLineEdit(refCard);
    m_customRefTextEdit->setPlaceholderText(QStringLiteral("自定义参考音频对应的文字内容"));

    rg->addWidget(new QLabel(QStringLiteral("参考音频"), refCard), 1, 0);
    rg->addWidget(m_customRefWavEdit, 1, 1);
    rg->addWidget(browseBtn, 1, 2);
    rg->addWidget(new QLabel(QStringLiteral("参考文本"), refCard), 2, 0);
    rg->addWidget(m_customRefTextEdit, 2, 1, 1, 2);
    m_refCharacter = new QComboBox(refCard);
    m_refCharacter->setMinimumWidth(165);
    m_refCharacter->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_refEmotion = new QComboBox(refCard);
    m_refLanguage = new QComboBox(refCard);
    m_refLanguage->addItem(QStringLiteral("中文录音"), QStringLiteral("zh"));
    m_refLanguage->addItem(QStringLiteral("日语录音"), QStringLiteral("ja"));
    m_refLanguage->addItem(QStringLiteral("英语录音"), QStringLiteral("en"));
    m_refLanguage->addItem(QStringLiteral("韩语录音"), QStringLiteral("ko"));
    m_refLanguage->addItem(QStringLiteral("粤语录音"), QStringLiteral("yue"));
    auto* selection = new QHBoxLayout();
    selection->addWidget(m_refCharacter, 1);
    selection->addWidget(m_refEmotion);
    selection->addWidget(m_refLanguage);
    m_bindRefButton = new MdButton(QStringLiteral("绑定录音"), MdButton::Variant::Tonal, icons::Id::Save, refCard);
    rg->addLayout(selection, 3, 0, 1, 2);
    rg->addWidget(m_bindRefButton, 3, 2);
    m_refStatus = new QLabel(refCard);
    m_refStatus->setWordWrap(true);
    rg->addWidget(m_refStatus, 4, 0, 1, 3);
    m_materialCombo = new QComboBox(refCard);
    m_materialCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rg->addWidget(new QLabel(QStringLiteral("情绪素材库"), refCard), 5, 0);
    rg->addWidget(m_materialCombo, 5, 1);
    auto* previewMaterial = new MdButton(QStringLiteral("试听此素材"), MdButton::Variant::Tonal, icons::Id::Play, refCard);
    rg->addWidget(previewMaterial, 5, 2);
    previewMaterial->setObjectName("MaterialPreview");
    connect(m_materialCombo, &QComboBox::currentIndexChanged, this, [this, previewMaterial] {
        previewMaterial->setEnabled(!m_materialCombo->currentData().toString().isEmpty());
    });
    connect(previewMaterial, &QPushButton::clicked, this, [this] {
        const auto emotion = m_materialCombo->currentData().toString();
        if (emotion.isEmpty()) return;
        syncEmotionSelection(emotion);
        TtsParams p = currentParams();
        p.customRefWav.clear();
        p.customRefText.clear();
        p.promptLang.clear();
        p.language = "auto";
        m_llm->abort();
        m_tts->speakRealtime(QStringLiteral("今天终于见到你了，想和你分享一个好消息。"), p);
    });
    connect(m_refCharacter, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0) syncCharacterSelection(m_refCharacter->itemData(i).toString(), true);
    });
    connect(m_refEmotion, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0) syncEmotionSelection(m_refEmotion->itemData(i).toString());
    });
    connect(m_customRefWavEdit, &QLineEdit::textChanged, this, &MainWindow::refreshReferenceStatus);
    connect(m_bindRefButton, &QPushButton::clicked, this, &MainWindow::bindSelectedReference);
    rg->setColumnStretch(1, 1);
    v->addWidget(refCard);
    m_prosody = new ProsodyTools(m_backend, page);
    v->addWidget(m_prosody);

    // Community Recommended GPT-SoVITS v2 Models (ZH / JA / EN / VTuber / Anime) + One-Click Importer
    auto* commCard = new QFrame(page);
    commCard->setObjectName(QStringLiteral("MdCard"));
    auto* cv = new QVBoxLayout(commCard);
    cv->setContentsMargins(22, 14, 22, 14);
    cv->setSpacing(10);

    auto* commHead = new QHBoxLayout();
    auto* commTitle = new QLabel(QStringLiteral("GPT-SoVITS v2 角色库"), commCard);
    commTitle->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    commHead->addWidget(commTitle);
    commHead->addStretch();

    auto* importBtn = new MdButton(QStringLiteral("导入角色"), MdButton::Variant::Tonal, icons::Id::Folder, commCard);
    connect(importBtn, &QPushButton::clicked, this, [this]() {
        const QString gpt = QFileDialog::getOpenFileName(this, QStringLiteral("1/3 选择 GPT 权重 (.ckpt)"), QString(), QStringLiteral("GPT (*.ckpt)"));
        if (gpt.isEmpty()) return;
        const QString sovits = QFileDialog::getOpenFileName(this, QStringLiteral("2/3 选择 SoVITS 权重 (.pth)"), QString(), QStringLiteral("SoVITS (*.pth)"));
        if (sovits.isEmpty()) return;
        const QString refWav = QFileDialog::getOpenFileName(this, QStringLiteral("3/3 选择参考音频 (.wav)"), QString(), QStringLiteral("Audio (*.wav *.mp3 *.flac)"));
        if (refWav.isEmpty()) return;
        const QString baseName = QFileInfo(gpt).baseName().section(QLatin1Char('-'), 0, 0);
        const QString key = QStringLiteral("custom_") + QUuid::createUuid().toString(QUuid::Id128);
        bool accepted = false;
        const QString transcript = QInputDialog::getText(this, QStringLiteral("参考录音文本"),
            QStringLiteral("填写与录音一致的原文，不确定时可以留空。"), QLineEdit::Normal, {}, &accepted);
        if (!accepted) return;
        m_tts->registerVoice(key, baseName, gpt, sovits, refWav, transcript,
                             [this](bool ok, const QString& msg) {
                                 QMessageBox::information(this, QStringLiteral("导入角色模型"), msg);
                                 if (ok) m_tts->fetchVoices();
                             });
    });
    auto* colabBtn = new MdButton(QStringLiteral("Colab 训练本"), MdButton::Variant::Outlined, icons::Id::Bolt, commCard);
    connect(colabBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + QStringLiteral("/../colab")));
    });
    auto* previewVoiceBtn = new MdButton(QStringLiteral("试听当前音色"), MdButton::Variant::Outlined, icons::Id::Play, refCard);
    connect(previewVoiceBtn, &QPushButton::clicked, this, [this]() {
        m_llm->abort();
        m_tts->speakRealtime(QStringLiteral("今天终于见到你了，想和你分享一个好消息。"), currentParams());
    });
    auto* delVoiceBtn = new MdButton(QStringLiteral("移除角色"), MdButton::Variant::Danger, icons::Id::Trash, commCard);
    connect(delVoiceBtn, &QPushButton::clicked, this, [this]() {
        if (!m_charCombo || m_charCombo->currentIndex() < 0) return;
        const QString key = m_charCombo->currentData().toString();
        if (key.contains(':')) {
            QMessageBox::information(this, QStringLiteral("音色管理"), QStringLiteral("插件音色由对应引擎管理。"));
            return;
        }
        if (QMessageBox::question(this, QStringLiteral("移除角色"),
                                  QStringLiteral("确定从 voice_config.json 中移除角色「%1」吗？（不会删除硬盘模型文件）")
                                      .arg(m_charCombo->currentText())) != QMessageBox::Yes) {
            return;
        }
        m_tts->deleteVoice(key, [this](bool ok, const QString& msg) {
            QMessageBox::information(this, QStringLiteral("音色管理"), msg);
            if (ok) m_tts->fetchVoices();
        });
    });
    rg->addWidget(previewVoiceBtn, 4, 2);
    commHead->addWidget(delVoiceBtn);
    commHead->addWidget(colabBtn);
    commHead->addWidget(importBtn);
    cv->addLayout(commHead);

    struct CommModel { QString label; QString url; };
    const QVector<CommModel> catalog = {
        {QStringLiteral("AI-Hobbyist · ModelScope"),
         QStringLiteral("https://www.modelscope.cn/models/aihobbyist/GPT-SoVits-V2-models")},
        {QStringLiteral("AI-Hobbyist · Hugging Face"),
         QStringLiteral("https://huggingface.co/AI-Hobbyist/GPT-SoVits-V2-models")},
        {QStringLiteral("UmaDiffusion v2 · 日语合集"),
         QStringLiteral("https://huggingface.co/UmaDiffusion/uma-voice-gpt-sovits-v2")},
        {QStringLiteral("Zundamon · 日语声库"),
         QStringLiteral("https://huggingface.co/zunzunpj/zundamon_GPT-SoVITS")},
        {QStringLiteral("唐语歌 · v2Pro（仅供参考）"),
         QStringLiteral("https://huggingface.co/shiqianyan/TangYuGe-GPT-SoVITS-v2Pro")},
        {QStringLiteral("Verina · v2ProPlus（仅供参考）"),
         QStringLiteral("https://huggingface.co/huggingkot/Verina-GPT-SoVITS-v2ProPlus-DPO-EN-JA-ZH")},
        {QStringLiteral("Plana v2 · 中文 / 日语"),
         QStringLiteral("https://huggingface.co/xingguangcuican6666/plana-gptsovits-v2")},
        {QStringLiteral("Hugging Face · 更多模型"),
         QStringLiteral("https://huggingface.co/models?other=gpt-sovits&sort=trending")},
    };
    auto* grid = new QGridLayout();
    grid->setSpacing(8);
    for (int i = 0; i < catalog.size(); ++i) {
        auto* btn = new MdButton(catalog[i].label, MdButton::Variant::Outlined, icons::Id::Sparkles, commCard);
        const QString targetUrl = catalog[i].url;
        connect(btn, &QPushButton::clicked, this, [targetUrl]() { QDesktopServices::openUrl(QUrl(targetUrl)); });
        grid->addWidget(btn, i / 2, i % 2);
    }
    cv->addLayout(grid);
    v->addWidget(commCard);
    v->addStretch();

    return page;
}

QWidget* MainWindow::buildSystemSettingsPage() {
    auto* host = new QWidget(this);
    auto* layout = new QVBoxLayout(host);
    layout->setContentsMargins(24, 16, 24, 16);
    auto* tabs = new QTabWidget(host);
    tabs->setDocumentMode(true);
    layout->addWidget(tabs);
    auto tab = [tabs](QWidget* widget, const QString& title) {
        auto* scroll = new QScrollArea(tabs);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->viewport()->setAutoFillBackground(false);
        scroll->setWidget(widget);
        widget->setAutoFillBackground(false);
        tabs->addTab(scroll, title);
    };
    auto* engines = new EnginePanel(m_backend, host);
    tab(engines, QStringLiteral("引擎与统计"));
    auto updateModel = [this, engines] {
        engines->setConversationModel(m_providerCombo->currentText(), m_modelCombo->currentText());
    };
    connect(m_providerCombo, &QComboBox::currentTextChanged, engines, updateModel);
    connect(m_modelCombo, &QComboBox::currentTextChanged, engines, updateModel);
    connect(tabs, &QTabWidget::currentChanged, engines, updateModel);
    connect(m_pages, &QStackedWidget::currentChanged, engines, updateModel);
    updateModel();
    auto* page = new QWidget(host);
    tab(page, QStringLiteral("音频与协作"));
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(14);

    // Audio Devices & Mic VAD Card
    auto* audioCard = new QFrame(page);
    audioCard->setObjectName(QStringLiteral("MdCard"));
    auto* ag = new QGridLayout(audioCard);
    ag->setContentsMargins(20, 16, 20, 16);
    ag->setSpacing(10);

    auto* aTitle = new QLabel(QStringLiteral("音频设备与实时麦克风 VAD 设置"), audioCard);
    aTitle->setFont(ThemeManager::uiFont(14, QFont::DemiBold));
    ag->addWidget(aTitle, 0, 0, 1, 3);

    m_inputDevCombo = new QComboBox(audioCard);
    m_outputDevCombo = new QComboBox(audioCard);
    auto* refreshDevBtn = new MdButton(QStringLiteral("刷新设备"), MdButton::Variant::Outlined, icons::Id::Refresh, audioCard);
    connect(refreshDevBtn, &QPushButton::clicked, this, &MainWindow::refreshAudioDeviceCombos);

    connect(m_inputDevCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const auto inputs = QMediaDevices::audioInputs();
        if (idx >= 0 && idx < inputs.size()) {
            m_savedInputDevId = QString::fromUtf8(inputs[idx].id());
            m_mic->setInputDevice(inputs[idx]);
        }
    });
    connect(m_outputDevCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const auto outputs = QMediaDevices::audioOutputs();
        if (idx >= 0 && idx < outputs.size()) {
            if (m_player->isPlaying()) onInterruptClicked();
            m_savedOutputDevId = QString::fromUtf8(outputs[idx].id());
            m_player->setOutputDevice(outputs[idx]);
            m_headphones->setChecked(outputs[idx].description().contains(QRegularExpression(
                QStringLiteral("耳机|耳麦|headphone|headset|enco|airpods"), QRegularExpression::CaseInsensitiveOption)));
        }
    });

    ag->addWidget(new QLabel(QStringLiteral("麦克风输入"), audioCard), 1, 0);
    ag->addWidget(m_inputDevCombo, 1, 1);
    ag->addWidget(refreshDevBtn, 1, 2);
    ag->addWidget(new QLabel(QStringLiteral("扬声器输出"), audioCard), 2, 0);
    ag->addWidget(m_outputDevCombo, 2, 1, 1, 2);

    m_vadThreshSlider = new QSlider(Qt::Horizontal, audioCard);
    m_vadThreshSlider->setRange(5, 100);
    m_vadThreshSlider->setValue(18);
    m_vadThreshLabel = new QLabel(QStringLiteral("0.018"), audioCard);
    m_vadThreshLabel->setFont(ThemeManager::monoFont(12));
    connect(m_vadThreshSlider, &QSlider::valueChanged, this, [this](int val) {
        const float f = val / 1000.0f;
        m_vadThreshLabel->setText(QString::number(f, 'f', 3));
        m_mic->setVadThreshold(f);
    });

    m_vadSilenceSlider = new QSlider(Qt::Horizontal, audioCard);
    m_vadSilenceSlider->setRange(300, 1500);
    m_vadSilenceSlider->setValue(480);
    m_vadSilenceLabel = new QLabel(QStringLiteral("480 ms"), audioCard);
    m_vadSilenceLabel->setFont(ThemeManager::monoFont(12));
    connect(m_vadSilenceSlider, &QSlider::valueChanged, this, [this](int val) {
        m_vadSilenceLabel->setText(QStringLiteral("%1 ms").arg(val));
        m_mic->setSilenceTimeoutMs(val);
    });

    ag->addWidget(new QLabel(QStringLiteral("人声触发阈值 (越小越灵敏)"), audioCard), 3, 0);
    ag->addWidget(m_vadThreshSlider, 3, 1);
    ag->addWidget(m_vadThreshLabel, 3, 2);
    ag->addWidget(new QLabel(QStringLiteral("停顿判停时长 (说完即识别)"), audioCard), 4, 0);
    ag->addWidget(m_vadSilenceSlider, 4, 1);
    ag->addWidget(m_vadSilenceLabel, 4, 2);
    auto* modes = new QHBoxLayout;
    m_streamingAsr = new QCheckBox(QStringLiteral("流式识别与实时字幕"), audioCard);
    m_fastReply = new QCheckBox(QStringLiteral("通话快速接话"), audioCard);
    m_fastReply->setToolTip(QStringLiteral("提前准备情绪、输出设备和后续短句。默认判停为 480 ms，字幕连续确认句尾时可缩至 350 ms。手动设置其他时长时保持固定。OpenCode Go 的 deepseek-v4.1-flash 在思考强度为自动时关闭思考。"));
    m_aec = new QCheckBox(QStringLiteral("扬声器回声消除"), audioCard);
    m_headphones = new QCheckBox(QStringLiteral("耳机模式"), audioCard);
    m_headphones->setToolTip(QStringLiteral("使用耳机时跳过回声消除，避免误抑制人声。"));
    auto* echo = new QLabel(QStringLiteral("等待播放参考信号"), audioCard);
    echo->setProperty("muted", true);
    modes->addWidget(m_streamingAsr);
    modes->addWidget(m_fastReply);
    modes->addWidget(m_aec);
    modes->addWidget(m_headphones);
    modes->addStretch();
    modes->addWidget(echo);
    connect(m_streamingAsr, &QCheckBox::toggled, m_conversation, &ConversationController::setStreamingEnabled);
    connect(m_fastReply, &QCheckBox::toggled, this, [this](bool enabled) {
        m_conversation->setFastSpeech(enabled);
        scheduleSaveSettings();
    });
    connect(m_aec, &QCheckBox::toggled, m_mic, &MicVoiceCapturer::setEchoCancellationEnabled);
    connect(m_headphones, &QCheckBox::toggled, m_mic, &MicVoiceCapturer::setHeadphoneMode);
    connect(m_headphones, &QCheckBox::toggled, m_aec, &QCheckBox::setDisabled);
    connect(m_mic, &MicVoiceCapturer::echoMetricsUpdated, echo, [this, echo](float db, int delay, bool locked) {
        if (m_headphones->isChecked()) echo->setText(QStringLiteral("耳机直通"));
        else if (!m_aec->isChecked()) echo->setText(QStringLiteral("已关闭回声消除"));
        else if (locked) echo->setText(QStringLiteral("抑制 %1 dB · 延时 %2 ms").arg(db, 0, 'f', 1).arg(delay));
        else echo->setText(QStringLiteral("等待播放参考信号"));
    });
    ag->addLayout(modes, 5, 0, 1, 3);
    ag->setColumnStretch(1, 1);
    v->addWidget(audioCard);

    // SillyTavern (酒馆) Collaboration + Voice Notification + Failover Card
    auto* stCard = new QFrame(page);
    stCard->setObjectName(QStringLiteral("MdCard"));
    auto* stv = new QVBoxLayout(stCard);
    stv->setContentsMargins(20, 12, 20, 12);
    stv->setSpacing(8);

    auto* stRow = new QHBoxLayout();
    auto* stLbl = new QLabel(
        QStringLiteral("本机语音接口    http://127.0.0.1:9890/v1/audio/speech\n适用于 SillyTavern 等应用，支持「示例角色-开心」等角色与情绪组合。"),
        stCard);
    stLbl->setWordWrap(true);
    stLbl->setFont(ThemeManager::uiFont(12, QFont::Medium));
    auto* copyStBtn = new MdButton(QStringLiteral("复制接口地址"), MdButton::Variant::Tonal, icons::Id::Send, stCard);
    connect(copyStBtn, &QPushButton::clicked, this, [this]() {
        if (auto* cb = QApplication::clipboard()) {
            cb->setText(QStringLiteral("http://127.0.0.1:9890/v1/audio/speech"));
        }
        AppLogger::instance().info(QStringLiteral("ST"), QStringLiteral("已复制酒馆 TTS 地址至剪贴板"));
    });
    stRow->addWidget(stLbl, 1);
    stRow->addWidget(copyStBtn);
    stv->addLayout(stRow);

    auto* nfRow = new QHBoxLayout();
    nfRow->setSpacing(10);
    m_dndChip = new MdChip(QStringLiteral("通知免打扰 (静默)"), stCard);
    connect(m_dndChip, &QPushButton::toggled, this, [this](bool on) { m_dndEnabled = on; });

    auto* bkLbl = new QLabel(QStringLiteral("备用 AI 故障转移"), stCard);
    m_backupProviderCombo = new QComboBox(stCard);
    m_backupProviderCombo->addItem(QStringLiteral("不启用"), QString());
    for (const auto& preset : LlmChatClient::presets()) {
        m_backupProviderCombo->addItem(preset.displayName, preset.id);
    }
    connect(m_backupProviderCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        m_backupProviderId = m_backupProviderCombo->itemData(idx).toString();
    });

    auto* testNotifyBtn = new MdButton(QStringLiteral("测试语音通知"), MdButton::Variant::Outlined, icons::Id::Sparkles, stCard);
    connect(testNotifyBtn, &QPushButton::clicked, this, [this]() {
        if (m_tray) {
            m_tray->showMessage(QStringLiteral("MonetVoice 语音通知"),
                                QStringLiteral("系统语音通知与酒馆共享引擎均已就绪！"),
                                QSystemTrayIcon::Information, 4000);
        }
        if (!m_dndEnabled) {
            m_tts->speakRealtime(QStringLiteral("叮咚，系统语音通知测试成功，酒馆协作引擎已就绪！"), currentParams());
        }
    });

    nfRow->addWidget(bkLbl);
    nfRow->addWidget(m_backupProviderCombo);
    nfRow->addWidget(m_dndChip);
    nfRow->addStretch();
    nfRow->addWidget(testNotifyBtn);
    stv->addLayout(nfRow);
    v->addWidget(stCard);

    v->addStretch();
    page = new QWidget(host);
    tab(page, QStringLiteral("运行日志"));
    v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    // Engine, Self-Check Doctor & Security Management Card
    auto* engCard = new QFrame(page);
    engCard->setObjectName(QStringLiteral("MdCard"));
    auto* ev = new QVBoxLayout(engCard);
    ev->setContentsMargins(20, 14, 20, 14);
    ev->setSpacing(10);

    auto* eh = new QHBoxLayout();
    auto* secLbl = new QLabel(
        QStringLiteral("启动时检查设备和模型状态，手动体检时会实际合成一句语音。"),
        engCard);
    secLbl->setProperty("muted", true);
    secLbl->setWordWrap(true);
    eh->addWidget(secLbl, 1);

    auto* doctorBtn = new MdButton(QStringLiteral("运行体检"), MdButton::Variant::Filled, icons::Id::Shield, engCard);
    connect(doctorBtn, &QPushButton::clicked, this, [this]() { runSelfCheck(false); });
    eh->addWidget(doctorBtn);

    auto* restartBtn = new MdButton(QStringLiteral("重启本地引擎"), MdButton::Variant::Tonal, icons::Id::Refresh, engCard);
    connect(restartBtn, &QPushButton::clicked, this, [this]() {
        AppLogger::instance().info(QStringLiteral("ENGINE"), QStringLiteral("用户手动重启本地 GPT-SoVITS 流式引擎"));
        m_voicesFetched = false;
        m_startupCheckDone = false;
        onInterruptClicked();
        m_backend->restartBackend();
    });
    eh->addWidget(restartBtn);
    ev->addLayout(eh);

    m_doctorReportLbl = new QLabel(QStringLiteral("等待启动自动体检..."), engCard);
    m_doctorReportLbl->setFont(ThemeManager::monoFont(11));
    m_doctorReportLbl->setWordWrap(true);
    ev->addWidget(m_doctorReportLbl);
    v->addWidget(engCard);

    // Background Audit Log Card
    auto* logCard = new QFrame(page);
    logCard->setObjectName(QStringLiteral("MdCard"));
    auto* lv = new QVBoxLayout(logCard);
    lv->setContentsMargins(18, 14, 18, 14);
    lv->setSpacing(8);

    auto* logHead = new QHBoxLayout();
    auto* logLbl = new QLabel(QStringLiteral("后台运行记录与安全审计（14天自动轮转，不随 Git 提交）"), logCard);
    logLbl->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    logHead->addWidget(logLbl);
    logHead->addStretch();

    auto* openLogBtn = new MdButton(QStringLiteral("打开日志目录"), MdButton::Variant::Outlined, icons::Id::Folder, logCard);
    connect(openLogBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(AppLogger::instance().logDirPath()));
    });
    auto* clearLogBtn = new MdButton(QStringLiteral("清空本地记录"), MdButton::Variant::Danger, icons::Id::Shield, logCard);
    connect(clearLogBtn, &QPushButton::clicked, this, [this]() {
        if (QMessageBox::question(this, QStringLiteral("清空本地记录"),
              QStringLiteral("将删除本机的运行日志、对话延迟记录和聊天归档。保留会话列表与已导出的文件。")) != QMessageBox::Yes) return;
        AppLogger::instance().clearLocalRecords();
        m_logView->clear();
        AppLogger::instance().info(QStringLiteral("SEC"), QStringLiteral("用户已清空本地历史日志与对话归档"));
    });
    logHead->addWidget(openLogBtn);
    logHead->addWidget(clearLogBtn);
    lv->addLayout(logHead);

    m_logView = new QPlainTextEdit(logCard);
    m_logView->setReadOnly(true);
    m_logView->setFont(ThemeManager::monoFont(11));
    m_logView->setMinimumHeight(176);
    m_logView->setMaximumBlockCount(500);
    QFile today(AppLogger::instance().currentLogFilePath());
    if (today.open(QIODevice::ReadOnly)) {
        if (today.size() > 65536) today.seek(today.size() - 65536);
        m_logView->setPlainText(QString::fromUtf8(today.readAll()));
        m_logView->moveCursor(QTextCursor::End);
    }
    lv->addWidget(m_logView, 1);
    v->addWidget(logCard, 1);

    refreshAudioDeviceCombos();
    return host;
}

void MainWindow::refreshAudioDeviceCombos() {
    if (m_inputDevCombo) {
        m_inputDevCombo->blockSignals(true);
        m_inputDevCombo->clear();
        const auto defIn = QMediaDevices::defaultAudioInput();
        const auto inputs = QMediaDevices::audioInputs();
        int sel = 0;
        for (int i = 0; i < inputs.size(); ++i) {
            m_inputDevCombo->addItem(inputs[i].description(), QString::fromUtf8(inputs[i].id()));
            if (!m_savedInputDevId.isEmpty() && QString::fromUtf8(inputs[i].id()) == m_savedInputDevId) {
                sel = i;
            } else if (m_savedInputDevId.isEmpty() && inputs[i].id() == defIn.id()) {
                sel = i;
            }
        }
        if (m_inputDevCombo->count() > 0) {
            m_inputDevCombo->setCurrentIndex(sel);
            if (sel >= 0 && sel < inputs.size()) m_mic->setInputDevice(inputs[sel]);
        }
        m_inputDevCombo->blockSignals(false);
    }
    if (m_outputDevCombo) {
        m_outputDevCombo->blockSignals(true);
        m_outputDevCombo->clear();
        const auto defOut = QMediaDevices::defaultAudioOutput();
        const auto outputs = QMediaDevices::audioOutputs();
        int sel = 0;
        for (int i = 0; i < outputs.size(); ++i) {
            m_outputDevCombo->addItem(outputs[i].description(), QString::fromUtf8(outputs[i].id()));
            if (!m_savedOutputDevId.isEmpty() && QString::fromUtf8(outputs[i].id()) == m_savedOutputDevId) {
                sel = i;
            } else if (m_savedOutputDevId.isEmpty() && outputs[i].id() == defOut.id()) {
                sel = i;
            }
        }
        if (m_outputDevCombo->count() > 0) {
            m_outputDevCombo->setCurrentIndex(sel);
            if (sel >= 0 && sel < outputs.size()) m_player->setOutputDevice(outputs[sel]);
        }
        m_outputDevCombo->blockSignals(false);
    }
}

void MainWindow::populateVoices(const QString& key) {
    const QMap<QString, QString> names{{"gsv", "GPT-SoVITS v2"}, {"sapi", "Windows SAPI"},
                                      {"kokoro", "Kokoro INT8"}, {"edge", "Edge · 在线"}};
    QSignalBlocker block(m_engineCombo);
    m_engineCombo->clear();
    QString selected;
    for (const auto& c : m_characters) {
        if (c.key == key) selected = c.provider;
        if (m_engineCombo->findData(c.provider) < 0)
            m_engineCombo->addItem(names.value(c.provider, c.provider), c.provider);
    }
    if (selected.isEmpty()) selected = m_engineCombo->currentData().toString();
    m_engineCombo->setCurrentIndex(m_engineCombo->findData(selected));
    for (auto* cb : {m_charCombo, m_chatCharCombo, m_refCharacter, m_abNarratorCombo, m_abDialogueCombo}) {
        if (!cb) continue;
        const bool book = cb == m_abNarratorCombo || cb == m_abDialogueCombo;
        QSignalBlocker blocker(cb);
        const auto previous = cb->currentData().toString();
        cb->clear();
        cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        for (const auto& c : m_characters) {
            if (book && (c.provider != "gsv" || !c.hasDefaultRef)) continue;
            if (cb == m_charCombo && c.provider != selected) continue;
            const auto name = c.name + (c.hasDefaultRef ? QString() : QStringLiteral(" · 缺录音"));
            cb->addItem(name, c.key);
            cb->setItemData(cb->count() - 1, names.value(c.provider, c.provider) + " · " + c.key, Qt::ToolTipRole);
        }
        const int index = cb->findData(book && !previous.isEmpty() ? previous : key);
        if (index >= 0) cb->setCurrentIndex(index);
    }
    m_savedCharKey = m_charCombo->currentData().toString();
    updateLanguages();
}

void MainWindow::updateLanguages() {
    const QMap<QString, QString> names{{"zh", "中文"}, {"en", "英语"}, {"ja", "日语"},
                                       {"ko", "韩语"}, {"yue", "粤语"}};
    QSignalBlocker blocker(m_languageCombo);
    m_languageCombo->clear();
    m_languageCombo->addItem(QStringLiteral("自动识别"), "auto");
    for (const auto& c : m_characters) if (c.key == m_savedCharKey) {
        for (const auto& lang : c.languages)
            if (names.contains(lang)) m_languageCombo->addItem(names.value(lang), lang);
    }
    m_languageCombo->setCurrentIndex(qMax(0, m_languageCombo->findData(m_savedLanguage)));
}

void MainWindow::syncCharacterSelection(const QString& key, bool notifyBackend) {
    if (m_charCombo->findData(key) < 0) populateVoices(key);
    m_savedCharKey = key;
    updateLanguages();
    scheduleSaveSettings();
    auto syncCombo = [&](QComboBox* cb) {
        if (!cb) return;
        cb->blockSignals(true);
        const int idx = cb->findData(key);
        if (idx >= 0) cb->setCurrentIndex(idx);
        cb->blockSignals(false);
    };
    syncCombo(m_charCombo);
    syncCombo(m_chatCharCombo);
    syncCombo(m_refCharacter);
    refreshReferenceStatus();
    if (notifyBackend) {
        if (m_player->isPlaying()) onInterruptClicked();
        m_tts->switchCharacter(key);
    }
}

void MainWindow::syncEmotionSelection(const QString& emo) {
    m_selectedEmotion = emo;
    if (m_emotionGroup) {
        for (auto* btn : m_emotionGroup->buttons()) {
            if (btn->property("emotionKey").toString() == emo) {
                btn->setChecked(true);
                break;
            }
        }
    }
    if (m_chatEmoCombo) {
        m_chatEmoCombo->blockSignals(true);
        const int idx = m_chatEmoCombo->findData(emo);
        if (idx >= 0) m_chatEmoCombo->setCurrentIndex(idx);
        m_chatEmoCombo->blockSignals(false);
        m_refEmotion->blockSignals(true);
        m_refEmotion->setCurrentIndex(m_refEmotion->findData(emo));
        m_refEmotion->blockSignals(false);
    }
    refreshReferenceStatus();
}

void MainWindow::refreshReferenceStatus() {
    if (!m_refStatus || !m_studioReference) return;
    const QString key = m_charCombo->currentData().toString();
    const bool local = !key.isEmpty() && !key.contains(':');
    const bool custom = !m_customRefWavEdit->text().trimmed().isEmpty();
    QStringList slotsAvailable;
    QSignalBlocker block(m_materialCombo);
    m_materialCombo->clear();
    for (const auto& voice : m_characters) if (voice.key == key) {
        slotsAvailable = voice.emotions;
        for (const auto& item : voice.references) {
            const auto ref = item.toObject();
            const auto emotion = ref["emotion"].toString();
            const auto name = emotion == "default" ? QStringLiteral("自然") : emotion;
            const bool ok = ref["valid"].toBool();
            const auto label = QStringLiteral("%1  ·  %2  ·  %3 秒  ·  %4%5")
                .arg(name, ref["language"].toString()).arg(ref["duration_sec"].toDouble(), 0, 'f', 1)
                .arg(ref["file"].toString(), ok ? QString() : QStringLiteral("（请检查录音）"));
            m_materialCombo->addItem(label, ok ? emotion : QString());
        }
    }
    const int material = m_materialCombo->findData(m_selectedEmotion);
    if (material >= 0) m_materialCombo->setCurrentIndex(material);
    m_materialCombo->setEnabled(m_materialCombo->count() > 0);
    if (!m_materialCombo->count()) m_materialCombo->addItem(QStringLiteral("当前音色没有可用的情绪录音"));
    if (auto* preview = findChild<QPushButton*>("MaterialPreview"))
        preview->setEnabled(!m_materialCombo->currentData().toString().isEmpty());
    const bool hasRef = slotsAvailable.contains(m_selectedEmotion);
    QString source;
    if (key.isEmpty()) source = QStringLiteral("等待音色库");
    else if (!local) source = key.startsWith("edge:") ? QStringLiteral("在线合成") : QStringLiteral("本地 CPU 合成");
    else if (custom) source = QStringLiteral("自定义录音优先");
    else if (hasRef) source = m_selectedEmotion == QStringLiteral("default") ?
        QStringLiteral("默认录音") : QStringLiteral("专属情绪录音");
    else if (!slotsAvailable.contains(QStringLiteral("default"))) source = QStringLiteral("缺少参考录音");
    else source = QStringLiteral("沿用默认录音");
    m_studioReference->setText(source);
    m_bindRefButton->setEnabled(local && custom);
    if (local) {
        slotsAvailable.replaceInStrings(QStringLiteral("default"), QStringLiteral("自然"));
        m_refStatus->setText(QStringLiteral("%1  ·  已绑定 %2。自定义路径会覆盖本地情绪录音，清空路径即可恢复。")
                                 .arg(source, slotsAvailable.isEmpty() ? QStringLiteral("无") : slotsAvailable.join(QStringLiteral("、"))));
    } else {
        m_refStatus->setText(QStringLiteral("选择本地 GPT-SoVITS 音色后，可以绑定 3 至 10 秒的单人干声。"));
    }
}

void MainWindow::bindSelectedReference() {
    const auto params = currentParams();
    const QString target = m_refCharacter->currentText() + QStringLiteral(" · ") + m_refEmotion->currentText();
    if (QMessageBox::question(this, QStringLiteral("绑定情绪录音"),
            QStringLiteral("将「%1」保存到 %2？会更新 voice_config.json 中这一项，保留原音频文件。")
                .arg(QFileInfo(params.customRefWav).fileName(), target)) != QMessageBox::Yes) return;
    m_bindRefButton->setEnabled(false);
    m_tts->bindReference(params, [this, params, target](bool ok, const QString& detail) {
        if (!ok) {
            refreshReferenceStatus();
            QMessageBox::warning(this, QStringLiteral("未能绑定录音"), detail);
            return;
        }
        if (m_customRefWavEdit->text().trimmed() == params.customRefWav &&
            m_customRefTextEdit->text().trimmed() == params.customRefText) {
            m_customRefWavEdit->clear();
            m_customRefTextEdit->clear();
        }
        scheduleSaveSettings();
        m_tts->fetchVoices();
        QMessageBox::information(this, QStringLiteral("绑定成功"), target + QStringLiteral(" 的录音已更新，可直接试听。"));
    });
}

void MainWindow::applyThemeVisuals() {
    const auto& pal = ThemeManager::instance().palette();
    WindowBackdrop::applyTitleBarTheme(this, pal);
    m_darkToggleBtn->setIconId(pal.dark ? icons::Id::Sun : icons::Id::Moon);

    if (m_catLogoLbl) {
        m_catLogoLbl->setStyleSheet(QStringLiteral("background:%1; border-radius:11px;").arg(pal.primaryContainer.name()));
        m_catLogoLbl->setPixmap(icons::icon(icons::Id::Cat, pal.onPrimaryContainer, 24).pixmap(24, 24));
    }
    const QIcon catIcon = icons::icon(icons::Id::Cat, pal.primary, 32);
    setWindowIcon(catIcon);
    if (m_tray) m_tray->setIcon(catIcon);
    if (m_studioVadBadge) {
        updateStudioVadBadge(m_studioVadBadge->text(), m_mic->isListening() || m_player->isPlaying());
    }
    refreshChatHtml();
}

void MainWindow::syncCurrentProviderToMap() {
    if (m_activeProviderId.isEmpty()) return;
    auto& prof = m_providerProfiles[m_activeProviderId];
    prof.baseUrl = m_llmUrlEdit->text().trimmed();
    prof.apiKey = m_llmKeyEdit->text().trimmed();
    prof.model = m_modelCombo->currentText().trimmed();
}

void MainWindow::updateStudioVadBadge(const QString& text, bool active) {
    if (!m_studioVadBadge) return;
    const auto& pal = ThemeManager::instance().palette();
    m_studioVadBadge->setText(text);
    m_studioVadBadge->setStyleSheet(
        QStringLiteral("background:%1;color:%2;border-radius:11px;padding:3px 10px;font-weight:600;")
            .arg(active ? pal.primaryContainer.name() : pal.surfaceContainerHigh.name(),
                 active ? pal.onPrimaryContainer.name() : pal.onSurfaceVariant.name()));
}

void MainWindow::syncStudioModelFromChat() {
    if (m_studioProviderCombo) {
        m_studioProviderCombo->blockSignals(true);
        const int pi = m_studioProviderCombo->findData(m_activeProviderId);
        if (pi >= 0) m_studioProviderCombo->setCurrentIndex(pi);
        m_studioProviderCombo->blockSignals(false);
    }
    if (m_studioModelCombo && m_modelCombo) {
        m_studioModelCombo->blockSignals(true);
        m_studioModelCombo->clear();
        for (int i = 0; i < m_modelCombo->count(); ++i) {
            m_studioModelCombo->addItem(m_modelCombo->itemText(i));
        }
        const QString cur = m_modelCombo->currentText().trimmed();
        const int idx = m_studioModelCombo->findText(cur);
        if (idx >= 0) m_studioModelCombo->setCurrentIndex(idx);
        else m_studioModelCombo->setCurrentText(cur);
        m_studioModelCombo->blockSignals(false);
    }
}

void MainWindow::populateModelCombo(const QStringList& models, const QString& selectedModel) {
    m_modelCombo->blockSignals(true);
    m_modelCombo->clear();
    for (const QString& m : models) {
        if (!m.trimmed().isEmpty()) m_modelCombo->addItem(m.trimmed());
    }
    if (!selectedModel.trimmed().isEmpty()) {
        const int idx = m_modelCombo->findText(selectedModel.trimmed());
        if (idx >= 0) m_modelCombo->setCurrentIndex(idx);
        else m_modelCombo->setCurrentText(selectedModel.trimmed());
    }
    m_modelCombo->blockSignals(false);
    syncStudioModelFromChat();
}

void MainWindow::loadProviderIntoUi(const QString& providerId) {
    m_activeProviderId = providerId;
    const auto preset = LlmChatClient::presetById(providerId);
    const auto& prof = m_providerProfiles[providerId];

    m_llmUrlEdit->setText(prof.baseUrl.isEmpty() ? preset.defaultBaseUrl : prof.baseUrl);
    m_llmKeyEdit->setText(prof.apiKey);
    m_llmKeyEdit->setPlaceholderText(preset.keyHint);

    QStringList list = prof.cachedModels;
    const QString model = prof.model.isEmpty() ? preset.defaultModel : prof.model;
    if (!model.isEmpty() && !list.contains(model)) list.prepend(model);
    populateModelCombo(list, model);

    const bool isOllama = (providerId == QStringLiteral("ollama"));
    m_modelStatusLbl->setText(
        prof.cachedModels.isEmpty()
            ? (isOllama ? QStringLiteral("当前服务商：本地 Ollama · 正在自动发现本机已安装模型...")
                        : QStringLiteral("当前服务商：%1 · %2").arg(preset.displayName,
                              prof.apiKey.isEmpty() ? QStringLiteral("在「密钥与人设」配置接口，或选择本地 Ollama")
                                                   : QStringLiteral("正在获取模型列表…")))
            : QStringLiteral("当前服务商：%1 · 已缓存 %2 个可用模型").arg(preset.displayName).arg(prof.cachedModels.size()));

    // Auto-fetch live models for Ollama (always refresh local tags), OpenCode Go / Command Goat, or whenever key is configured
    const bool isPublicCatalog = (providerId == QStringLiteral("opencode_go") ||
                                  providerId == QStringLiteral("command_goat") || isOllama);
    if (isOllama || (prof.cachedModels.isEmpty() && (isPublicCatalog || !prof.apiKey.isEmpty()))) {
        m_llm->fetchModels(providerId, m_llmUrlEdit->text().trimmed(), prof.apiKey);
    }
}

TtsParams MainWindow::currentParams() const {
    TtsParams p;
    if (m_charCombo && m_charCombo->currentIndex() >= 0) {
        p.character = m_charCombo->currentData().toString();
    }
    p.language = m_languageCombo->currentData().toString();
    if (p.language.isEmpty()) p.language = "auto";
    p.emotion = m_selectedEmotion;
    p.followEmotion = m_followEmotion->isChecked();
    p.promptLang = m_refLanguage->currentData().toString();
    p.speedFactor = m_speedSlider->value() / 100.0;
    p.temperature = m_tempSlider->value() / 100.0;
    p.topK = m_topKSlider->value();
    p.fragmentInterval = m_pauseSlider->value() / 100.0;
    p.firstChunkChars = m_firstChunkSlider->value();
    p.nextChunkChars = 34;
    if (!p.character.contains(':')) p.customRefWav = m_customRefWavEdit->text().trimmed();
    p.customRefText = m_customRefTextEdit->text().trimmed();
    return p;
}

LlmConfig MainWindow::currentLlmConfig() const {
    LlmConfig cfg;
    cfg.firstChunkChars = m_firstChunkSlider->value();
    cfg.providerId = m_activeProviderId;
    cfg.baseUrl = m_llmUrlEdit->text().trimmed();
    cfg.apiKey = m_llmKeyEdit->text().trimmed();
    cfg.model = m_modelCombo->currentText().trimmed();
    cfg.reasoningEffort = m_effortCombo ? m_effortCombo->currentData().toString() : QStringLiteral("auto");
    cfg.systemPrompt = m_llmSysEdit->text().trimmed();
    cfg.systemPrompt += SessionStore::instance().companionPrompt(m_savedCharKey, cfg.baseUrl);
    return cfg;
}

void MainWindow::onTogglePttClicked() {
    if (m_mic->isManualCapturing()) {
        m_pttBtn->setText(QStringLiteral("点击说话（精准整句）"));
        m_pttBtn->setVariant(MdButton::Variant::Filled);
        m_orb->setState(VoiceOrbWidget::State::Thinking);
        m_orb->setSubtitle(QStringLiteral("录音结束 · 正在确认识别结果…"));
        updateStudioVadBadge(QStringLiteral("● 语音识别中"), true);
        m_mic->finishManualCapture();
        return;
    }

    // Stop continuous VAD if active
    if (m_mic->isListening()) {
        m_mic->stopListening();
        m_conversation->cancelRecognition();
        m_micCallBtn->setText(QStringLiteral("连续自动通话"));
        m_micCallBtn->setVariant(MdButton::Variant::Tonal);
    }

    syncCurrentProviderToMap();
    const auto cfg = currentLlmConfig();
    const bool isLocal = (cfg.providerId == QStringLiteral("ollama") ||
                          cfg.baseUrl.contains(QStringLiteral("127.0.0.1")) ||
                          cfg.baseUrl.contains(QStringLiteral("localhost")));
    if (cfg.apiKey.isEmpty() && !isLocal) {
        m_pages->setCurrentIndex(1);
        m_navGroup->button(1)->setChecked(true);
        m_providerDrawer->setVisible(true);
        m_llmKeyEdit->setFocus();
        m_modelStatusLbl->setText(QStringLiteral("语音对话前请先填入当前 AI 服务商的 API Key（或切换为免密钥的「本地 Ollama」）"));
        return;
    }

    if (m_mic->startManualCapture()) {
        m_pttBtn->setText(QStringLiteral("正在说话 · 点击完成发送"));
        m_pttBtn->setVariant(MdButton::Variant::Danger);
        m_orb->setState(VoiceOrbWidget::State::Listening);
        if (m_mic->isOpening()) {
            updateStudioVadBadge(QStringLiteral("● 打开麦克风中"), true);
            m_orb->setSubtitle(QStringLiteral("正在打开设备，请等麦克风就绪再说话…"));
        }
    }
}

void MainWindow::onToggleMicCallClicked() {
    if (m_mic->isManualCapturing()) {
        m_mic->stopListening();
        m_pttBtn->setText(QStringLiteral("点击说话 (Space)"));
        m_pttBtn->setVariant(MdButton::Variant::Filled);
    } else if (m_mic->isListening()) {
        m_mic->stopListening();
        m_conversation->cancelRecognition();
        m_micCallBtn->setText(QStringLiteral("连续自动通话"));
        m_micCallBtn->setVariant(MdButton::Variant::Tonal);
        m_orb->setState(VoiceOrbWidget::State::Idle);
        m_orb->setSubtitle(QStringLiteral("实时麦克风通话已暂停"));
        updateStudioVadBadge(QStringLiteral("● 语音待命"), false);
        AppLogger::instance().info(QStringLiteral("MIC"), QStringLiteral("关闭实时麦克风通话"));
        return;
    }

    syncCurrentProviderToMap();
    const auto cfg = currentLlmConfig();
    const bool isLocal = (cfg.providerId == QStringLiteral("ollama") ||
                          cfg.baseUrl.contains(QStringLiteral("127.0.0.1")) ||
                          cfg.baseUrl.contains(QStringLiteral("localhost")));
    if (cfg.apiKey.isEmpty() && !isLocal) {
        m_pages->setCurrentIndex(1);
        m_navGroup->button(1)->setChecked(true);
        m_providerDrawer->setVisible(true);
        m_llmKeyEdit->setFocus();
        m_modelStatusLbl->setText(QStringLiteral("开启实时语音通话前，请先填入当前 AI 服务商的 API Key（或切换为「本地 Ollama」）"));
        return;
    }

    if (m_mic->startListening()) {
        m_micCallBtn->setText(QStringLiteral("通话中 · 点击停止"));
        m_micCallBtn->setVariant(MdButton::Variant::Danger);
        m_orb->setState(VoiceOrbWidget::State::Listening);
        if (m_mic->isOpening()) {
            updateStudioVadBadge(QStringLiteral("● 打开麦克风中"), true);
            m_orb->setSubtitle(QStringLiteral("正在打开设备，请等麦克风就绪再说话…"));
        }
    }
}

void MainWindow::onSpeakClicked() {
    const QString text = m_studioInput->toPlainText().trimmed();
    if (text.isEmpty()) return;
    m_llm->abort();
    m_tts->speakRealtime(text, currentParams());
}

void MainWindow::onInterruptClicked() {
    if (m_mic->isManualCapturing()) {
        m_mic->stopListening();
        m_pttBtn->setText(QStringLiteral("点击说话（精准整句）"));
        m_pttBtn->setVariant(MdButton::Variant::Filled);
    }
    m_llm->abort();
    m_tts->interrupt();
    const bool micOn = m_mic->isListening();
    m_orb->setState(micOn ? VoiceOrbWidget::State::Listening : VoiceOrbWidget::State::Idle);
    m_orb->setSubtitle(micOn ? QStringLiteral("已瞬间打断 · 麦克风继续聆听中...")
                             : QStringLiteral("已瞬间打断 · 随时可继续发言"));
    updateStudioVadBadge(micOn ? QStringLiteral("● 实时聆听中") : QStringLiteral("● 已打断"), micOn);
    if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 已打断"));
}

void MainWindow::onSaveWavClicked() {
    if (m_player->lastDurationSeconds() <= 0.01) {
        QMessageBox::information(this, QStringLiteral("保存音频"), QStringLiteral("请先合成一段语音后再导出 WAV。"));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出 WAV 音频"),
                                                      QStringLiteral("monetvoice_output.wav"),
                                                      QStringLiteral("WAV Audio (*.wav)"));
    if (path.isEmpty()) return;
    if (m_player->saveLastAsWav(path)) {
        m_orb->setSubtitle(QStringLiteral("已导出音频: ") + path);
        AppLogger::instance().info(QStringLiteral("AUDIO"), QStringLiteral("导出 WAV 成功: ") + path);
    }
}

void MainWindow::onRefreshModelsClicked() {
    syncCurrentProviderToMap();
    saveSettings();
    const auto cfg = currentLlmConfig();
    m_modelStatusLbl->setText(QStringLiteral("正在向服务商拉取最新可用模型列表..."));
    m_llm->fetchModels(cfg.providerId, cfg.baseUrl, cfg.apiKey);
}

void MainWindow::runSelfCheck(bool silentAuto) {
    // Re-selecting devices resets both live audio streams. Diagnostics must be read-only.
    const auto inputs = QMediaDevices::audioInputs();
    const auto outputs = QMediaDevices::audioOutputs();
    const QString micLine = inputs.isEmpty()
                                ? QStringLiteral("❌ 麦克风输入：未检测到可用麦克风")
                                : QStringLiteral("✅ 麦克风输入：%1").arg(QMediaDevices::defaultAudioInput().description());
    const QString spkLine = outputs.isEmpty()
                                ? QStringLiteral("❌ 扬声器输出：未检测到可用播放设备")
                                : QStringLiteral("✅ 扬声器输出：%1").arg(QMediaDevices::defaultAudioOutput().description());

    if (m_doctorReportLbl) {
        m_doctorReportLbl->setText(QStringLiteral("正在检查设备与语音引擎...\n%1\n%2").arg(micLine, spkLine));
    }

    m_tts->runDoctor(!silentAuto, [this, micLine, spkLine, silentAuto](bool backendOk, const QString& backendReport) {
        const QString fullReport = micLine + QStringLiteral("\n") + spkLine + QStringLiteral("\n") + backendReport;
        if (m_doctorReportLbl) m_doctorReportLbl->setText(fullReport);
        AppLogger::instance().info(QStringLiteral("DOCTOR"),
                                   backendOk ? QStringLiteral("引擎状态检查通过")
                                             : QStringLiteral("体检发现异常：\n") + fullReport);
        if (!silentAuto) {
            QMessageBox::information(this,
                                     backendOk ? QStringLiteral("MonetVoice 体检通过") : QStringLiteral("MonetVoice 体检报告"),
                                     fullReport);
        }
    });
}

void MainWindow::onSendChatClicked() {
    const QString text = m_chatInput->text().trimmed();
    if (text.isEmpty()) return;
    m_chatInput->clear();
    sendDialogueTurn(text, false);
}

void MainWindow::sendDialogueTurn(const QString& userText, bool fromMic) {
    syncCurrentProviderToMap();
    // Avoid synchronous Windows DPAPI encryption on every dialogue turn (~650ms stall!)
    scheduleSaveSettings();

    auto cfg = currentLlmConfig();
    if (fromMic && m_fastReply->isChecked()) cfg.applyLiveSpeechStyle(m_autoEmotionShift);
    const bool isLocal = (cfg.providerId == QStringLiteral("ollama") ||
                          cfg.baseUrl.contains(QStringLiteral("127.0.0.1")) ||
                          cfg.baseUrl.contains(QStringLiteral("localhost")));
    if (cfg.apiKey.isEmpty() && !isLocal) {
        m_providerDrawer->setVisible(true);
        m_llmKeyEdit->setFocus();
        m_modelStatusLbl->setText(QStringLiteral("请先在下方填写当前服务商的 API Key（或切换为免密钥的「本地 Ollama」）"));
        return;
    }

    m_llm->abort();
    if (!m_autoSpeakInChat && !fromMic) m_tts->interrupt();
    m_activeTurnFromMic = fromMic;
    m_thinkingNotified = false;
    m_lastLiveAiText.clear();
    m_lastSentUserText = userText;
    m_failoverTried = false;

    if (m_currentSession.id.isEmpty()) {
        m_currentSession = SessionStore::instance().createNewSession(cfg.providerId, cfg.model, m_savedCharKey);
    }
    if (m_currentSession.messages.isEmpty()) {
        m_currentSession.title = userText.left(22).trimmed();
    }
    m_currentSession.providerId = cfg.providerId;
    m_currentSession.model = cfg.model;
    m_currentSession.characterKey = m_savedCharKey;

    appendChatBubble(fromMic ? QStringLiteral("我 (语音)") : QStringLiteral("我"), userText, true);
    AppLogger::instance().recordChatTurn(cfg.providerId, cfg.model, QStringLiteral("user"), userText);

    const QString charName = m_charCombo->currentText().section(QLatin1Char(' '), 0, 0);
    appendChatBubble(charName.isEmpty() ? QStringLiteral("助手") : charName, QString(), false);

    if (m_autoSpeakInChat || fromMic) {
        m_conversation->beginReply(currentParams(), fromMic, m_autoEmotionShift);
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 等待 AI 首句流式发声..."));
    }

    if (m_webSearchEnabled) {
        if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 正在实时联网检索..."));
        m_orb->setSubtitle(QStringLiteral("正在实时联网检索最新资料..."));
        m_tts->webSearch(userText, [this, userText, cfg](const QString& webCtx) {
            QString finalPrompt = userText;
            if (!webCtx.isEmpty()) {
                finalPrompt = webCtx + QStringLiteral("\n请结合以上最新检索结果，用自然简短的口语回答用户问题：\n") + userText;
                AppLogger::instance().info(QStringLiteral("WEB"), QStringLiteral("已注入实时联网检索上下文"));
            }
            if (m_chatVoiceStatusLbl) m_chatVoiceStatusLbl->setText(QStringLiteral("● 等待 AI 首句流式发声..."));
            m_llm->sendUserMessage(finalPrompt, cfg);
        });
    } else {
        m_llm->sendUserMessage(userText, cfg);
    }
}

void MainWindow::scheduleSaveSettings() {
    m_saveSettingsTimer.start();
}

void MainWindow::scheduleChatHtmlRefresh() {
    if (!m_chatHtmlTimer.isActive()) {
        m_chatHtmlTimer.start();
    }
}

void MainWindow::appendChatBubble(const QString& speaker, const QString& text, bool isUser) {
    ChatMessage msg;
    msg.speaker = speaker;
    msg.text = text;
    msg.isUser = isUser;
    msg.fromMic = m_activeTurnFromMic && isUser;
    msg.ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    m_currentSession.messages.append(msg);
    m_currentSession.updatedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    // Coalesce the user and placeholder bubbles. Let the network request leave
    // before laying out a potentially long conversation on the GUI thread.
    if (m_activeTurnFromMic) scheduleChatHtmlRefresh();
    else refreshChatHtml();
    refreshStudioFeed();
}

void MainWindow::refreshStudioFeed() {
    if (!m_studioFeed) return;
    const auto& pal = ThemeManager::instance().palette();
    QString html = QStringLiteral("<html><body style='font-family:\"Microsoft YaHei UI\"; font-size:11.5px; color:%1; margin:0;'>")
                       .arg(pal.onSurface.name());
    if (m_currentSession.messages.isEmpty()) {
        html += QStringLiteral("<span style='color:%1;'>当前会话暂无记录 — 实时通话或对话页的消息将同步显示在这里并自动保存。</span>")
                    .arg(pal.onSurfaceVariant.name());
    } else {
        const int start = qMax(0, m_currentSession.messages.size() - 6);
        for (int i = start; i < m_currentSession.messages.size(); ++i) {
            const auto& m = m_currentSession.messages[i];
            if (m.text.trimmed().isEmpty()) continue;
            const QString roleColor = m.isUser ? pal.primary.name() : pal.tertiary.name();
            html += QStringLiteral("<div style='margin:2px 0;'><b style='color:%1;'>%2：</b>%3</div>")
                        .arg(roleColor, m.speaker.toHtmlEscaped(),
                             m.text.left(140).toHtmlEscaped().replace(QStringLiteral("\n"), QStringLiteral(" ")));
        }
    }
    html += QStringLiteral("</body></html>");
    m_studioFeed->setHtml(html);
    if (auto* sb = m_studioFeed->verticalScrollBar()) sb->setValue(sb->maximum());
}

void MainWindow::startNewSession() {
    m_tts->interrupt();
    persistCurrentSession();
    m_llm->clearHistory();
    const auto cfg = currentLlmConfig();
    m_currentSession = SessionStore::instance().createNewSession(cfg.providerId, cfg.model, m_savedCharKey);
    m_lastLiveAiText.clear();
    refreshChatHtml();
    refreshStudioFeed();
    refreshSessionLists(m_chatSessionSearch ? m_chatSessionSearch->text() : QString());
}

void MainWindow::loadSessionById(const QString& sessionId) {
    if (sessionId.isEmpty()) return;
    if (!m_currentSession.id.isEmpty() && m_currentSession.id != sessionId) {
        persistCurrentSession();
    }
    const ChatSession loaded = SessionStore::instance().loadSession(sessionId);
    if (loaded.id.isEmpty()) return;
    m_tts->interrupt();
    m_currentSession = loaded;
    m_llm->setHistory(SessionStore::toLlmHistory(m_currentSession, 20));
    m_lastLiveAiText.clear();
    for (int i = m_currentSession.messages.size() - 1; i >= 0; --i) {
        if (!m_currentSession.messages[i].isUser && !m_currentSession.messages[i].text.trimmed().isEmpty()) {
            m_lastLiveAiText = m_currentSession.messages[i].text;
            break;
        }
    }
    refreshChatHtml();
    refreshStudioFeed();
    refreshSessionLists(m_chatSessionSearch ? m_chatSessionSearch->text() : QString());
}

void MainWindow::persistCurrentSession() {
    if (m_currentSession.id.isEmpty() || m_currentSession.messages.isEmpty()) return;
    m_currentSession.updatedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    SessionStore::instance().saveSession(m_currentSession);
    refreshSessionLists(m_chatSessionSearch ? m_chatSessionSearch->text() : QString());
    refreshDataStats();
}

void MainWindow::refreshSessionLists(const QString& filter) {
    const auto sessions = SessionStore::instance().searchSessions(filter);
    auto fillList = [&](QListWidget* lw, const QString& activeId) {
        if (!lw) return;
        lw->blockSignals(true);
        lw->clear();
        int activeRow = -1;
        for (int i = 0; i < sessions.size(); ++i) {
            const auto& s = sessions[i];
            const QString label = QStringLiteral("%1  (%2条)").arg(s.title).arg(s.messages.size());
            auto* item = new QListWidgetItem(label, lw);
            item->setData(Qt::UserRole, s.id);
            item->setToolTip(QStringLiteral("模型：%1 / %2\n更新：%3").arg(s.providerId, s.model, s.updatedAt));
            if (s.id == activeId) activeRow = i;
        }
        if (activeRow >= 0) lw->setCurrentRow(activeRow);
        lw->blockSignals(false);
    };
    fillList(m_chatSessionList, m_currentSession.id);
    fillList(m_dataSessionList, m_selectedDataSessionId.isEmpty() ? m_currentSession.id : m_selectedDataSessionId);
}

void MainWindow::refreshDataStats() {
    const StorageStats st = SessionStore::instance().computeStorageStats();
    if (m_statSessionsVal) {
        m_statSessionsVal->setText(QStringLiteral("%1 个 (%2)").arg(st.sessionCount).arg(SessionStore::formatByteSize(st.sessionsBytes)));
    }
    if (m_statMessagesVal) {
        m_statMessagesVal->setText(QStringLiteral("%1 条").arg(st.totalMessages));
    }
    if (m_statLogsVal) {
        m_statLogsVal->setText(QStringLiteral("%1 (%2个文件)").arg(SessionStore::formatByteSize(st.logsBytes)).arg(st.logFileCount));
    }
    if (m_statBooksVal) {
        m_statBooksVal->setText(QStringLiteral("%1 (%2个文件)").arg(SessionStore::formatByteSize(st.audiobooksBytes)).arg(st.audiobookFileCount));
    }
}

void MainWindow::exportSessionInteractive(const QString& sessionId, const QString& format) {
    ChatSession s = (sessionId == m_currentSession.id) ? m_currentSession : SessionStore::instance().loadSession(sessionId);
    if (s.messages.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("导出会话"), QStringLiteral("当前会话为空，暂无可导出的消息。"));
        return;
    }
    const QString ext = (format == QStringLiteral("json")) ? QStringLiteral("json")
                                                           : (format == QStringLiteral("txt") ? QStringLiteral("txt") : QStringLiteral("md"));
    const QString filter = (ext == QStringLiteral("json")) ? QStringLiteral("JSON (*.json)")
                                                           : (ext == QStringLiteral("txt") ? QStringLiteral("Text (*.txt)") : QStringLiteral("Markdown (*.md)"));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出历史会话"),
                                                      QStringLiteral("monetvoice_%1.%2").arg(s.id, ext), filter);
    if (path.isEmpty()) return;
    bool ok = false;
    if (ext == QStringLiteral("json")) ok = SessionStore::instance().exportSessionJson(s, path);
    else if (ext == QStringLiteral("txt")) ok = SessionStore::instance().exportSessionText(s, path);
    else ok = SessionStore::instance().exportSessionMarkdown(s, path);
    if (ok) {
        QMessageBox::information(this, QStringLiteral("导出成功"), QStringLiteral("已导出至：\n") + path);
    }
}

void MainWindow::renameSessionInteractive(const QString& sessionId) {
    if (sessionId.isEmpty()) return;
    const ChatSession s = (sessionId == m_currentSession.id) ? m_currentSession : SessionStore::instance().loadSession(sessionId);
    bool ok = false;
    const QString title = QInputDialog::getText(this, QStringLiteral("重命名会话"), QStringLiteral("请输入新的会话名称："),
                                                QLineEdit::Normal, s.title, &ok).trimmed();
    if (!ok || title.isEmpty()) return;
    if (sessionId == m_currentSession.id) {
        m_currentSession.title = title;
        persistCurrentSession();
    } else {
        SessionStore::instance().renameSession(sessionId, title);
        refreshSessionLists();
    }
}

void MainWindow::deleteSessionInteractive(const QString& sessionId) {
    if (sessionId.isEmpty()) return;
    if (QMessageBox::question(this, QStringLiteral("删除历史会话"), QStringLiteral("确定删除该历史会话吗？此操作不可撤销。")) !=
        QMessageBox::Yes) {
        return;
    }
    SessionStore::instance().deleteSession(sessionId);
    if (sessionId == m_currentSession.id) {
        m_currentSession = ChatSession();
        const auto rest = SessionStore::instance().listSessions();
        if (!rest.isEmpty()) loadSessionById(rest.first().id);
        else startNewSession();
    }
    refreshSessionLists();
    refreshDataStats();
}

void MainWindow::refreshChatHtml() {
    if (!m_chatView) return;
    const auto& pal = ThemeManager::instance().palette();
    QString html = QStringLiteral("<html><body style='font-family:\"Microsoft YaHei UI\"; font-size:13px; color:%1;'>")
                       .arg(pal.onSurface.name());
    if (m_currentSession.messages.isEmpty()) {
        html += QStringLiteral("<div style='text-align:center;color:%1;margin-top:64px;line-height:1.8;'>"
                               "已内置 <b>DeepSeek 官方</b> · <b>本地 Ollama</b> · <b>OpenCode Go</b> · <b>Command Goat</b>。<br>"
                               "左侧自动保存多会话历史记录，支持搜索与导出；首页「语音台」支持双阈值滞回 VAD 实时通话与快捷键控制。</div>")
                    .arg(pal.onSurfaceVariant.name());
    }
    for (const auto& t : m_currentSession.messages) {
        const QString bg = t.isUser ? pal.primaryContainer.name() : pal.surfaceContainer.name();
        const QString fg = t.isUser ? pal.onPrimaryContainer.name() : pal.onSurface.name();
        const QString align = t.isUser ? QStringLiteral("right") : QStringLiteral("left");
        const QString meta = t.ts.isEmpty() ? t.speaker.toHtmlEscaped()
                                            : QStringLiteral("%1 · %2").arg(t.speaker.toHtmlEscaped(), t.ts.toHtmlEscaped());
        html += QStringLiteral(
                    "<div style='text-align:%1; margin:10px 4px;'>"
                    "<div style='font-size:11px; color:%2; margin-bottom:4px;'>%3</div>"
                    "<span style='display:inline-block; background:%4; color:%5; padding:10px 14px; "
                    "border-radius:16px; text-align:left;'>%6</span></div>")
                    .arg(align, pal.onSurfaceVariant.name(), meta, bg, fg,
                         t.text.toHtmlEscaped().replace(QStringLiteral("\n"), QStringLiteral("<br>")));
    }
    html += QStringLiteral("</body></html>");
    m_chatView->setHtml(html);
    if (auto* sb = m_chatView->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}

void MainWindow::loadSavedSettings() {
    QSettings s(QStringLiteral("MonetVoice"), QStringLiteral("Client"));
    const int seed = s.value(QStringLiteral("theme/seed"), 0).toInt();
    const bool dark = s.value(QStringLiteral("theme/dark"), false).toBool();
    m_paletteCombo->setCurrentIndex(qBound(0, seed, 3));
    ThemeManager::instance().setSeed(static_cast<MonetSeed>(qBound(0, seed, 3)));
    ThemeManager::instance().setDark(dark);

    for (const auto& preset : LlmChatClient::presets()) {
        ProviderProfile prof;
        const QString pfx = QStringLiteral("providers/%1/").arg(preset.id);
        prof.baseUrl = s.value(pfx + QStringLiteral("baseUrl"), preset.defaultBaseUrl).toString();
        // Auto-migrate legacy Command Goat URL (/v1 -> /provider/v1)
        if (preset.id == QStringLiteral("command_goat") &&
            (prof.baseUrl == QStringLiteral("https://api.commandcode.ai/v1") ||
             prof.baseUrl == QStringLiteral("https://api.commandcode.ai/v1/"))) {
            prof.baseUrl = preset.defaultBaseUrl;
        }
        prof.apiKey = SecurityUtils::decryptSecret(s.value(pfx + QStringLiteral("apiKeyEnc"), QString()).toString());
        prof.model = s.value(pfx + QStringLiteral("model"), preset.defaultModel).toString();
        prof.cachedModels = s.value(pfx + QStringLiteral("cachedModels")).toStringList();
        m_providerProfiles[preset.id] = prof;
    }

    m_llmSysEdit->setText(s.value(QStringLiteral("llm/systemPrompt"), m_llmSysEdit->text()).toString());
    m_autoSpeakInChat = s.value(QStringLiteral("voice/autoSpeakInChat"), true).toBool();
    m_autoEmotionShift = s.value(QStringLiteral("voice/autoEmotionShift"), true).toBool();
    m_webSearchEnabled = s.value(QStringLiteral("llm/webSearch"), false).toBool();
    m_chatAutoSpeakChip->setChecked(m_autoSpeakInChat);
    m_chatAutoEmotionChip->setChecked(m_autoEmotionShift);
    if (m_webSearchChip) m_webSearchChip->setChecked(m_webSearchEnabled);
    if (m_effortCombo) {
        const QString savedEffort = s.value(QStringLiteral("llm/reasoningEffort"), QStringLiteral("auto")).toString();
        const int eIdx = m_effortCombo->findData(savedEffort);
        if (eIdx >= 0) m_effortCombo->setCurrentIndex(eIdx);
    }

    const int vadT = s.value(QStringLiteral("mic/vadThreshold"), 18).toInt();
    int vadS = s.value(QStringLiteral("mic/vadSilenceMs"), 480).toInt();
    if (!s.contains("mic/streaming") && vadS == 720) vadS = 480;
    m_streamingAsr->setChecked(s.value("mic/streaming", true).toBool());
    m_fastReply->setChecked(s.value("mic/fastReply", true).toBool());
    m_conversation->setStreamingEnabled(m_streamingAsr->isChecked());
    m_aec->setChecked(s.value("mic/echo", true).toBool());
    m_mic->setEchoCancellationEnabled(m_aec->isChecked());
    m_vadThreshSlider->setValue(vadT);
    m_vadSilenceSlider->setValue(vadS);

    m_savedInputDevId = s.value(QStringLiteral("audio/inputDeviceId"), QString()).toString();
    m_savedOutputDevId = s.value(QStringLiteral("audio/outputDeviceId"), QString()).toString();
    refreshAudioDeviceCombos();
    const bool headset = m_outputDevCombo->currentText().contains(QRegularExpression(
        QStringLiteral("耳机|耳麦|headphone|headset|enco|airpods"), QRegularExpression::CaseInsensitiveOption));
    m_headphones->setChecked(s.value("mic/headphones/" + m_outputDevCombo->currentData().toString(), headset).toBool());

    m_prosody->selectProfile(s.value("voice/prosody").toString());
    m_savedLanguage = s.value("voice/language", "auto").toString();
    m_savedCharKey = s.value(QStringLiteral("voice/character"), QString()).toString();
    m_selectedEmotion = s.value(QStringLiteral("voice/emotion"), QStringLiteral("default")).toString();

    if (m_speedSlider) m_speedSlider->setValue(s.value(QStringLiteral("tts/speed"), 100).toInt());
    if (m_tempSlider) m_tempSlider->setValue(s.value(QStringLiteral("tts/temp"), 100).toInt());
    if (m_topKSlider) m_topKSlider->setValue(s.value(QStringLiteral("tts/topK"), 15).toInt());
    if (m_pauseSlider) m_pauseSlider->setValue(s.value(QStringLiteral("tts/pause"), 10).toInt());
    const bool defaults = m_speedSlider->value() == 100 && m_tempSlider->value() == 100 &&
                          m_topKSlider->value() == 15 && m_pauseSlider->value() == 10;
    m_followEmotion->setChecked(s.value(QStringLiteral("tts/followEmotion"), defaults).toBool());
    const int langIdx = m_refLanguage->findData(s.value(QStringLiteral("tts/refLanguage"), QStringLiteral("zh")));
    m_refLanguage->setCurrentIndex(qMax(0, langIdx));
    if (m_firstChunkSlider) m_firstChunkSlider->setValue(s.value(QStringLiteral("tts/firstChunk"), 10).toInt());
    if (m_customRefWavEdit) m_customRefWavEdit->setText(s.value(QStringLiteral("tts/customRefWav"), QString()).toString());
    if (m_customRefTextEdit) m_customRefTextEdit->setText(s.value(QStringLiteral("tts/customRefText"), QString()).toString());

    m_dndEnabled = s.value(QStringLiteral("notify/dnd"), false).toBool();
    if (m_dndChip) m_dndChip->setChecked(m_dndEnabled);
    m_backupProviderId = s.value(QStringLiteral("llm/backupProvider"), QString()).toString();
    if (m_backupProviderCombo) {
        const int bIdx = m_backupProviderCombo->findData(m_backupProviderId);
        m_backupProviderCombo->setCurrentIndex(bIdx >= 0 ? bIdx : 0);
    }

    const QString activeId = s.value(QStringLiteral("llm/activeProvider"), QStringLiteral("deepseek")).toString();
    m_providerCombo->blockSignals(true);
    const int pIdx = m_providerCombo->findData(activeId);
    m_providerCombo->setCurrentIndex(pIdx >= 0 ? pIdx : 0);
    m_providerCombo->blockSignals(false);
    loadProviderIntoUi(m_providerCombo->currentData().toString());
    updateStudioVadBadge(QStringLiteral("● 语音待命"), false);
}

void MainWindow::saveSettings() {
    syncCurrentProviderToMap();
    QSettings s(QStringLiteral("MonetVoice"), QStringLiteral("Client"));
    s.setValue(QStringLiteral("theme/seed"), static_cast<int>(ThemeManager::instance().seed()));
    s.setValue(QStringLiteral("theme/dark"), ThemeManager::instance().isDark());
    s.setValue(QStringLiteral("notify/dnd"), m_dndEnabled);
    s.setValue(QStringLiteral("llm/backupProvider"), m_backupProviderId);
    s.setValue(QStringLiteral("llm/activeProvider"), m_activeProviderId);
    s.setValue(QStringLiteral("llm/systemPrompt"), m_llmSysEdit->text().trimmed());
    s.setValue(QStringLiteral("voice/autoSpeakInChat"), m_autoSpeakInChat);
    s.setValue(QStringLiteral("voice/autoEmotionShift"), m_autoEmotionShift);
    s.setValue(QStringLiteral("voice/character"), m_savedCharKey);
    s.setValue(QStringLiteral("voice/emotion"), m_selectedEmotion);
    s.setValue(QStringLiteral("llm/webSearch"), m_webSearchEnabled);
    if (m_effortCombo) s.setValue(QStringLiteral("llm/reasoningEffort"), m_effortCombo->currentData().toString());
    s.setValue(QStringLiteral("mic/vadThreshold"), m_vadThreshSlider->value());
    s.setValue("voice/prosody", m_prosody->selectedProfile());
    s.setValue("voice/language", m_savedLanguage);
    s.setValue("mic/streaming", m_streamingAsr->isChecked());
    s.setValue("mic/fastReply", m_fastReply->isChecked());
    s.setValue("mic/echo", m_aec->isChecked());
    s.setValue("mic/headphones/" + m_outputDevCombo->currentData().toString(), m_headphones->isChecked());
    s.setValue(QStringLiteral("mic/vadSilenceMs"), m_vadSilenceSlider->value());
    s.setValue(QStringLiteral("audio/inputDeviceId"), m_savedInputDevId);
    s.setValue(QStringLiteral("audio/outputDeviceId"), m_savedOutputDevId);
    if (m_speedSlider) s.setValue(QStringLiteral("tts/speed"), m_speedSlider->value());
    if (m_tempSlider) s.setValue(QStringLiteral("tts/temp"), m_tempSlider->value());
    if (m_topKSlider) s.setValue(QStringLiteral("tts/topK"), m_topKSlider->value());
    if (m_pauseSlider) s.setValue(QStringLiteral("tts/pause"), m_pauseSlider->value());
    s.setValue(QStringLiteral("tts/followEmotion"), m_followEmotion->isChecked());
    s.setValue(QStringLiteral("tts/refLanguage"), m_refLanguage->currentData());
    if (m_firstChunkSlider) s.setValue(QStringLiteral("tts/firstChunk"), m_firstChunkSlider->value());
    if (m_customRefWavEdit) s.setValue(QStringLiteral("tts/customRefWav"), m_customRefWavEdit->text().trimmed());
    if (m_customRefTextEdit) s.setValue(QStringLiteral("tts/customRefText"), m_customRefTextEdit->text().trimmed());

    for (auto it = m_providerProfiles.constBegin(); it != m_providerProfiles.constEnd(); ++it) {
        const QString pfx = QStringLiteral("providers/%1/").arg(it.key());
        s.setValue(pfx + QStringLiteral("baseUrl"), it.value().baseUrl);
        s.setValue(pfx + QStringLiteral("apiKeyEnc"), SecurityUtils::encryptSecret(it.value().apiKey));
        s.setValue(pfx + QStringLiteral("model"), it.value().model);
        s.setValue(pfx + QStringLiteral("cachedModels"), it.value().cachedModels);
    }
}

} // namespace monetvoice
