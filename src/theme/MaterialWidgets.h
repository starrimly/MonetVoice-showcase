#pragma once

#include <QAbstractButton>
#include <QPushButton>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include "theme/MaterialIcons.h"

namespace monetvoice {

class MdButton : public QPushButton {
    Q_OBJECT
public:
    enum class Variant { Filled, Tonal, Outlined, Danger };

    explicit MdButton(const QString& text = {}, Variant variant = Variant::Filled,
                      icons::Id iconId = icons::Id::None, QWidget* parent = nullptr);

    void setVariant(Variant v);
    void setIconId(icons::Id id);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    Variant m_variant = Variant::Filled;
    icons::Id m_icon = icons::Id::None;
    bool m_hovered = false;
};

class MdChip : public QPushButton {
    Q_OBJECT
public:
    explicit MdChip(const QString& text, QWidget* parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    bool m_hovered = false;
};

class MdNavButton : public QPushButton {
    Q_OBJECT
public:
    explicit MdNavButton(const QString& label, icons::Id iconId, QWidget* parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    icons::Id m_icon = icons::Id::None;
    bool m_hovered = false;
};

class VoiceOrbWidget : public QWidget {
    Q_OBJECT
public:
    enum class State { Idle, Listening, Thinking, Speaking };

    explicit VoiceOrbWidget(QWidget* parent = nullptr);

    void setState(State s);
    State state() const { return m_state; }
    void setSubtitle(const QString& text);
    void pushAudioLevel(float rms, const QVector<float>& bars);

    QSize sizeHint() const override { return QSize(280, 210); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void tick();

    State m_state = State::Idle;
    QString m_subtitle = QStringLiteral("实时流式待命");
    QTimer m_timer;
    double m_phase = 0.0;
    float m_targetLevel = 0.0f;
    float m_smoothLevel = 0.0f;
    QVector<float> m_bars;
    QVector<float> m_targetBars;
};

} // namespace monetvoice
