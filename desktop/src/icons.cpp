#include "icons.h"

#include <QFont>
#include <QHash>
#include <QPainter>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <QPainterPath>
#include <QPolygonF>

namespace {

QPolygonF starPolygon(const QPointF& center, double outer, double inner)
{
    QPolygonF poly;
    for (int i = 0; i < 10; ++i) {
        double angle = -1.5707963 + i * 0.6283185;
        double radius = (i % 2 == 0) ? outer : inner;
        poly << QPointF(center.x() + radius * std::cos(angle), center.y() + radius * std::sin(angle));
    }
    return poly;
}

void drawGlyph(QPainter& p, IconKind kind, const QColor& color)
{
    // Everything is drawn in a 0..1 coordinate space.
    QPen pen(color, 0.085, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.setRenderHint(QPainter::Antialiasing, true);

    switch (kind) {
    case IconKind::Back: {
        QPainterPath path;
        path.moveTo(0.62, 0.18);
        path.lineTo(0.30, 0.50);
        path.lineTo(0.62, 0.82);
        p.drawPath(path);
        break;
    }
    case IconKind::Forward: {
        QPainterPath path;
        path.moveTo(0.38, 0.18);
        path.lineTo(0.70, 0.50);
        path.lineTo(0.38, 0.82);
        p.drawPath(path);
        break;
    }
    case IconKind::Reload: {
        QRectF rect(0.18, 0.18, 0.64, 0.64);
        QPainterPath path;
        path.arcMoveTo(rect, 55);
        path.arcTo(rect, 55, 285);
        p.drawPath(path);
        // Arrow head at the end of the arc (around 340 degrees).
        QPointF tip(0.82, 0.28);
        p.drawLine(tip, QPointF(0.84, 0.45));
        p.drawLine(tip, QPointF(0.67, 0.43));
        break;
    }
    case IconKind::Stop: {
        p.drawLine(QPointF(0.24, 0.24), QPointF(0.76, 0.76));
        p.drawLine(QPointF(0.76, 0.24), QPointF(0.24, 0.76));
        break;
    }
    case IconKind::Share: {
        QPainterPath box;
        box.moveTo(0.32, 0.42);
        box.lineTo(0.18, 0.42);
        box.lineTo(0.18, 0.84);
        box.lineTo(0.82, 0.84);
        box.lineTo(0.82, 0.42);
        box.lineTo(0.68, 0.42);
        p.drawPath(box);
        p.drawLine(QPointF(0.50, 0.62), QPointF(0.50, 0.14));
        QPainterPath head;
        head.moveTo(0.34, 0.30);
        head.lineTo(0.50, 0.14);
        head.lineTo(0.66, 0.30);
        p.drawPath(head);
        break;
    }
    case IconKind::Plus: {
        p.drawLine(QPointF(0.5, 0.2), QPointF(0.5, 0.8));
        p.drawLine(QPointF(0.2, 0.5), QPointF(0.8, 0.5));
        break;
    }
    case IconKind::Sidebar: {
        QPainterPath rect;
        rect.addRoundedRect(QRectF(0.14, 0.2, 0.72, 0.6), 0.1, 0.1);
        p.drawPath(rect);
        p.drawLine(QPointF(0.38, 0.2), QPointF(0.38, 0.8));
        p.fillRect(QRectF(0.17, 0.23, 0.19, 0.54), color);
        break;
    }
    case IconKind::Lock: {
        p.setBrush(color);
        p.drawRoundedRect(QRectF(0.24, 0.46, 0.52, 0.38), 0.07, 0.07);
        p.setBrush(Qt::NoBrush);
        QPainterPath shackle;
        shackle.moveTo(0.34, 0.46);
        shackle.lineTo(0.34, 0.34);
        shackle.arcTo(QRectF(0.34, 0.16, 0.32, 0.32), 180, -180);
        shackle.lineTo(0.66, 0.46);
        p.drawPath(shackle);
        break;
    }
    case IconKind::Warning: {
        QPainterPath tri;
        tri.moveTo(0.5, 0.14);
        tri.lineTo(0.88, 0.82);
        tri.lineTo(0.12, 0.82);
        tri.closeSubpath();
        p.drawPath(tri);
        p.drawLine(QPointF(0.5, 0.36), QPointF(0.5, 0.58));
        p.setBrush(color);
        p.drawEllipse(QPointF(0.5, 0.7), 0.045, 0.045);
        break;
    }
    case IconKind::Reader: {
        QPainterPath rect;
        rect.addRoundedRect(QRectF(0.16, 0.2, 0.68, 0.6), 0.09, 0.09);
        p.drawPath(rect);
        p.drawLine(QPointF(0.3, 0.38), QPointF(0.7, 0.38));
        p.drawLine(QPointF(0.3, 0.5), QPointF(0.7, 0.5));
        p.drawLine(QPointF(0.3, 0.62), QPointF(0.56, 0.62));
        break;
    }
    case IconKind::Close: {
        p.drawLine(QPointF(0.26, 0.26), QPointF(0.74, 0.74));
        p.drawLine(QPointF(0.74, 0.26), QPointF(0.26, 0.74));
        break;
    }
    case IconKind::Search: {
        p.drawEllipse(QPointF(0.44, 0.44), 0.24, 0.24);
        p.drawLine(QPointF(0.62, 0.62), QPointF(0.84, 0.84));
        break;
    }
    case IconKind::Download: {
        p.drawLine(QPointF(0.5, 0.16), QPointF(0.5, 0.64));
        QPainterPath head;
        head.moveTo(0.32, 0.46);
        head.lineTo(0.5, 0.64);
        head.lineTo(0.68, 0.46);
        p.drawPath(head);
        p.drawLine(QPointF(0.18, 0.82), QPointF(0.82, 0.82));
        break;
    }
    case IconKind::Puzzle: {
        QPainterPath path;
        path.addRoundedRect(QRectF(0.16, 0.24, 0.68, 0.6), 0.1, 0.1);
        p.drawPath(path);
        p.setBrush(color);
        p.drawEllipse(QPointF(0.5, 0.24), 0.11, 0.11);
        p.drawEllipse(QPointF(0.84, 0.54), 0.11, 0.11);
        break;
    }
    case IconKind::Shield: {
        QPainterPath shield;
        shield.moveTo(0.5, 0.10);
        shield.lineTo(0.84, 0.22);
        shield.lineTo(0.84, 0.50);
        shield.cubicTo(0.84, 0.70, 0.68, 0.84, 0.50, 0.90);
        shield.cubicTo(0.32, 0.84, 0.16, 0.70, 0.16, 0.50);
        shield.lineTo(0.16, 0.22);
        shield.closeSubpath();
        p.drawPath(shield);
        QPainterPath check;
        check.moveTo(0.33, 0.50);
        check.lineTo(0.45, 0.63);
        check.lineTo(0.68, 0.37);
        p.drawPath(check);
        break;
    }
    case IconKind::Home: {
        QPainterPath roof;
        roof.moveTo(0.12, 0.5);
        roof.lineTo(0.5, 0.16);
        roof.lineTo(0.88, 0.5);
        p.drawPath(roof);
        QPainterPath body;
        body.moveTo(0.24, 0.46);
        body.lineTo(0.24, 0.84);
        body.lineTo(0.76, 0.84);
        body.lineTo(0.76, 0.46);
        p.drawPath(body);
        break;
    }
    case IconKind::Book: {
        QPainterPath left;
        left.moveTo(0.5, 0.28);
        left.cubicTo(0.38, 0.2, 0.24, 0.2, 0.14, 0.24);
        left.lineTo(0.14, 0.76);
        left.cubicTo(0.24, 0.72, 0.38, 0.72, 0.5, 0.8);
        p.drawPath(left);
        QPainterPath right;
        right.moveTo(0.5, 0.28);
        right.cubicTo(0.62, 0.2, 0.76, 0.2, 0.86, 0.24);
        right.lineTo(0.86, 0.76);
        right.cubicTo(0.76, 0.72, 0.62, 0.72, 0.5, 0.8);
        p.drawPath(right);
        break;
    }
    case IconKind::Clock: {
        p.drawEllipse(QPointF(0.5, 0.5), 0.34, 0.34);
        p.drawLine(QPointF(0.5, 0.5), QPointF(0.5, 0.3));
        p.drawLine(QPointF(0.5, 0.5), QPointF(0.64, 0.6));
        break;
    }
    case IconKind::Folder: {
        QPainterPath path;
        path.moveTo(0.12, 0.3);
        path.lineTo(0.4, 0.3);
        path.lineTo(0.5, 0.4);
        path.lineTo(0.88, 0.4);
        path.lineTo(0.88, 0.78);
        path.lineTo(0.12, 0.78);
        path.closeSubpath();
        p.drawPath(path);
        break;
    }
    case IconKind::Trash: {
        p.drawLine(QPointF(0.16, 0.28), QPointF(0.84, 0.28));
        p.drawLine(QPointF(0.38, 0.28), QPointF(0.38, 0.18));
        p.drawLine(QPointF(0.38, 0.18), QPointF(0.62, 0.18));
        p.drawLine(QPointF(0.62, 0.18), QPointF(0.62, 0.28));
        QPainterPath bin;
        bin.moveTo(0.24, 0.28);
        bin.lineTo(0.3, 0.84);
        bin.lineTo(0.7, 0.84);
        bin.lineTo(0.76, 0.28);
        p.drawPath(bin);
        p.drawLine(QPointF(0.42, 0.42), QPointF(0.44, 0.7));
        p.drawLine(QPointF(0.58, 0.42), QPointF(0.56, 0.7));
        break;
    }
    case IconKind::More: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QPointF(0.24, 0.5), 0.08, 0.08);
        p.drawEllipse(QPointF(0.5, 0.5), 0.08, 0.08);
        p.drawEllipse(QPointF(0.76, 0.5), 0.08, 0.08);
        break;
    }
    case IconKind::Star: {
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawPolygon(starPolygon(QPointF(0.5, 0.52), 0.38, 0.16));
        break;
    }
    case IconKind::Private: {
        // Hat and glasses: private browsing.
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        QPainterPath hat;
        hat.moveTo(0.34, 0.44);
        hat.cubicTo(0.36, 0.2, 0.64, 0.2, 0.66, 0.44);
        hat.closeSubpath();
        p.drawPath(hat);
        p.setBrush(Qt::NoBrush);
        QPen pen2(color, 0.075, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen2);
        p.drawLine(QPointF(0.16, 0.46), QPointF(0.84, 0.46));
        p.drawEllipse(QPointF(0.38, 0.62), 0.13, 0.11);
        p.drawEllipse(QPointF(0.62, 0.62), 0.13, 0.11);
        break;
    }
    case IconKind::Settings: {
        p.drawEllipse(QPointF(0.5, 0.5), 0.14, 0.14);
        p.drawEllipse(QPointF(0.5, 0.5), 0.32, 0.32);
        for (int i = 0; i < 8; ++i) {
            double a = i * 0.785398;
            p.drawLine(QPointF(0.5 + 0.32 * std::cos(a), 0.5 + 0.32 * std::sin(a)),
                QPointF(0.5 + 0.42 * std::cos(a), 0.5 + 0.42 * std::sin(a)));
        }
        break;
    }
    }
}

} // namespace

QPixmap iconPixmap(IconKind kind, int size, const QColor& color)
{
    const int scale = 2;
    QPixmap pixmap(size * scale, size * scale);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.scale(static_cast<double>(size * scale), static_cast<double>(size * scale));
    drawGlyph(painter, kind, color);
    painter.end();
    pixmap.setDevicePixelRatio(scale);
    return pixmap;
}

QIcon makeIcon(IconKind kind, const QColor& color, int size)
{
    return QIcon(iconPixmap(kind, size, color));
}

QPixmap letterTile(const QString& text, const QString& url, int size)
{
    const int scale = 2;
    QPixmap pixmap(size * scale, size * scale);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(scale, scale);
    // Stable hue from the URL host so every site keeps its tile colour.
    uint hash = 2166136261u;
    for (QChar ch : url) {
        hash ^= ch.unicode();
        hash *= 16777619u;
    }
    QColor base = QColor::fromHsv(static_cast<int>(hash % 360), 150, 200);
    painter.setPen(Qt::NoPen);
    painter.setBrush(base);
    painter.drawRoundedRect(QRectF(0.5, 0.5, size - 1.0, size - 1.0), size * 0.24, size * 0.24);
    QString letter = text.trimmed().left(1).toUpper();
    if (letter.isEmpty())
        letter = "?";
    QFont font;
    font.setPixelSize(std::max(8, static_cast<int>(size * 0.56)));
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.drawText(QRectF(0, 0, size, size), Qt::AlignCenter, letter);
    painter.end();
    pixmap.setDevicePixelRatio(scale);
    return pixmap;
}

QPixmap faviconPixmap(const QString& path, const QString& title, const QString& url, int size)
{
    if (!path.isEmpty()) {
        QPixmap loaded(path);
        if (!loaded.isNull())
            return loaded.scaled(size * 2, size * 2, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QString label = title;
    if (label.trimmed().isEmpty()) {
        QString host = QUrl(url).host();
        label = host.startsWith("www.") ? host.mid(4) : host;
    }
    if (label.isEmpty())
        label = "?";
    return letterTile(label, url, size);
}
