#pragma once

#include <QString>
#include <QVector>

namespace monetvoice {

struct SpeechClause {
    QString text;
    QString emotion;
};

// One instance per LLM turn. Never emit an incomplete emotion tag to TTS.
class DialogueSpeech {
public:
    explicit DialogueSpeech(int firstTarget = 10);
    QVector<SpeechClause> push(const QString& delta, bool final = false);

    QVector<SpeechClause> flushFirst();
    bool waitingForFirst() const { return m_first; }

private:
    QString m_pending;
    QString m_emotion;
    int m_firstTarget;
    bool m_first = true;
};

} // namespace monetvoice
