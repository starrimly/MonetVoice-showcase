#pragma once

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QRectF>

namespace monetvoice {
namespace icons {

enum class Id {
    None,
    Waveform,
    Chat,
    Tune,
    Play,
    Stop,
    Send,
    Sun,
    Moon,
    Palette,
    Bolt,
    Save,
    Folder,
    Refresh,
    Sparkles,
    Cat,
    Shield,
    Key,
    Mic,
    Settings,
    Book,
    Database,
    Trash
};

inline QPainterPath pathFor(Id id) {
    QPainterPath p;
    switch (id) {
    case Id::None:
        break;
    case Id::Waveform:
        p.moveTo(4.0, 10.0); p.lineTo(4.0, 14.0);
        p.moveTo(8.0, 6.5);  p.lineTo(8.0, 17.5);
        p.moveTo(12.0, 3.8); p.lineTo(12.0, 20.2);
        p.moveTo(16.0, 7.2); p.lineTo(16.0, 16.8);
        p.moveTo(20.0, 10.0); p.lineTo(20.0, 14.0);
        break;
    case Id::Chat:
        p.addRoundedRect(QRectF(3.5, 4.2, 17.0, 12.6), 3.2, 3.2);
        p.moveTo(8.0, 16.8); p.lineTo(6.0, 20.4); p.lineTo(11.6, 16.8);
        p.moveTo(7.8, 9.2);  p.lineTo(16.2, 9.2);
        p.moveTo(7.8, 12.6); p.lineTo(13.6, 12.6);
        break;
    case Id::Tune:
        p.moveTo(4.0, 7.0);  p.lineTo(20.0, 7.0);
        p.moveTo(4.0, 12.0); p.lineTo(20.0, 12.0);
        p.moveTo(4.0, 17.0); p.lineTo(20.0, 17.0);
        p.addEllipse(QPointF(9.0, 7.0), 2.1, 2.1);
        p.addEllipse(QPointF(15.5, 12.0), 2.1, 2.1);
        p.addEllipse(QPointF(10.5, 17.0), 2.1, 2.1);
        break;
    case Id::Play:
        p.moveTo(7.5, 5.2);
        p.lineTo(18.5, 12.0);
        p.lineTo(7.5, 18.8);
        p.closeSubpath();
        break;
    case Id::Stop:
        p.addRoundedRect(QRectF(6.2, 6.2, 11.6, 11.6), 2.4, 2.4);
        break;
    case Id::Send:
        p.moveTo(4.2, 11.2);
        p.lineTo(19.6, 4.6);
        p.lineTo(14.8, 19.6);
        p.lineTo(11.2, 13.0);
        p.closeSubpath();
        p.moveTo(11.2, 13.0);
        p.lineTo(19.2, 5.0);
        break;
    case Id::Sun:
        p.addEllipse(QPointF(12.0, 12.0), 4.0, 4.0);
        p.moveTo(12.0, 3.2); p.lineTo(12.0, 5.4);
        p.moveTo(12.0, 18.6); p.lineTo(12.0, 20.8);
        p.moveTo(3.2, 12.0); p.lineTo(5.4, 12.0);
        p.moveTo(18.6, 12.0); p.lineTo(20.8, 12.0);
        p.moveTo(5.8, 5.8); p.lineTo(7.3, 7.3);
        p.moveTo(16.7, 16.7); p.lineTo(18.2, 18.2);
        p.moveTo(18.2, 5.8); p.lineTo(16.7, 7.3);
        p.moveTo(7.3, 16.7); p.lineTo(5.8, 18.2);
        break;
    case Id::Moon:
        p.moveTo(18.6, 14.4);
        p.cubicTo(17.2, 17.8, 13.6, 20.0, 9.8, 19.4);
        p.cubicTo(5.6, 18.8, 3.0, 14.8, 3.8, 10.6);
        p.cubicTo(4.4, 7.2, 7.2, 4.6, 10.6, 4.2);
        p.cubicTo(8.8, 7.2, 9.4, 11.2, 12.0, 13.4);
        p.cubicTo(14.0, 15.0, 16.4, 15.2, 18.6, 14.4);
        break;
    case Id::Palette:
        p.addEllipse(QPointF(12.0, 12.0), 8.2, 8.2);
        p.addEllipse(QPointF(8.8, 9.4), 1.1, 1.1);
        p.addEllipse(QPointF(12.2, 7.8), 1.1, 1.1);
        p.addEllipse(QPointF(15.4, 9.8), 1.1, 1.1);
        p.addEllipse(QPointF(15.2, 14.2), 1.4, 1.4);
        break;
    case Id::Bolt:
        p.moveTo(13.2, 3.4);
        p.lineTo(6.2, 13.2);
        p.lineTo(11.6, 13.2);
        p.lineTo(10.6, 20.6);
        p.lineTo(17.8, 10.8);
        p.lineTo(12.4, 10.8);
        p.closeSubpath();
        break;
    case Id::Save:
        p.addRoundedRect(QRectF(4.4, 4.4, 15.2, 15.2), 2.4, 2.4);
        p.addRect(QRectF(7.6, 4.4, 8.0, 5.2));
        p.addRoundedRect(QRectF(7.6, 13.0, 8.8, 6.6), 1.2, 1.2);
        break;
    case Id::Folder:
        p.moveTo(3.8, 7.2);
        p.lineTo(9.4, 7.2);
        p.lineTo(11.2, 9.2);
        p.lineTo(20.2, 9.2);
        p.lineTo(20.2, 18.4);
        p.lineTo(3.8, 18.4);
        p.closeSubpath();
        break;
    case Id::Refresh:
        p.arcMoveTo(QRectF(5.0, 5.0, 14.0, 14.0), 40.0);
        p.arcTo(QRectF(5.0, 5.0, 14.0, 14.0), 40.0, 290.0);
        p.moveTo(16.2, 5.2); p.lineTo(18.8, 7.8); p.lineTo(15.2, 8.6);
        break;
    case Id::Sparkles:
        p.moveTo(12.0, 3.6); p.quadTo(12.6, 11.4, 20.4, 12.0);
        p.quadTo(12.6, 12.6, 12.0, 20.4);
        p.quadTo(11.4, 12.6, 3.6, 12.0);
        p.quadTo(11.4, 11.4, 12.0, 3.6);
        break;
    case Id::Cat:
        // Cute minimalist cat face silhouette with rounded ears, eyes, and 'w' smile
        p.moveTo(5.2, 10.6);
        p.lineTo(5.6, 5.2);
        p.lineTo(9.4, 7.8);
        p.quadTo(12.0, 7.1, 14.6, 7.8);
        p.lineTo(18.4, 5.2);
        p.lineTo(18.8, 10.6);
        p.cubicTo(20.0, 14.4, 17.6, 19.2, 12.0, 19.2);
        p.cubicTo(6.4, 19.2, 4.0, 14.4, 5.2, 10.6);
        p.addEllipse(QPointF(9.3, 12.6), 0.9, 0.9);
        p.addEllipse(QPointF(14.7, 12.6), 0.9, 0.9);
        p.moveTo(10.2, 15.2);
        p.quadTo(11.1, 16.4, 12.0, 15.1);
        p.quadTo(12.9, 16.4, 13.8, 15.2);
        break;
    case Id::Shield:
        p.moveTo(12.0, 3.4);
        p.lineTo(19.0, 6.2);
        p.lineTo(19.0, 11.6);
        p.cubicTo(19.0, 16.2, 15.8, 19.4, 12.0, 20.8);
        p.cubicTo(8.2, 19.4, 5.0, 16.2, 5.0, 11.6);
        p.lineTo(5.0, 6.2);
        p.closeSubpath();
        p.moveTo(9.2, 12.2);
        p.lineTo(11.2, 14.2);
        p.lineTo(15.2, 10.0);
        break;
    case Id::Key:
        p.addEllipse(QPointF(8.5, 12.0), 3.6, 3.6);
        p.moveTo(12.1, 12.0);
        p.lineTo(20.0, 12.0);
        p.moveTo(16.8, 12.0);
        p.lineTo(16.8, 15.2);
        p.moveTo(19.6, 12.0);
        p.lineTo(19.6, 14.6);
        break;
    case Id::Mic:
        p.addRoundedRect(QRectF(9.0, 3.6, 6.0, 10.2), 3.0, 3.0);
        p.arcMoveTo(QRectF(6.2, 7.6, 11.6, 9.6), 180.0);
        p.arcTo(QRectF(6.2, 7.6, 11.6, 9.6), 180.0, 180.0);
        p.moveTo(12.0, 17.2); p.lineTo(12.0, 20.6);
        p.moveTo(8.8, 20.6);  p.lineTo(15.2, 20.6);
        break;
    case Id::Settings:
        p.addEllipse(QPointF(12.0, 12.0), 3.1, 3.1);
        p.addEllipse(QPointF(12.0, 12.0), 7.2, 7.2);
        p.moveTo(12.0, 3.0);  p.lineTo(12.0, 4.8);
        p.moveTo(12.0, 19.2); p.lineTo(12.0, 21.0);
        p.moveTo(3.0, 12.0);  p.lineTo(4.8, 12.0);
        p.moveTo(19.2, 12.0); p.lineTo(21.0, 12.0);
        break;
    case Id::Book:
        p.addRoundedRect(QRectF(4.4, 3.6, 15.2, 16.8), 2.0, 2.0);
        p.moveTo(8.6, 3.6); p.lineTo(8.6, 20.4);
        p.moveTo(11.4, 8.6); p.lineTo(16.4, 8.6);
        p.moveTo(11.4, 12.2); p.lineTo(15.4, 12.2);
        break;
    case Id::Database:
        p.addEllipse(QRectF(5.0, 3.8, 14.0, 4.4));
        p.moveTo(5.0, 6.0);  p.lineTo(5.0, 18.0);
        p.moveTo(19.0, 6.0); p.lineTo(19.0, 18.0);
        p.arcMoveTo(QRectF(5.0, 9.8, 14.0, 4.4), 180.0);
        p.arcTo(QRectF(5.0, 9.8, 14.0, 4.4), 180.0, 180.0);
        p.arcMoveTo(QRectF(5.0, 15.8, 14.0, 4.4), 180.0);
        p.arcTo(QRectF(5.0, 15.8, 14.0, 4.4), 180.0, 180.0);
        break;
    case Id::Trash:
        p.moveTo(4.2, 6.6); p.lineTo(19.8, 6.6);
        p.moveTo(9.2, 6.6); p.lineTo(9.8, 4.2); p.lineTo(14.2, 4.2); p.lineTo(14.8, 6.6);
        p.moveTo(6.6, 6.6); p.lineTo(7.6, 19.6); p.lineTo(16.4, 19.6); p.lineTo(17.4, 6.6);
        p.moveTo(10.2, 10.2); p.lineTo(10.2, 16.2);
        p.moveTo(13.8, 10.2); p.lineTo(13.8, 16.2);
        break;
    }
    return p;
}

inline void paint(QPainter& painter, Id id, const QRectF& rect, const QColor& color, qreal strokeWidth = 1.8) {
    if (id == Id::None) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal s = qMin(rect.width(), rect.height()) / 24.0;
    painter.translate(rect.center().x() - 12.0 * s, rect.center().y() - 12.0 * s);
    painter.scale(s, s);
    QPen pen(color, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(pathFor(id));
    painter.restore();
}

inline QIcon icon(Id id, const QColor& color, int size = 20) {
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter painter(&pm);
    paint(painter, id, QRectF(0, 0, size, size), color, 1.85);
    return QIcon(pm);
}

} // namespace icons
} // namespace monetvoice
