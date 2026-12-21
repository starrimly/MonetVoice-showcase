#include "core/DialogueSpeech.h"

#include <QRegularExpression>

namespace monetvoice {
namespace {

QString inferEmotion(const QString& text) {
    // Acknowledging another person's feelings is different from expressing them.
    // Ambiguous mentions and negated cues keep the user's selected voice preset.
    static const QRegularExpression comfort(QStringLiteral(
        R"(别(?:再|太|那么)?(?:生气|担心|难过|伤心|着急|害怕|紧张)|不用(?:怕|担心|着急)|不必担心|没事的|(?:^|[，,])没关系|辛苦(?:你)?(?:了|啦)|晚安|早点休息|慢慢(?:来|说|讲)|我在听|我陪你|抱抱|心疼你|(?:我知道|我理解|听起来|你一定|你是不是).{0,9}(?:难过|生气|伤心|委屈|不好受|不开心))"));
    static const QRegularExpression negated(QStringLiteral(
        R"((?:不是|并非|没有|没|不再|不会|不想|不必|不太|不能|不怎么|并不|别)(?:那么|很|太|再|不)?(?:开心|高兴|生气|伤心|难过|讨厌|激动)|(?:不|未)(?:伤心|难过|生气|讨厌)|(?:开心|高兴|生气|难过|伤心)(?:吗|么|不开心|不高兴))"));
    static const QRegularExpression sad(QStringLiteral(
        R"(抱歉|对不起|遗憾|可惜|(?:我|真|好|很|有点|特别|太)(?:难过|伤心|失落|委屈)|(?:不|没法)(?:开心|高兴)|想哭)"));
    static const QRegularExpression angry(QStringLiteral(
        R"(气死我了|岂有此理|太可恶了|太过分了|我(?:真的|真|很|太|特别)?(?:生气了|愤怒|讨厌)|^可恶[！!])"));
    static const QRegularExpression excited(QStringLiteral(
        R"(^(?:哇|哇塞|天哪|天啊|耶)[，,！!呀啊～~]|太厉害了|太激动了|难以置信|我们赢了[！!])"));
    static const QRegularExpression happy(QStringLiteral(
        R"(哈哈(?!镜)|太好了|真棒|太棒了|恭喜|真为你高兴|(?:好|很|真|太|特别|真是|我|超)(?:开心|高兴)|(?:开心|高兴)(?:啦|呀|啊|极了|[！!])|好消息[！!])"));
    static const QRegularExpression reassurance(QStringLiteral(
        R"(不是你的错|你已经做得很好|先歇一会|不着急|先深呼吸|想说就说|别勉强|我一直在(?:听|这里|陪|[，。！？]|$)|我都在听|你愿意说说)"));
    static const QRegularExpression mention(QStringLiteral(
        R"((?:叫做|这个词|这个字|这句话|翻译|怎么读|是什么意思|举个例子|情绪标签)|(?:不|没|并非|不是)(?:会|说|觉得|真的|那么|算)?(?:太好了|真棒|太棒了|太厉害|太过分|想哭|遗憾|可惜|很高兴|很开心)|(?:开心|生气|伤心|难过|高兴)(?:了)?[？?])"));
    if (mention.match(text).hasMatch()) return {};
    if (comfort.match(text).hasMatch() || reassurance.match(text).hasMatch()) return QStringLiteral("温柔");
    if (negated.match(text).hasMatch()) return {};
    if (sad.match(text).hasMatch()) return QStringLiteral("悲伤");
    if (angry.match(text).hasMatch()) return QStringLiteral("愤怒");
    if (excited.match(text).hasMatch()) return QStringLiteral("激动");
    if (happy.match(text).hasMatch()) return QStringLiteral("开心");
    return {};
}

const QString strong = QStringLiteral("。！？!?…\n");
const QString soft = QStringLiteral("，；：,;:—～~");
const QString closers = QStringLiteral("”’」』】）》\"')]");
const QRegularExpression tag(QStringLiteral(
    R"([\[【][ \t]{0,3}(?:情绪[：:][ \t]{0,3})?(开心|温柔|悲伤|激动|愤怒|平静|自然|default)[ \t]{0,3}[\]】])"));

bool wordChar(QChar c) {
    return c.unicode() < 128 && (c.isLetterOrNumber() || QStringLiteral(".-,:/_+'%").contains(c));
}

bool numberSeparator(QStringView value, int i) {
    return i > 0 && value[i - 1].isDigit() && QStringLiteral(".,:，：．～~").contains(value[i]) &&
           (i + 1 == value.size() || value[i + 1].isDigit());
}

bool tokenChar(QStringView value, int i) {
    return wordChar(value[i]) || value[i].isDigit() || numberSeparator(value, i) ||
           (i > 0 && value[i - 1].isDigit() && QStringLiteral("年月日号时点分秒％‰℃").contains(value[i]));
}

bool shortLead(QStringView phrase) {
    // Combine a brief acknowledgement with its explanation, but never across a mood tag.
    static const QRegularExpression lead(QStringLiteral(
        R"(^(?:嗯嗯?|嗯哼|啊|哦哦?|噢|唔|好|好[的呀啊吧]|行|行啊|对|对的|是的|当然|可以|OK)[。！!…\n]+$)"),
        QRegularExpression::CaseInsensitiveOption);
    return lead.matchView(phrase.trimmed()).hasMatch();
}

bool safeSpace(QStringView value, int i) {
    if (i < 4 || value[i - 1] == '.' || value[i - 1].isDigit()) return false;
    return value.left(i).trimmed().size() >= 4;
}

bool sentencePeriod(QStringView value, int i) {
    if (i + 1 >= value.size() || !value[i + 1].isSpace()) return false;
    // Keep titles, initials, e.g. and U.S. with the following word.
    static const QRegularExpression abbreviated(
        QStringLiteral(R"((?:^|[^A-Za-z])(?:Mr|Mrs|Ms|Dr|Prof|Sr|Jr|St|vs|etc|(?:[A-Za-z]\.)*[A-Za-z])\.$)"),
        QRegularExpression::CaseInsensitiveOption);
    return !abbreviated.matchView(value.left(i + 1)).hasMatch();
}

// Keep complete ASCII identifiers and units together, even when streamed character by character.
int hardBoundary(QStringView value, int hard, int space, bool done) {
    int cut = hard;
    if (done && value.size() <= hard + 3) return static_cast<int>(value.size());
    if (tokenChar(value, cut - 1)) {
        int start = cut - 1;
        while (start > 0 && tokenChar(value, start - 1)) --start;
        if (start >= 6 && (cut == value.size() || tokenChar(value, cut))) {
            // The preceding phrase can already play while the rest of the identifier arrives.
            cut = start;
        } else if (space > 0 && (cut == value.size() || tokenChar(value, cut))) {
            cut = space;
        } else {
            while (cut < value.size() && cut < hard + 48 && tokenChar(value, cut)) ++cut;
            if (cut == value.size() && cut < hard + 48 && !done) return 0;
        }
    } else {
        // Near a length limit, prefer the start of the next phrase over the middle of a word.
        static const QRegularExpression linking(QStringLiteral(
            R"(但是|不过|所以|然后|接着|而且|其实|如果|因为|同时|接下来|要不要|不如|我们可以)"));
        auto it = linking.globalMatchView(value.left(hard), hard / 2);
        while (it.hasNext()) cut = static_cast<int>(it.next().capturedStart());
        if (cut == hard && space > hard / 2) cut = space;
    }
    if (value[cut - 1].isHighSurrogate()) --cut;
    return cut;
}
} // namespace

DialogueSpeech::DialogueSpeech(int firstTarget) : m_firstTarget(qBound(6, firstTarget, 24)) {}

QVector<SpeechClause> DialogueSpeech::push(const QString& delta, bool final) {
    static const QRegularExpression spoken(QStringLiteral(R"([\p{L}\p{N}])"));
    QVector<SpeechClause> clauses;
    m_pending += delta;
    while (!m_pending.isEmpty()) {
        const auto match = tag.match(m_pending, 0, QRegularExpression::PartialPreferCompleteMatch);
        if (match.hasMatch() && match.capturedStart() == 0) {
            m_emotion = match.captured(1);
            if (m_emotion == QStringLiteral("自然")) m_emotion = QStringLiteral("default");
            m_pending.remove(0, match.capturedLength());
            continue;
        }
        // An incomplete directive is held across events and discarded if the model stops mid-tag.
        if (final && match.hasPartialMatch()) m_pending.truncate(match.capturedStart());
        const int n = match.hasMatch() || match.hasPartialMatch() ? match.capturedStart() : m_pending.size();
        if (!n) break;
        const QStringView text = QStringView(m_pending).left(n);
        const bool done = final || match.hasMatch();
        const int hard = m_first ? m_firstTarget + 8 : 48;
        const int minSoft = m_first ? qMax(4, m_firstTarget / 2) : 16;
        int cut = 0;
        int space = 0;
        for (int i = 0; i < qMin(n, hard); ++i) {
            const QChar ch = text[i];
            if (ch.isSpace() && safeSpace(text, i)) space = i + 1;
            if (numberSeparator(text, i)) continue;
            if (ch == ':' && (i + 1 == n || text[i + 1] == '/')) continue;
            if (strong.contains(ch) || (ch == '.' && sentencePeriod(text, i)) ||
                (i >= minSoft && soft.contains(ch))) {
                cut = i + 1;
                while (cut < n && (strong.contains(text[cut]) || closers.contains(text[cut]) ||
                                   (text[cut] == ch && soft.contains(ch)))) ++cut;
                if (cut <= 5 && (!done || cut < n) && shortLead(text.left(cut))) {
                    i = cut - 1;
                    cut = 0;
                    continue;
                }
                break;
            }
        }
        if (!cut && n >= hard) cut = hardBoundary(text, hard, space, done);
        if (!cut && done) cut = n;
        if (!cut) break;
        const QString phrase = m_pending.left(cut).trimmed();
        m_pending.remove(0, cut);
        if (!spoken.match(phrase).hasMatch()) continue;
        clauses.append(SpeechClause{phrase, m_emotion.isEmpty() ? inferEmotion(phrase) : m_emotion});
        m_first = false;
    }
    return clauses;
}

QVector<SpeechClause> DialogueSpeech::flushFirst() {
    if (!m_first) return {};
    if (shortLead(m_pending)) return push({}, true);
    if (tag.match(m_pending, 0, QRegularExpression::PartialPreferCompleteMatch).hasPartialMatch()) return {};
    // A particle in the middle of a word (了解, 了不起, 吧台) is not a natural pause.
    static const QString particles = QStringLiteral("呢呀啊吧啦了哦噢喔嘛哟耶");
    int cut = 0;
    for (int i = 1; i < qMin<qsizetype>(5, m_pending.size()); ++i) {
        if (strong.contains(m_pending[i]) && shortLead(QStringView(m_pending).left(i + 1))) cut = i + 1;
    }
    if (!cut && m_pending.trimmed().size() < 6) return {};
    for (int i = 4; i < m_pending.size(); ++i) {
        const auto c = m_pending[i];
        if (numberSeparator(m_pending, i)) continue;
        if (c.isSpace() && !safeSpace(m_pending, i)) continue;
        if (c == ':' && (i + 1 == m_pending.size() || m_pending[i + 1] == '/')) continue;
        if (c.isSpace() || soft.contains(c) || (particles.contains(c) && i + 1 == m_pending.size()))
            cut = i + 1;
    }
    if (cut < 4 && m_pending.size() >= m_firstTarget && m_pending.back().script() == QChar::Script_Han)
        cut = m_pending.size();
    if (!cut) return {};
    const auto rest = m_pending.mid(cut);
    m_pending.truncate(cut);
    const auto clauses = push({}, true);
    m_pending += rest;
    return clauses;
}

} // namespace monetvoice
