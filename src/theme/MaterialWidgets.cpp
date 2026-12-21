#include "theme/MaterialWidgets.h"

#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <cmath>

#include "theme/ThemeManager.h"

namespace monetvoice {

// ---------------------------------------------------------------------------
// MdButton (Material Design 3 Pill Button)
// ---------------------------------------------------------------------------
MdButton::MdButton(const QString& text, Variant variant, icons::Id iconId, QWidget* parent)
    : QPushButton(text, parent), m_variant(variant), m_icon(iconId) {
    setCursor(Qt::PointingHandCursor);
    setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    setMinimumHeight(38);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

void MdButton::setVariant(Variant v) {
    m_variant = v;
    update();
}

void MdButton::setIconId(icons::Id id) {
    m_icon = id;
    update();
}

QSize MdButton::sizeHint() const {
    const QFontMetrics fm(font());
    int w = fm.horizontalAdvance(text()) + 34;
    if (m_icon != icons::Id::None) w += (text().isEmpty() ? 10 : 24);
    return QSize(qMax(w, 42), 38);
}

void MdButton::enterEvent(QEnterEvent* event) {
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void MdButton::leaveEvent(QEvent* event) {
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void MdButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& pal = ThemeManager::instance().palette();

    QColor bg, fg, border = Qt::transparent;
    switch (m_variant) {
    case Variant::Filled:
        bg = m_hovered ? pal.primaryHover : pal.primary;
        fg = pal.onPrimary;
        break;
    case Variant::Tonal:
        bg = m_hovered ? pal.primaryContainer.darker(pal.dark ? 90 : 104) : pal.primaryContainer;
        fg = pal.onPrimaryContainer;
        break;
    case Variant::Outlined:
        bg = m_hovered ? pal.surfaceContainerHigh : Qt::transparent;
        fg = pal.primary;
        border = pal.outlineVariant;
        break;
    case Variant::Danger:
        bg = m_hovered ? pal.error.darker(108) : pal.errorContainer;
        fg = m_hovered ? QColor(0xFF, 0xFF, 0xFF) : pal.error;
        break;
    }

    if (!isEnabled()) {
        bg.setAlphaF(0.45f);
        fg.setAlphaF(0.50f);
    } else if (isDown()) {
        bg = bg.darker(108);
    }

    const QRectF r = rect().adjusted(1.0, 1.0, -1.0, -1.0);
    const qreal radius = r.height() * 0.5;
    p.setBrush(bg);
    p.setPen(border == Qt::transparent ? Qt::NoPen : QPen(border, 1.1));
    p.drawRoundedRect(r, radius, radius);

    const QFontMetrics fm(font());
    const bool hasIcon = (m_icon != icons::Id::None);
    const bool hasText = !text().isEmpty();
    const int iconSize = 17;
    const int gap = (hasIcon && hasText) ? 7 : 0;
    const int totalW = (hasIcon ? iconSize : 0) + gap + (hasText ? fm.horizontalAdvance(text()) : 0);
    qreal x = r.center().x() - totalW * 0.5;

    if (hasIcon) {
        icons::paint(p, m_icon, QRectF(x, r.center().y() - iconSize * 0.5, iconSize, iconSize), fg, 1.85);
        x += iconSize + gap;
    }
    if (hasText) {
        p.setPen(fg);
        p.setFont(font());
        p.drawText(QRectF(x, r.top(), fm.horizontalAdvance(text()) + 4, r.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, text());
    }
}

// ---------------------------------------------------------------------------
// MdChip (Material Design 3 FilterChip)
// ---------------------------------------------------------------------------
MdChip::MdChip(const QString& text, QWidget* parent) : QPushButton(text, parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFont(ThemeManager::uiFont(12, QFont::Medium));
    setFixedHeight(32);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

QSize MdChip::sizeHint() const {
    const QFontMetrics fm(font());
    return QSize(fm.horizontalAdvance(text()) + 28, 32);
}

void MdChip::enterEvent(QEnterEvent* event) {
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void MdChip::leaveEvent(QEvent* event) {
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void MdChip::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& pal = ThemeManager::instance().palette();

    QColor bg, fg, border;
    if (isChecked()) {
        bg = pal.secondaryContainer;
        fg = pal.onSecondaryContainer;
        border = Qt::transparent;
    } else {
        bg = m_hovered ? pal.surfaceContainerHigh : pal.surfaceContainerLow;
        fg = pal.onSurfaceVariant;
        border = pal.outlineVariant;
    }

    const QRectF r = rect().adjusted(1.0, 1.0, -1.0, -1.0);
    p.setBrush(bg);
    p.setPen(border == Qt::transparent ? Qt::NoPen : QPen(border, 1.0));
    p.drawRoundedRect(r, 10.0, 10.0);

    p.setPen(fg);
    p.setFont(font());
    p.drawText(r, Qt::AlignCenter, text());
}

// ---------------------------------------------------------------------------
// MdNavButton (Material Design 3 Navigation Rail Destination)
// ---------------------------------------------------------------------------
MdNavButton::MdNavButton(const QString& label, icons::Id iconId, QWidget* parent)
    : QPushButton(label, parent), m_icon(iconId) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFont(ThemeManager::uiFont(11, QFont::Medium));
    setFixedSize(76, 62);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

QSize MdNavButton::sizeHint() const {
    return QSize(76, 62);
}

void MdNavButton::enterEvent(QEnterEvent* event) {
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void MdNavButton::leaveEvent(QEvent* event) {
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void MdNavButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& pal = ThemeManager::instance().palette();

    const QRectF pillRect(10.0, 6.0, width() - 20.0, 32.0);
    if (isChecked()) {
        p.setBrush(pal.secondaryContainer);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(pillRect, 16.0, 16.0);
    } else if (m_hovered) {
        p.setBrush(pal.surfaceContainerHigh);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(pillRect, 16.0, 16.0);
    }

    const QColor iconColor = isChecked() ? pal.onSecondaryContainer : pal.onSurfaceVariant;
    icons::paint(p, m_icon, QRectF(pillRect.center().x() - 10.0, pillRect.center().y() - 10.0, 20.0, 20.0),
                 iconColor, isChecked() ? 2.0 : 1.75);

    p.setPen(isChecked() ? pal.onSurface : pal.onSurfaceVariant);
    QFont f = font();
    f.setWeight(isChecked() ? QFont::DemiBold : QFont::Normal);
    p.setFont(f);
    p.drawText(QRectF(0, 40.0, width(), 18.0), Qt::AlignCenter, text());
}

// ---------------------------------------------------------------------------
// VoiceOrbWidget (Monet Impressionist Live Audio Orb + 24-Band Waveform)
// ---------------------------------------------------------------------------
VoiceOrbWidget::VoiceOrbWidget(QWidget* parent) : QWidget(parent) {
    m_bars.fill(0.06f, 24);
    m_targetBars.fill(0.06f, 24);
    setMinimumHeight(196);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    m_timer.setInterval(16); // ~60 FPS smooth Monet animation
    connect(&m_timer, &QTimer::timeout, this, &VoiceOrbWidget::tick);
    m_timer.start();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

void VoiceOrbWidget::setState(State s) {
    m_state = s;
    if (s == State::Idle) {
        m_targetLevel = 0.0f;
        m_targetBars.fill(0.05f, m_targetBars.size());
    }
    update();
}

void VoiceOrbWidget::setSubtitle(const QString& text) {
    m_subtitle = text;
    update();
}

void VoiceOrbWidget::pushAudioLevel(float rms, const QVector<float>& bars) {
    m_targetLevel = qBound(0.0f, rms, 1.0f);
    if (bars.size() == m_targetBars.size()) {
        m_targetBars = bars;
    }
}

void VoiceOrbWidget::tick() {
    const double speed = (m_state == State::Speaking)
                             ? 0.085
                             : (m_state == State::Thinking ? 0.065 : (m_state == State::Listening ? 0.045 : 0.025));
    m_phase += speed;
    if (m_phase > 6283.18) m_phase -= 6283.18;

    const float smooth = (m_state == State::Speaking || m_state == State::Listening) ? 0.30f : 0.14f;
    m_smoothLevel += (m_targetLevel - m_smoothLevel) * smooth;
    for (int i = 0; i < m_bars.size(); ++i) {
        float target = m_targetBars[i];
        if (m_state == State::Thinking) {
            target = 0.14f + 0.18f * static_cast<float>(0.5 + 0.5 * std::sin(m_phase * 2.4 + i * 0.45));
        } else if (m_state == State::Idle) {
            target = 0.05f + 0.03f * static_cast<float>(0.5 + 0.5 * std::sin(m_phase + i * 0.35));
        } else if (m_state == State::Listening) {
            // Preserve live microphone spectrum bars with subtle breathing baseline
            const float floorBar = 0.07f + 0.03f * static_cast<float>(0.5 + 0.5 * std::sin(m_phase * 1.4 + i * 0.4));
            target = qMax(floorBar, target);
        }
        m_bars[i] += (target - m_bars[i]) * 0.25f;
    }
    update();
}

void VoiceOrbWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& pal = ThemeManager::instance().palette();

    const QPointF center(width() * 0.5, height() * 0.42);
    const qreal breath = std::sin(m_phase) * 3.0;
    const qreal energy = static_cast<qreal>(m_smoothLevel) * 26.0;
    const qreal baseR = 44.0 + breath + energy * 0.55;

    // Outer Monet impressionist watercolor halo
    QRadialGradient haloGrad(center, baseR * 2.15);
    QColor haloC = pal.orbHalo;
    haloC.setAlphaF(m_state == State::Speaking ? 0.30 : (m_state == State::Thinking ? 0.22 : 0.14));
    QColor midC = pal.orbMid;
    midC.setAlphaF(m_state == State::Speaking ? 0.18 : 0.09);
    haloGrad.setColorAt(0.0, haloC);
    haloGrad.setColorAt(0.55, midC);
    haloGrad.setColorAt(1.0, Qt::transparent);
    p.setPen(Qt::NoPen);
    p.setBrush(haloGrad);
    p.drawEllipse(center, baseR * 2.15, baseR * 2.15);

    // Subtle concentric ripple ring when thinking or speaking
    if (m_state != State::Idle) {
        const qreal ripplePhase = std::fmod(m_phase * 0.55, 1.0);
        const qreal rippleR = baseR + ripplePhase * 42.0;
        QColor ringC = pal.primary;
        ringC.setAlphaF((1.0 - ripplePhase) * 0.38);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ringC, 1.6));
        p.drawEllipse(center, rippleR, rippleR);
    }

    // Core Monet Fluid Orb (off-center specular radial gradient)
    const QPointF lightOff(std::cos(m_phase * 0.7) * 10.0 - 8.0, std::sin(m_phase * 0.7) * 8.0 - 10.0);
    QRadialGradient orbGrad(center + lightOff, baseR * 1.45);
    orbGrad.setColorAt(0.0, pal.orbMid.lighter(pal.dark ? 115 : 132));
    orbGrad.setColorAt(0.52, pal.orbCore);
    orbGrad.setColorAt(1.0, pal.orbHalo.darker(110));
    p.setPen(Qt::NoPen);
    p.setBrush(orbGrad);
    p.drawEllipse(center, baseR, baseR);

    // Live 24-bar symmetric waveform below orb
    const int count = m_bars.size();
    const qreal barW = 4.0;
    const qreal gap = 4.0;
    const qreal totalW = count * barW + (count - 1) * gap;
    const qreal startX = (width() - totalW) * 0.5;
    const qreal baseY = height() - 34.0;

    for (int i = 0; i < count; ++i) {
        const qreal h = qMax(4.0, static_cast<qreal>(m_bars[i]) * 30.0);
        QColor c = (i % 3 == 0) ? pal.orbCore : ((i % 3 == 1) ? pal.orbMid : pal.orbHalo);
        c.setAlphaF(m_state == State::Idle ? 0.45 : 0.90);
        p.setBrush(c);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(QRectF(startX + i * (barW + gap), baseY - h * 0.5, barW, h), 2.0, 2.0);
    }

    // Subtitle pill caption
    p.setPen(pal.onSurfaceVariant);
    p.setFont(ThemeManager::uiFont(12, QFont::Medium));
    p.drawText(QRectF(0, height() - 20.0, width(), 18.0), Qt::AlignCenter, m_subtitle);
}

} // namespace monetvoice
