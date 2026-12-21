#pragma once

#include <QButtonGroup>
#include <QComboBox>
#include <QCheckBox>
#include "core/ConversationController.h"
#include <QFrame>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMap>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSlider>
#include <QStackedWidget>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QTextBrowser>
#include <QTimer>
#include <QVector>

#include "audio/MicVoiceCapturer.h"
#include "audio/StreamAudioPlayer.h"
#include "core/BackendManager.h"
#include "core/LlmChatClient.h"
#include "core/SessionStore.h"
#include "core/TtsStreamClient.h"
#include "theme/MaterialWidgets.h"

namespace monetvoice {

struct ProviderProfile {
    QString baseUrl;
    QString apiKey;
    QString model;
    QStringList cachedModels;
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void setupUi();
    QWidget* buildTopBar();
    QWidget* buildNavRail();
    QWidget* buildStudioPage();
    QWidget* buildChatPage();
    QWidget* buildAudiobookPage();
    QWidget* buildDataManagerPage();
    QWidget* buildTuningPage();
    QWidget* buildSystemSettingsPage();

    void applyThemeVisuals();
    void loadSavedSettings();
    void saveSettings();
    void scheduleSaveSettings();
    void syncCurrentProviderToMap();
    void loadProviderIntoUi(const QString& providerId);
    void populateModelCombo(const QStringList& models, const QString& selectedModel);
    void syncCharacterSelection(const QString& key, bool notifyBackend);
    void syncEmotionSelection(const QString& emo);
    void refreshAudioDeviceCombos();
    void refreshReferenceStatus();
    void bindSelectedReference();

    // Multi-session history & data management
    void startNewSession();
    void loadSessionById(const QString& sessionId);
    void persistCurrentSession();
    void refreshSessionLists(const QString& filter = {});
    void refreshDataStats();
    void exportSessionInteractive(const QString& sessionId, const QString& format);
    void renameSessionInteractive(const QString& sessionId);
    void deleteSessionInteractive(const QString& sessionId);
    void refreshStudioFeed();

    TtsParams currentParams() const;
    LlmConfig currentLlmConfig() const;

    void onSpeakClicked();
    void onTogglePttClicked();
    void onToggleMicCallClicked();
    void onInterruptClicked();
    void onSaveWavClicked();
    void onSendChatClicked();
    void sendDialogueTurn(const QString& userText, bool fromMic);
    void onRefreshModelsClicked();
    void runSelfCheck(bool silentAuto);
    void appendChatBubble(const QString& speaker, const QString& text, bool isUser);
    void scheduleChatHtmlRefresh();
    void refreshChatHtml();
    void updateStudioVadBadge(const QString& text, bool active = false);
    void syncStudioModelFromChat();

    // Core services
    StreamAudioPlayer* m_player = nullptr;
    MicVoiceCapturer* m_mic = nullptr;
    BackendManager* m_backend = nullptr;
    ConversationController* m_conversation = nullptr;
    TtsStreamClient* m_tts = nullptr;
    LlmChatClient* m_llm = nullptr;

    // Navigation & Theme
    QStackedWidget* m_pages = nullptr;
    QButtonGroup* m_navGroup = nullptr;
    QLabel* m_catLogoLbl = nullptr;
    QComboBox* m_paletteCombo = nullptr;
    MdButton* m_darkToggleBtn = nullptr;
    QLabel* m_statusBadge = nullptr;
    QLabel* m_vramBadge = nullptr;

    // Page 0: Studio (Realtime Mic Voice Chat + Live Orb + Quick LLM/Ollama Selector + Text TTS)
    VoiceOrbWidget* m_orb = nullptr;
    QProgressBar* m_micMeter = nullptr;
    QLabel* m_studioVadBadge = nullptr;
    QLabel* m_vadDebugLbl = nullptr;
    QComboBox* m_studioProviderCombo = nullptr;
    QComboBox* m_studioModelCombo = nullptr;
    MdButton* m_studioRefreshModelsBtn = nullptr;
    MdButton* m_pttBtn = nullptr;
    MdButton* m_micCallBtn = nullptr;
    QLabel* m_liveUserLbl = nullptr;
    QLabel* m_liveAiLbl = nullptr;
    QTextBrowser* m_studioFeed = nullptr;
    QLabel* m_ttfaValue = nullptr;
    QLabel* m_rtfValue = nullptr;
    QLabel* m_durValue = nullptr;
    QComboBox* m_engineCombo = nullptr;
    QComboBox* m_languageCombo = nullptr;
    QComboBox* m_materialCombo = nullptr;
    QString m_savedLanguage;
    void populateVoices(const QString& key);
    void updateLanguages();
    QComboBox* m_charCombo = nullptr;
    QWidget* m_emotionBar = nullptr;
    QButtonGroup* m_emotionGroup = nullptr;
    QPlainTextEdit* m_studioInput = nullptr;
    MdButton* m_speakBtn = nullptr;
    MdButton* m_stopBtn = nullptr;
    MdButton* m_saveBtn = nullptr;

    // Page 1: Realtime Chat (Voice GPT + Synced Voice/Emotion + Multi-Provider AI)
    QComboBox* m_providerCombo = nullptr;
    QComboBox* m_modelCombo = nullptr;
    MdButton* m_refreshModelsBtn = nullptr;
    MdButton* m_toggleDrawerBtn = nullptr;
    QLabel* m_modelStatusLbl = nullptr;
    QFrame* m_providerDrawer = nullptr;
    QLineEdit* m_llmUrlEdit = nullptr;
    QLineEdit* m_llmKeyEdit = nullptr;
    QLineEdit* m_llmSysEdit = nullptr;

    QComboBox* m_chatCharCombo = nullptr;
    QComboBox* m_chatEmoCombo = nullptr;
    QComboBox* m_effortCombo = nullptr;
    QComboBox* m_personaCombo = nullptr;
    MdChip* m_webSearchChip = nullptr;
    MdChip* m_chatAutoSpeakChip = nullptr;
    MdChip* m_chatAutoEmotionChip = nullptr;
    QLabel* m_chatVoiceStatusLbl = nullptr;

    // Chat sidebar (Multi-session history)
    QLineEdit* m_chatSessionSearch = nullptr;
    QListWidget* m_chatSessionList = nullptr;

    QTextBrowser* m_chatView = nullptr;
    QLineEdit* m_chatInput = nullptr;
    MdButton* m_chatSendBtn = nullptr;
    MdButton* m_chatStopBtn = nullptr;

    ChatSession m_currentSession;
    QString m_activeProviderId = QStringLiteral("deepseek");
    QMap<QString, ProviderProfile> m_providerProfiles;

    // Page 3: History & Data Management Center
    QLabel* m_statSessionsVal = nullptr;
    QLabel* m_statMessagesVal = nullptr;
    QLabel* m_statLogsVal = nullptr;
    QLabel* m_statBooksVal = nullptr;
    QLineEdit* m_dataSearchEdit = nullptr;
    QListWidget* m_dataSessionList = nullptr;
    QTextBrowser* m_dataSessionPreview = nullptr;
    QString m_selectedDataSessionId;

    // Page 2: Audiobook & Kindle KPW6 Workshop
    QLabel* m_abBookTitleLbl = nullptr;
    QListWidget* m_abChapterList = nullptr;
    QPlainTextEdit* m_abPreview = nullptr;
    QComboBox* m_abNarratorCombo = nullptr;
    QComboBox* m_abDialogueCombo = nullptr;
    QComboBox* m_abFormatCombo = nullptr;
    QLabel* m_abStatusLbl = nullptr;
    QString m_abBookTitle;
    QJsonArray m_abChapters;
    QString m_abActiveJobId;
    QTimer m_abPollTimer;

    // System Tray & Voice Notification Center
    QSystemTrayIcon* m_tray = nullptr;
    QTimer m_notifyPollTimer;
    MdChip* m_dndChip = nullptr;
    QComboBox* m_backupProviderCombo = nullptr;
    bool m_dndEnabled = false;
    QString m_backupProviderId;
    QString m_lastSentUserText;
    bool m_failoverTried = false;

    // Page 3: Voice Tuning
    MdChip* m_followEmotion = nullptr;
    class ProsodyTools* m_prosody = nullptr;
    QComboBox* m_refLanguage = nullptr;
    QComboBox* m_refEmotion = nullptr;
    QComboBox* m_refCharacter = nullptr;
    QLabel* m_refStatus = nullptr;
    QLabel* m_studioReference = nullptr;
    MdButton* m_bindRefButton = nullptr;
    QSlider* m_speedSlider = nullptr;
    QLabel* m_speedLabel = nullptr;
    QSlider* m_tempSlider = nullptr;
    QLabel* m_tempLabel = nullptr;
    QSlider* m_topKSlider = nullptr;
    QLabel* m_topKLabel = nullptr;
    QSlider* m_pauseSlider = nullptr;
    QLabel* m_pauseLabel = nullptr;
    QSlider* m_firstChunkSlider = nullptr;
    QLabel* m_firstChunkLabel = nullptr;
    QLineEdit* m_customRefWavEdit = nullptr;
    QLineEdit* m_customRefTextEdit = nullptr;

    // Page 3: System Settings & Audit Logs
    QComboBox* m_inputDevCombo = nullptr;
    QComboBox* m_outputDevCombo = nullptr;
    QCheckBox* m_streamingAsr = nullptr;
    QCheckBox* m_fastReply = nullptr;
    QCheckBox* m_aec = nullptr;
    QCheckBox* m_headphones = nullptr;
    QSlider* m_vadThreshSlider = nullptr;
    QLabel* m_vadThreshLabel = nullptr;
    QSlider* m_vadSilenceSlider = nullptr;
    QLabel* m_vadSilenceLabel = nullptr;
    QLabel* m_doctorReportLbl = nullptr;
    QPlainTextEdit* m_logView = nullptr;

    // Voice & Call State
    QVector<VoiceCharacter> m_characters;
    QStringList m_emotionList;
    QString m_selectedEmotion = QStringLiteral("default");
    QString m_savedCharKey;
    QString m_savedInputDevId;
    QString m_savedOutputDevId;
    bool m_voicesFetched = false;
    bool m_startupCheckDone = false;
    bool m_autoSpeakInChat = true;
    bool m_autoEmotionShift = true;
    bool m_webSearchEnabled = false;
    bool m_activeTurnFromMic = false;
    bool m_thinkingNotified = false;
    QString m_lastLiveAiText;
    QTimer m_chatHtmlTimer;
    QTimer m_saveSettingsTimer;
};

} // namespace monetvoice
