#include "style.h"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QRegularExpression>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QStyleHints>
#include <algorithm>
#include <functional>

namespace theme {

bool systemPrefersDark()
{
    QPalette palette = QApplication::palette();
    QColor window = palette.color(QPalette::Window);
    return window.lightness() < 128;
}

QString accentColor(bool privateMode)
{
    return privateMode ? QStringLiteral("#7d5cd6") : QStringLiteral("#2f7be8");
}

namespace {

QString textureCacheDir()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath() + QStringLiteral("/webkit-browser");
    dir += QStringLiteral("/brushed-metal");
    if (!QDir().mkpath(dir)) {
        dir = QDir::tempPath() + QStringLiteral("/webkit-browser-brushed-metal");
        QDir().mkpath(dir);
    }
    return dir;
}

QString ensureTexture(const QString& name, const QSize& size, const std::function<void(QImage&)>& draw)
{
    const QString path = textureCacheDir() + QLatin1Char('/') + name;
    QFileInfo info(path);
    if (info.exists() && info.size() > 32)
        return path;
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    draw(image);
    image.save(path, "PNG");
    return path;
}

void paintBrushedMetal(QImage& image, bool dark, bool sidebar, bool privateMode)
{
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, false);

    // Vertical metal shading: bright top, darker rolled lower edge.
    QLinearGradient base(0, 0, 0, image.height());
    if (dark) {
        if (sidebar) {
            base.setColorAt(0.0, QColor(0x5e, 0x61, 0x67));
            base.setColorAt(0.25, QColor(0x4c, 0x4f, 0x54));
            base.setColorAt(0.65, QColor(0x3d, 0x40, 0x45));
            base.setColorAt(1.0, QColor(0x2c, 0x2e, 0x32));
        } else {
            base.setColorAt(0.0, QColor(0x88, 0x8b, 0x91));
            base.setColorAt(0.12, QColor(0x6a, 0x6d, 0x73));
            base.setColorAt(0.5, QColor(0x4c, 0x4f, 0x54));
            base.setColorAt(0.55, QColor(0x42, 0x45, 0x4a));
            base.setColorAt(1.0, QColor(0x2b, 0x2d, 0x31));
        }
    } else {
        if (sidebar) {
            base.setColorAt(0.0, QColor(0xf0, 0xf1, 0xf3));
            base.setColorAt(0.25, QColor(0xe2, 0xe4, 0xe7));
            base.setColorAt(0.65, QColor(0xd7, 0xd9, 0xdd));
            base.setColorAt(1.0, QColor(0xc7, 0xca, 0xcf));
        } else {
            base.setColorAt(0.0, QColor(0xfb, 0xfb, 0xfc));
            base.setColorAt(0.12, QColor(0xf0, 0xf1, 0xf3));
            base.setColorAt(0.5, QColor(0xdc, 0xdd, 0xe0));
            base.setColorAt(0.55, QColor(0xd2, 0xd4, 0xd8));
            base.setColorAt(1.0, QColor(0xb7, 0xba, 0xbf));
        }
    }
    painter.fillRect(image.rect(), base);

    // Fine horizontal grain. A deterministic generator keeps the cached texture stable.
    quint32 state = dark ? 0x9e3779b9u : 0x85ebca6bu;
    if (sidebar)
        state ^= 0x27d4eb2fu;
    if (privateMode)
        state ^= 0x165667b1u;
    auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return state;
    };

    const int streakCount = sidebar ? 7200 : 6000;
    const int maxLength = sidebar ? 480 : 620;
    const int width = image.width();
    const int height = image.height();
    for (int i = 0; i < streakCount; ++i) {
        const int y = static_cast<int>(next() % static_cast<quint32>(height));
        const int x = static_cast<int>(next() % static_cast<quint32>(width));
        const int length = 90 + static_cast<int>(next() % static_cast<quint32>(maxLength));
        const int alpha = 3 + static_cast<int>(next() % 9u);
        const bool light = (next() & 1u) != 0;
        QColor color = light ? QColor(255, 255, 255, dark ? alpha / 2 + 1 : alpha)
                             : QColor(0, 0, 0, alpha);
        painter.setPen(QPen(color, 1));
        painter.drawLine(x, y, std::min(width - 1, x + length), y);
    }
    for (int y = 0; y < height; y += 2) {
        const int alpha = 2 + static_cast<int>(next() % 7u);
        const bool light = (next() & 1u) != 0;
        QColor color = light ? QColor(255, 255, 255, dark ? alpha / 2 : alpha) : QColor(0, 0, 0, alpha);
        painter.setPen(QPen(color, 1));
        painter.drawLine(0, y, width, y);
    }

    // Soft glass sheen at the top and a darker band at the bottom.
    QLinearGradient sheen(0, 0, 0, height);
    if (dark) {
        sheen.setColorAt(0.0, QColor(255, 255, 255, sidebar ? 34 : 46));
        sheen.setColorAt(0.12, QColor(255, 255, 255, 0));
        sheen.setColorAt(0.78, QColor(0, 0, 0, 0));
        sheen.setColorAt(1.0, QColor(0, 0, 0, 96));
    } else {
        sheen.setColorAt(0.0, QColor(255, 255, 255, sidebar ? 120 : 155));
        sheen.setColorAt(0.10, QColor(255, 255, 255, 0));
        sheen.setColorAt(0.80, QColor(0, 0, 0, 0));
        sheen.setColorAt(1.0, QColor(0, 0, 0, 52));
    }
    painter.fillRect(image.rect(), sheen);
    painter.end();
}

void paintPinstripes(QImage& image, bool dark)
{
    QPainter painter(&image);
    const QColor colors[4] = {
        dark ? QColor(0x2e, 0x2f, 0x32) : QColor(255, 255, 255),
        dark ? QColor(0x2b, 0x2c, 0x2f) : QColor(0xf7, 0xf7, 0xf9),
        dark ? QColor(0x27, 0x28, 0x2b) : QColor(0xec, 0xec, 0xef),
        dark ? QColor(0x2b, 0x2c, 0x2f) : QColor(0xf7, 0xf7, 0xf9),
    };
    for (int y = 0; y < 4; ++y)
        painter.fillRect(0, y, image.width(), 1, colors[y]);
    painter.end();
}

void paintCheckmark(QImage& image)
{
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(QColor(255, 255, 255), 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    path.moveTo(3.0, 7.3);
    path.lineTo(5.8, 10.0);
    path.lineTo(11.0, 4.0);
    painter.drawPath(path);
    painter.end();
}

QString asCssUrl(const QString& path)
{
    QString normalized = path;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return QStringLiteral("url(\"%1\")").arg(normalized);
}

} // namespace

QString buildStyleSheet(bool dark, bool privateMode)
{
    const QString mode = QStringLiteral("%1-%2").arg(dark ? QStringLiteral("dark") : QStringLiteral("light"),
        privateMode ? QStringLiteral("private") : QStringLiteral("normal"));
    const QString metalUrl = asCssUrl(ensureTexture(QStringLiteral("chrome-%1.png").arg(mode), QSize(1024, 160),
        [&](QImage& image) { paintBrushedMetal(image, dark, false, privateMode); }));
    const QString sidebarUrl = asCssUrl(ensureTexture(QStringLiteral("sidebar-%1.png").arg(mode), QSize(512, 1024),
        [&](QImage& image) { paintBrushedMetal(image, dark, true, privateMode); }));
    const QString pinstripeUrl = asCssUrl(ensureTexture(QStringLiteral("pinstripe-%1.png").arg(dark ? QStringLiteral("dark") : QStringLiteral("light")), QSize(4, 4),
        [&](QImage& image) { paintPinstripes(image, dark); }));
    const QString checkmarkUrl = asCssUrl(ensureTexture(QStringLiteral("checkmark.png"), QSize(14, 14),
        [](QImage& image) { paintCheckmark(image); }));

    // Classic Aqua palette. Light is the Tiger-era brushed metal look; dark is the same
    // metal in graphite for dark mode.
    QString window, text, textMuted, border, fieldBorder, menuBg, disabled, hover, pressed, accent, chromeText, fieldText,
        tabTextMuted, chromeEdge, divider, chromeFallback, sidebarFallback, menuBorder, groupBorder, rowAlt;
    QString tabIdle, tabHover, tabSelected, tabBorder, tabSelectedBorder;
    QString toolButton, toolButtonHover, toolButtonPressed, buttonBorder;
    QString fieldGloss, addressBorder, pushButton, pushButtonHover, pushButtonPressed, pushButtonDefault,
        pushButtonDefaultHover, pushButtonDefaultPressed, pushButtonDisabled, defaultBorder;
    QString selectionGrad, accentGrad, menuHighlight, focusRing, headerBg, panelBg, scrollTrack, scrollHandle,
        scrollHandleBorder;

    if (dark) {
        window = "#1b1c1e";
        text = "#eceef0";
        textMuted = "#a7abb2";
        border = "#3c3f44";
        fieldBorder = "#565c64";
        menuBg = "#2b2d30";
        disabled = "#777b82";
        hover = "rgba(255,255,255,0.10)";
        pressed = "rgba(255,255,255,0.18)";
        chromeText = "#f1f2f5";
        fieldText = "#f2f3f5";
        tabTextMuted = "#c0c3c9";
        chromeEdge = "#0e0f11";
        divider = "rgba(0,0,0,0.55)";
        chromeFallback = "#4c4f54";
        sidebarFallback = "#414449";
        menuBorder = "#111214";
        groupBorder = "rgba(255,255,255,0.16)";
        rowAlt = "#202225";
        tabIdle = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.16), stop:0.48 rgba(255,255,255,0.06), stop:0.52 rgba(0,0,0,0.10), stop:1 rgba(0,0,0,0.28))";
        tabHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.28), stop:0.5 rgba(255,255,255,0.14), stop:1 rgba(255,255,255,0.06))";
        tabSelected = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7d8188, stop:0.45 #5c6067, stop:0.5 #44484e, stop:1 #313438)";
        tabBorder = "rgba(0,0,0,0.60)";
        tabSelectedBorder = "#0f1012";
        toolButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #74787f, stop:0.46 #50545a, stop:0.5 #3d4046, stop:1 #2c2e32)";
        toolButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7f8da1, stop:0.5 #4b5a70, stop:1 #344154)";
        toolButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #4a6b9c, stop:0.5 #355985, stop:1 #27466b)";
        buttonBorder = "#121316";
        fieldGloss = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #3a3d42, stop:0.5 #2e3034, stop:1 #25272a)";
        addressBorder = "#111214";
        pushButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #6c7077, stop:0.45 #4e5258, stop:0.5 #3d4045, stop:1 #2e3034)";
        pushButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7d8ea4, stop:0.5 #4e6078, stop:1 #36465a)";
        pushButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #3f66a0, stop:0.5 #2c5284, stop:1 #1f3d66)";
        pushButtonDefault = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #5ea2ff, stop:0.45 #3279e6, stop:0.5 #2466cf, stop:1 #184ea8)";
        pushButtonDefaultHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #79b4ff, stop:0.5 #4189f0, stop:1 #1d59bd)";
        pushButtonDefaultPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #2d6bc6, stop:0.5 #1f57b1, stop:1 #163f86)";
        pushButtonDisabled = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #3a3c40, stop:0.5 #313337, stop:1 #282a2d)";
        defaultBorder = "#123f88";
        selectionGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #5d9ef5, stop:0.5 #3478dc, stop:1 #2761bf)";
        accentGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #6fb0ff, stop:0.5 #3279e6, stop:1 #1d56b5)";
        menuHighlight = selectionGrad;
        focusRing = "#6ba8f8";
        headerBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #4a4d52, stop:0.5 #3c3f44, stop:1 #2e3135)";
        panelBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #303236, stop:1 #26282b)";
        scrollTrack = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #242629, stop:0.5 #2e3034, stop:1 #242629)";
        scrollHandle = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #7aa8e8, stop:0.5 #3d77cf, stop:1 #2859a6)";
        scrollHandleBorder = "#1a3f7a";
        accent = accentColor(privateMode);
    } else {
        window = "#f4f4f5";
        text = "#1c1d20";
        textMuted = "#5a6068";
        border = "#b6b9be";
        fieldBorder = "#7d838b";
        menuBg = "#f8f8f9";
        disabled = "#9a9da3";
        hover = "rgba(0,0,0,0.07)";
        pressed = "rgba(0,0,0,0.14)";
        chromeText = "#1f2328";
        fieldText = "#1b1d20";
        tabTextMuted = "#3b4047";
        chromeEdge = "#5f646b";
        divider = "rgba(40,44,50,0.28)";
        chromeFallback = "#d5d7da";
        sidebarFallback = "#dfe1e4";
        menuBorder = "#7d838b";
        groupBorder = "rgba(40,44,50,0.22)";
        rowAlt = "#eceef0";
        tabIdle = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.62), stop:0.46 rgba(255,255,255,0.30), stop:0.52 rgba(255,255,255,0.06), stop:1 rgba(0,0,0,0.10))";
        tabHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.86), stop:0.5 rgba(255,255,255,0.46), stop:1 rgba(255,255,255,0.20))";
        tabSelected = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.45 #f3f5f8, stop:0.5 #dde2e9, stop:1 #c7ced8)";
        tabBorder = "rgba(40,45,52,0.32)";
        tabSelectedBorder = "#767c84";
        toolButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.46 #f2f4f7, stop:0.5 #e0e5eb, stop:1 #c7ced7)";
        toolButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.46 #edf5ff, stop:0.5 #d3e6ff, stop:1 #afd0fb)";
        toolButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #9fc4f5, stop:0.5 #7eaee9, stop:1 #5f94d8)";
        buttonBorder = "#7e858e";
        fieldGloss = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.5 #f8f9fb, stop:1 #e6eaef)";
        addressBorder = "#747a83";
        pushButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.45 #f4f5f7, stop:0.5 #e3e7ec, stop:1 #ccd3dc)";
        pushButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.45 #edf5ff, stop:0.5 #d4e6ff, stop:1 #b4d2fa)";
        pushButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #aac9f0, stop:0.5 #8ab3e5, stop:1 #6f9cd6)";
        pushButtonDefault = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #86bcff, stop:0.45 #4d95f2, stop:0.5 #2f7de4, stop:1 #1f61c8)";
        pushButtonDefaultHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #9dccff, stop:0.45 #62a4f7, stop:0.5 #3c89eb, stop:1 #246bd3)";
        pushButtonDefaultPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #4a8de0, stop:0.5 #3276d6, stop:1 #2159b6)";
        pushButtonDisabled = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #f3f4f5, stop:0.5 #e8eaec, stop:1 #d9dcdf)";
        defaultBorder = "#205fbf";
        selectionGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #6fb0ff, stop:0.5 #3b86ee, stop:1 #2b6fd6)";
        accentGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7dbbff, stop:0.5 #3b88f0, stop:1 #2468cf)";
        menuHighlight = selectionGrad;
        focusRing = "#4a93f5";
        headerBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.5 #ecf0f5, stop:1 #d8dde4)";
        panelBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #f7f8f9, stop:1 #e3e6ea)";
        scrollTrack = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #f5f5f6, stop:0.5 #e8e9eb, stop:1 #f5f5f6)";
        scrollHandle = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #8fbdf5, stop:0.5 #4b8fe8, stop:1 #2f72d2)";
        scrollHandleBorder = "#2b62b0";
        accent = accentColor(privateMode);
    }

    QHash<QString, QString> tokens;
    tokens.insert(QStringLiteral("@window"), window);
    tokens.insert(QStringLiteral("@text"), text);
    tokens.insert(QStringLiteral("@textMuted"), textMuted);
    tokens.insert(QStringLiteral("@border"), border);
    tokens.insert(QStringLiteral("@fieldBorder"), fieldBorder);
    tokens.insert(QStringLiteral("@menuBg"), menuBg);
    tokens.insert(QStringLiteral("@disabled"), disabled);
    tokens.insert(QStringLiteral("@hover"), hover);
    tokens.insert(QStringLiteral("@pressed"), pressed);
    tokens.insert(QStringLiteral("@accent"), accent);
    tokens.insert(QStringLiteral("@chromeText"), chromeText);
    tokens.insert(QStringLiteral("@fieldText"), fieldText);
    tokens.insert(QStringLiteral("@tabTextMuted"), tabTextMuted);
    tokens.insert(QStringLiteral("@chromeEdge"), chromeEdge);
    tokens.insert(QStringLiteral("@divider"), divider);
    tokens.insert(QStringLiteral("@chromeFallback"), chromeFallback);
    tokens.insert(QStringLiteral("@sidebarFallback"), sidebarFallback);
    tokens.insert(QStringLiteral("@menuBorder"), menuBorder);
    tokens.insert(QStringLiteral("@groupBorder"), groupBorder);
    tokens.insert(QStringLiteral("@rowAlt"), rowAlt);
    tokens.insert(QStringLiteral("@tabIdle"), tabIdle);
    tokens.insert(QStringLiteral("@tabHover"), tabHover);
    tokens.insert(QStringLiteral("@tabSelected"), tabSelected);
    tokens.insert(QStringLiteral("@tabBorder"), tabBorder);
    tokens.insert(QStringLiteral("@tabSelectedBorder"), tabSelectedBorder);
    tokens.insert(QStringLiteral("@toolButton"), toolButton);
    tokens.insert(QStringLiteral("@toolButtonHover"), toolButtonHover);
    tokens.insert(QStringLiteral("@toolButtonPressed"), toolButtonPressed);
    tokens.insert(QStringLiteral("@buttonBorder"), buttonBorder);
    tokens.insert(QStringLiteral("@fieldGloss"), fieldGloss);
    tokens.insert(QStringLiteral("@addressBorder"), addressBorder);
    tokens.insert(QStringLiteral("@pushButton"), pushButton);
    tokens.insert(QStringLiteral("@pushButtonHover"), pushButtonHover);
    tokens.insert(QStringLiteral("@pushButtonPressed"), pushButtonPressed);
    tokens.insert(QStringLiteral("@pushButtonDefault"), pushButtonDefault);
    tokens.insert(QStringLiteral("@pushButtonDefaultHover"), pushButtonDefaultHover);
    tokens.insert(QStringLiteral("@pushButtonDefaultPressed"), pushButtonDefaultPressed);
    tokens.insert(QStringLiteral("@pushButtonDisabled"), pushButtonDisabled);
    tokens.insert(QStringLiteral("@defaultBorder"), defaultBorder);
    tokens.insert(QStringLiteral("@selectionGrad"), selectionGrad);
    tokens.insert(QStringLiteral("@accentGrad"), accentGrad);
    tokens.insert(QStringLiteral("@menuHighlight"), menuHighlight);
    tokens.insert(QStringLiteral("@focusRing"), focusRing);
    tokens.insert(QStringLiteral("@headerBg"), headerBg);
    tokens.insert(QStringLiteral("@panelBg"), panelBg);
    tokens.insert(QStringLiteral("@scrollTrack"), scrollTrack);
    tokens.insert(QStringLiteral("@scrollHandle"), scrollHandle);
    tokens.insert(QStringLiteral("@scrollHandleBorder"), scrollHandleBorder);
    tokens.insert(QStringLiteral("@metal"), metalUrl);
    tokens.insert(QStringLiteral("@sidebarMetal"), sidebarUrl);
    tokens.insert(QStringLiteral("@pinstripe"), pinstripeUrl);
    tokens.insert(QStringLiteral("@checkmark"), checkmarkUrl);

    const QString css = QStringLiteral(R"QSS(
* { font-family: "Lucida Grande", "SF Pro Text", "Helvetica Neue", "Segoe UI", "Cantarell", "Noto Sans", sans-serif; font-size: 13px; }
QMainWindow { background: @window; color: @text; }
QDialog { background-color: @window; background-image: @pinstripe; background-repeat: repeat; color: @text; }
QWidget { color: @text; }
QToolTip { background: @menuBg; color: @text; border: 1px solid @menuBorder; padding: 4px 7px; border-radius: 4px; }

/* ---- Brushed metal chrome (tab strip, toolbar, bookmarks bar, status bar) ---- */
#chrome { background-color: @chromeFallback; border-image: @metal 0 0 0 0 stretch stretch; }
#chrome, #chrome QLabel { color: @chromeText; }
#chrome QLineEdit { color: @fieldText; }
#tabBarRow { background: transparent; border: none; }
#tabBarRow QToolButton#tabNewButton { background: @toolButton; border: 1px solid @buttonBorder; border-radius: 7px; padding: 4px; color: @chromeText; }
#tabBarRow QToolButton#tabNewButton:hover { background: @toolButtonHover; }
#tabBarRow QToolButton#tabNewButton:pressed { background: @toolButtonPressed; }
QTabBar { background: transparent; }
QTabBar::tab { background: @tabIdle; color: @tabTextMuted; padding: 6px 6px 6px 10px; margin: 5px 2px 1px 2px; border: 1px solid @tabBorder; border-bottom: none; border-top-left-radius: 9px; border-top-right-radius: 9px; min-width: 150px; max-width: 230px; height: 22px; }
QTabBar::tab:selected { background: @tabSelected; color: @chromeText; border: 1px solid @tabSelectedBorder; border-bottom: none; }
QTabBar::tab:hover:!selected { background: @tabHover; }
QTabBar::tab QToolButton { background: transparent; border: none; border-radius: 5px; padding: 2px; }

#toolbar { background: transparent; border: none; border-bottom: 1px solid @divider; }
#toolbar QToolButton { background: @toolButton; border: 1px solid @buttonBorder; border-radius: 7px; padding: 5px; color: @chromeText; }
#toolbar QToolButton:hover { background: @toolButtonHover; }
#toolbar QToolButton:pressed { background: @toolButtonPressed; }
#toolbar QToolButton:checked { background: @toolButtonPressed; border-color: @buttonBorder; }
#toolbar QToolButton:disabled { background: transparent; border-color: transparent; }

#addressFrame { background: @fieldGloss; border: 1px solid @addressBorder; border-radius: 16px; }
#addressFrame[focused="true"] { border: 2px solid @focusRing; }
#addressEdit { background: transparent; border: none; padding: 5px 4px; color: @fieldText; selection-background-color: @accent; selection-color: white; font-size: 13px; }
#addressEdit:focus { border: none; outline: none; }
#addressIcon { background: transparent; }
#addressFrame QToolButton { background: transparent; border: none; border-radius: 6px; padding: 4px; }
#addressFrame QToolButton:hover { background: @hover; }
#addressFrame QToolButton:checked { background: @pressed; }

QProgressBar#progressBar { background: transparent; border: none; max-height: 3px; min-height: 3px; margin: 0; }
QProgressBar#progressBar::chunk { background: @accentGrad; border-radius: 1px; }

#findBar { background: transparent; border: none; border-bottom: 1px solid @divider; }
#findBar QLineEdit { background: @fieldGloss; border: 1px solid @fieldBorder; border-radius: 12px; padding: 4px 9px; color: @text; min-width: 200px; }
#findBar QLineEdit:focus { border: 1.5px solid @focusRing; }
#findBar QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 4px; }
#findBar QToolButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#findBar QLabel { color: @chromeText; }
#findCount { color: @chromeText; min-width: 70px; }

#bookmarksBar { background: transparent; border: none; border-top: 1px solid @divider; }
#bookmarksBar QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 3px 7px; color: @chromeText; }
#bookmarksBar QToolButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#bookmarksBar QToolButton:pressed { background: @toolButtonPressed; }

QStatusBar { background-color: @chromeFallback; border-image: @metal 0 0 0 0 stretch stretch; border-top: 1px solid @chromeEdge; color: @chromeText; min-height: 22px; }
QStatusBar::item { border: none; }
QStatusBar QLabel { color: @chromeText; padding: 0 6px; }
#statusLink { color: @chromeText; }

/* ---- Aqua menus ---- */
QMenuBar { background-color: @chromeFallback; border-image: @metal 0 0 0 0 stretch stretch; color: @chromeText; border-bottom: 1px solid @chromeEdge; padding: 1px 4px; }
QMenuBar::item { background: transparent; padding: 3px 9px; border-radius: 4px; }
QMenuBar::item:selected { background: @menuHighlight; color: white; }
QMenu { background: @menuBg; color: @text; border: 1px solid @menuBorder; border-radius: 5px; padding: 4px; }
QMenu::item { padding: 5px 24px 5px 14px; border-radius: 4px; }
QMenu::item:selected { background: @menuHighlight; color: white; }
QMenu::item:disabled { color: @disabled; }
QMenu::separator { height: 1px; background: @border; margin: 5px 8px; }

/* ---- Brushed metal sidebar ---- */
#sidebar { background-color: @sidebarFallback; border-image: @sidebarMetal 0 0 0 0 stretch stretch; border-right: 1px solid @chromeEdge; }
#sidebar QLabel { color: @chromeText; }
#sidebarTitle { font-weight: 700; font-size: 14px; padding: 4px 5px; color: @chromeText; }
#sidebar QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 5px 7px; color: @chromeText; }
#sidebar QToolButton:hover { background: @hover; }
#sidebar QToolButton:checked { background: @pressed; font-weight: 600; }
#sidebarSearch { background: @fieldGloss; border: 1px solid @fieldBorder; border-radius: 12px; padding: 4px 9px; color: @text; }
#sidebarSearch:focus { border: 1.5px solid @focusRing; }
QListWidget#sidebarList { background: transparent; border: none; outline: none; }
QListWidget#sidebarList::item { padding: 6px 5px; border-radius: 6px; color: @chromeText; }
QListWidget#sidebarList::item:hover { background: @hover; }
QListWidget#sidebarList::item:selected { background: @selectionGrad; color: white; }
#sidebarSegments QToolButton { background: transparent; border: 1px solid transparent; border-radius: 7px; padding: 4px 9px; color: @chromeText; }
#sidebarSegments QToolButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#sidebarSegments QToolButton:checked { background: @toolButtonPressed; border: 1px solid @buttonBorder; color: @chromeText; font-weight: 600; }

/* ---- Content area ---- */
QStackedWidget#contentStack { background: @window; }

/* ---- Generic Aqua controls (dialogs, preferences, managers) ---- */
QLineEdit, QSpinBox, QComboBox, QKeySequenceEdit { background: @fieldGloss; border: 1px solid @fieldBorder; border-radius: 6px; padding: 4px 8px; color: @text; selection-background-color: @accent; selection-color: white; }
QLineEdit:focus, QSpinBox:focus, QComboBox:focus, QKeySequenceEdit:focus { border: 1.5px solid @focusRing; }
QComboBox::drop-down { border: none; width: 20px; }
QComboBox QAbstractItemView { background: @menuBg; color: @text; border: 1px solid @menuBorder; selection-background-color: @accent; selection-color: white; outline: none; }
QPushButton { background: @pushButton; border: 1px solid @buttonBorder; border-radius: 10px; padding: 5px 16px; color: @text; min-height: 18px; font-weight: 500; }
QPushButton:hover { background: @pushButtonHover; }
QPushButton:pressed { background: @pushButtonPressed; }
QPushButton:default { background: @pushButtonDefault; border-color: @defaultBorder; color: white; }
QPushButton:default:hover { background: @pushButtonDefaultHover; }
QPushButton:default:pressed { background: @pushButtonDefaultPressed; }
QPushButton:disabled { color: @disabled; background: @pushButtonDisabled; border-color: @border; }
QToolButton { color: @text; }
QCheckBox, QRadioButton { spacing: 7px; color: @text; }
QCheckBox::indicator, QRadioButton::indicator { width: 15px; height: 15px; }
QCheckBox::indicator { border: 1px solid @fieldBorder; border-radius: 4px; background: @fieldGloss; }
QCheckBox::indicator:checked { background: @accentGrad; border-color: @accent; image: @checkmark; }
QRadioButton::indicator { border: 1px solid @fieldBorder; border-radius: 8px; background: @fieldGloss; }
QRadioButton::indicator:checked { background: @accentGrad; border-color: @accent; }
QGroupBox { border: 1px solid @groupBorder; border-radius: 7px; margin-top: 12px; padding-top: 10px; font-weight: 700; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }
QLabel#hint { color: @textMuted; }
QListWidget, QTreeWidget, QTableWidget, QPlainTextEdit, QTextEdit { background: @window; border: 1px solid @border; border-radius: 6px; color: @text; outline: none; alternate-background-color: @rowAlt; }
QListWidget::item, QTreeWidget::item, QTableWidget::item { padding: 4px 5px; }
QListWidget::item:selected, QTreeWidget::item:selected, QTableWidget::item:selected { background: @selectionGrad; color: white; }
QHeaderView::section { background: @headerBg; color: @text; border: none; border-bottom: 1px solid @border; border-right: 1px solid @border; padding: 4px 6px; font-weight: 600; }
QTableWidget { gridline-color: @border; }
QListWidget#prefCategories { border: 1px solid @border; border-radius: 0; background: @panelBg; padding: 6px; color: @text; }
QListWidget#prefCategories::item { padding: 7px 10px; border-radius: 6px; }
QListWidget#prefCategories::item:hover { background: @hover; }
QListWidget#prefCategories::item:selected { background: @selectionGrad; color: white; }
QScrollBar:vertical { background: @scrollTrack; width: 14px; margin: 2px; border-radius: 6px; }
QScrollBar::handle:vertical { background: @scrollHandle; border: 1px solid @scrollHandleBorder; border-radius: 5px; min-height: 28px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
QScrollBar:horizontal { background: @scrollTrack; height: 14px; margin: 2px; border-radius: 6px; }
QScrollBar::handle:horizontal { background: @scrollHandle; border: 1px solid @scrollHandleBorder; border-radius: 5px; min-width: 28px; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }
QSplitter::handle { background: @border; width: 1px; }
#popupFrame { background: @window; border: 1px solid @menuBorder; border-radius: 6px; }

/* ---- Non-modal page hang bar ---- */
#hangBar { background-color: @chromeFallback; border-image: @metal 0 0 0 0 stretch stretch; }
#hangBar QLabel { color: @chromeText; font-weight: 600; }
#hangBar QPushButton { border-radius: 9px; padding: 4px 12px; min-height: 18px; }
#hangBar QPushButton#hangReloadButton { background: @pushButtonDefault; border-color: @defaultBorder; color: white; }
#hangBar QPushButton#hangReloadButton:hover { background: @pushButtonDefaultHover; }
)QSS");

    // Replace @tokens in one pass so values (such as file URLs) are never scanned again.
    const QRegularExpression tokenPattern(QStringLiteral("@[A-Za-z]+"));
    QString result;
    result.reserve(css.size() + 2048);
    qsizetype last = 0;
    auto matches = tokenPattern.globalMatch(css);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const auto it = tokens.constFind(match.captured(0));
        if (it == tokens.constEnd())
            continue;
        result += css.mid(last, match.capturedStart() - last);
        result += it.value();
        last = match.capturedEnd();
    }
    result += css.mid(last);
    return result;
}

} // namespace theme
