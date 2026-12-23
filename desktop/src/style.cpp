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

    const int width = image.width();
    const int height = image.height();

    // Old-Safari (Panther/Tiger) anodized aluminium: a fairly even, neutral silver-grey with
    // a gentle light-to-dark roll, not a high-contrast glossy split. The metal is darker in
    // the toolbar than in the sidebar, and dark mode is the same finish in graphite.
    QLinearGradient base(0, 0, 0, height);
    if (dark) {
        if (sidebar) {
            base.setColorAt(0.0, QColor(0x57, 0x59, 0x5c));
            base.setColorAt(0.5, QColor(0x49, 0x4b, 0x4e));
            base.setColorAt(1.0, QColor(0x3b, 0x3d, 0x3f));
        } else {
            base.setColorAt(0.0, QColor(0x5e, 0x60, 0x63));
            base.setColorAt(0.35, QColor(0x53, 0x55, 0x58));
            base.setColorAt(0.8, QColor(0x49, 0x4b, 0x4e));
            base.setColorAt(1.0, QColor(0x3e, 0x40, 0x42));
        }
    } else if (sidebar) {
        base.setColorAt(0.0, QColor(0xf0, 0xf1, 0xf0));
        base.setColorAt(0.45, QColor(0xe8, 0xe9, 0xe8));
        base.setColorAt(1.0, QColor(0xdf, 0xe0, 0xdf));
    } else {
        base.setColorAt(0.0, QColor(0xdd, 0xde, 0xdd));
        base.setColorAt(0.42, QColor(0xd6, 0xd7, 0xd6));
        base.setColorAt(0.85, QColor(0xce, 0xcf, 0xce));
        base.setColorAt(1.0, QColor(0xc7, 0xc8, 0xc7));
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

    // Every row gets a faint line, then short streaks add the brushed variation.
    for (int y = 0; y < height; ++y) {
        const int delta = static_cast<int>(next() % 5u) - 2;
        QColor line = delta >= 0
            ? QColor(255, 255, 255, dark ? 6 + delta : 8 + delta * 2)
            : QColor(0, 0, 0, dark ? -delta * 2 : (-delta) * 4);
        painter.setPen(QPen(line, 1));
        painter.drawLine(0, y, width, y);
    }
    const int streakCount = sidebar ? 1800 : 2600;
    const int maxLength = sidebar ? 260 : 420;
    for (int i = 0; i < streakCount; ++i) {
        const int y = static_cast<int>(next() % static_cast<quint32>(height));
        const int x = static_cast<int>(next() % static_cast<quint32>(width));
        const int length = 40 + static_cast<int>(next() % static_cast<quint32>(maxLength));
        const bool light = (next() & 1u) != 0;
        QColor color = light ? QColor(255, 255, 255, dark ? 3 : 4) : QColor(0, 0, 0, dark ? 4 : 5);
        painter.setPen(QPen(color, 1));
        painter.drawLine(x, y, std::min(width - 1, x + length), y);
    }

    // Subtle top highlight and bottom edge shadow; no bright glass sheen.
    QLinearGradient roll(0, 0, 0, height);
    if (dark) {
        roll.setColorAt(0.0, QColor(255, 255, 255, 20));
        roll.setColorAt(0.06, QColor(255, 255, 255, 0));
        roll.setColorAt(0.88, QColor(0, 0, 0, 0));
        roll.setColorAt(1.0, QColor(0, 0, 0, 56));
    } else {
        roll.setColorAt(0.0, QColor(255, 255, 255, 42));
        roll.setColorAt(0.05, QColor(255, 255, 255, 0));
        roll.setColorAt(0.90, QColor(0, 0, 0, 0));
        roll.setColorAt(1.0, QColor(0, 0, 0, 26));
    }
    painter.fillRect(image.rect(), roll);
    painter.setPen(QPen(dark ? QColor(0, 0, 0, 90) : QColor(0, 0, 0, 58), 1));
    painter.drawLine(0, height - 1, width, height - 1);
    painter.end();
}

void paintPinstripes(QImage& image, bool dark)
{
    QPainter painter(&image);
    const QColor colors[4] = {
        dark ? QColor(0x2e, 0x2f, 0x32) : QColor(255, 255, 255),
        dark ? QColor(0x2b, 0x2c, 0x2f) : QColor(0xf9, 0xf9, 0xf9),
        dark ? QColor(0x27, 0x28, 0x2b) : QColor(0xf2, 0xf2, 0xf2),
        dark ? QColor(0x2b, 0x2c, 0x2f) : QColor(0xf9, 0xf9, 0xf9),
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
        window = "#242527";
        text = "#eceef0";
        textMuted = "#a9acb0";
        border = "#45484c";
        fieldBorder = "#5e6267";
        menuBg = "#303235";
        disabled = "#7c8085";
        hover = "rgba(255,255,255,0.10)";
        pressed = "rgba(255,255,255,0.18)";
        chromeText = "#f1f2f5";
        fieldText = "#f2f3f5";
        tabTextMuted = "#c0c3c9";
        chromeEdge = "#17181a";
        divider = "rgba(0,0,0,0.50)";
        chromeFallback = "#4c4e51";
        sidebarFallback = "#45474a";
        menuBorder = "#161719";
        groupBorder = "rgba(255,255,255,0.15)";
        rowAlt = "#2b2d30";
        tabIdle = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.16), stop:0.48 rgba(255,255,255,0.06), stop:0.52 rgba(0,0,0,0.10), stop:1 rgba(0,0,0,0.28))";
        tabHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.28), stop:0.5 rgba(255,255,255,0.14), stop:1 rgba(255,255,255,0.06))";
        tabSelected = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #6f7276, stop:0.45 #56595d, stop:0.5 #43464a, stop:1 #36383b)";
        tabBorder = "rgba(0,0,0,0.60)";
        tabSelectedBorder = "#1a1b1d";
        toolButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #83868b, stop:0.46 #66696d, stop:0.5 #505357, stop:1 #404346)";
        toolButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #8794a6, stop:0.5 #526178, stop:1 #3a4758)";
        toolButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #4a6b9c, stop:0.5 #355985, stop:1 #27466b)";
        buttonBorder = "#1a1b1e";
        fieldGloss = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #3d3f42, stop:0.5 #323437, stop:1 #282a2c)";
        addressBorder = "#17181a";
        pushButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7d8085, stop:0.45 #5f6266, stop:0.5 #4d5054, stop:1 #3e4144)";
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
        window = "#ebebeb";
        text = "#1c1c1e";
        textMuted = "#5c5d5f";
        border = "#a6a6a6";
        fieldBorder = "#7f7f7f";
        menuBg = "#f7f7f7";
        disabled = "#9b9b9b";
        hover = "rgba(0,0,0,0.07)";
        pressed = "rgba(0,0,0,0.15)";
        chromeText = "#1a1a1a";
        fieldText = "#111111";
        tabTextMuted = "#3c3d3f";
        chromeEdge = "#747576";
        divider = "rgba(0,0,0,0.32)";
        chromeFallback = "#d1d2d1";
        sidebarFallback = "#e2e3e2";
        menuBorder = "#8a8a8a";
        groupBorder = "rgba(0,0,0,0.22)";
        rowAlt = "#f1f1f1";
        tabIdle = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.40), stop:0.46 rgba(255,255,255,0.14), stop:0.5 rgba(255,255,255,0.02), stop:1 rgba(0,0,0,0.08))";
        tabHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 rgba(255,255,255,0.78), stop:0.5 rgba(255,255,255,0.42), stop:1 rgba(255,255,255,0.18))";
        tabSelected = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #fbfbfb, stop:0.45 #f1f2f2, stop:0.5 #e0e1e1, stop:1 #d0d2d2)";
        tabBorder = "rgba(45,45,45,0.38)";
        tabSelectedBorder = "#7c7d7e";
        toolButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.46 #f7f7f7, stop:0.5 #e3e4e4, stop:1 #d0d2d2)";
        toolButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.46 #edf5ff, stop:0.5 #cfe4fb, stop:1 #aecdf5)";
        toolButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #a9c9ef, stop:0.5 #86b1e4, stop:1 #6797d6)";
        buttonBorder = "#777879";
        fieldGloss = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.5 #fbfbfb, stop:1 #f4f4f4)";
        addressBorder = "#6d6e6f";
        pushButton = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.45 #f7f7f7, stop:0.5 #e2e3e3, stop:1 #d0d1d1)";
        pushButtonHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.45 #eef5ff, stop:0.5 #cfe4fb, stop:1 #afcff6)";
        pushButtonPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #a9c9ef, stop:0.5 #86b1e4, stop:1 #6797d6)";
        pushButtonDefault = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #8ec4ff, stop:0.45 #4d96f2, stop:0.5 #2f7ee4, stop:1 #1f61c8)";
        pushButtonDefaultHover = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #a3d0ff, stop:0.45 #62a4f7, stop:0.5 #3c89eb, stop:1 #246bd3)";
        pushButtonDefaultPressed = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #4a8de0, stop:0.5 #3276d6, stop:1 #2159b6)";
        pushButtonDisabled = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #f5f5f5, stop:0.5 #ebebeb, stop:1 #dedede)";
        defaultBorder = "#1d57b5";
        selectionGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #6aa9f5, stop:0.5 #3b84ea, stop:1 #2b6ed5)";
        accentGrad = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #7dbbff, stop:0.5 #3b88f0, stop:1 #2468cf)";
        menuHighlight = selectionGrad;
        focusRing = "#4c95e8";
        headerBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #ffffff, stop:0.5 #f2f3f3, stop:1 #dfe1e1)";
        panelBg = "qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 #f8f8f8, stop:1 #e9eaea)";
        scrollTrack = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #f2f2f2, stop:0.5 #e6e6e6, stop:1 #f2f2f2)";
        scrollHandle = "qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #8fc0f4, stop:0.5 #4a8de5, stop:1 #2f70cf)";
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

/* ---- Brushed metal chrome (title/tab strip, toolbar, bookmarks bar, status bar) ---- */
#chrome { background-color: @chromeFallback; border-image: @metal 0 0 0 0 stretch stretch; }
#chrome, #chrome QLabel { color: @chromeText; }
#chrome QLineEdit { color: @fieldText; }
#tabBarRow { background: transparent; border: none; border-bottom: 1px solid @divider; }
#tabBarRow QToolButton#tabNewButton { background: @toolButton; border: 1px solid @buttonBorder; border-radius: 4px; padding: 2px; color: @chromeText; }
#tabBarRow QToolButton#tabNewButton:hover { background: @toolButtonHover; }
#tabBarRow QToolButton#tabNewButton:pressed { background: @toolButtonPressed; }
QTabBar { background: transparent; }
QTabBar::tab { background: @tabIdle; color: @tabTextMuted; padding: 2px 6px 3px 10px; margin: 4px 1px 0 1px; border: 1px solid @tabBorder; border-bottom: none; border-top-left-radius: 5px; border-top-right-radius: 5px; min-width: 120px; max-width: 210px; height: 21px; }
QTabBar::tab:selected { background: @tabSelected; color: @chromeText; border: 1px solid @tabSelectedBorder; border-bottom: none; }
QTabBar::tab:hover:!selected { background: @tabHover; }
QTabBar::tab QToolButton { background: transparent; border: none; border-radius: 4px; padding: 1px; }

#toolbar { background: transparent; border: none; border-bottom: 1px solid @divider; }
#toolbar QToolButton { background: @toolButton; border: 1px solid @buttonBorder; border-radius: 5px; padding: 3px; color: @chromeText; }
#toolbar QToolButton:hover { background: @toolButtonHover; }
#toolbar QToolButton:pressed { background: @toolButtonPressed; }
#toolbar QToolButton:checked { background: @toolButtonPressed; border-color: @buttonBorder; }
#toolbar QToolButton:disabled { background: transparent; border-color: transparent; }
/* Safari's conjoined glossy back/forward capsule. */
#toolbar QToolButton#backButton { border-top-right-radius: 0; border-bottom-right-radius: 0; border-right: none; padding-right: 2px; }
#toolbar QToolButton#forwardButton { border-top-left-radius: 0; border-bottom-left-radius: 0; border-left: 1px solid @buttonBorder; padding-left: 2px; }
#toolbar QToolButton#backButton:disabled, #toolbar QToolButton#forwardButton:disabled { background: @toolButton; border-color: @buttonBorder; }
#toolbar QToolButton#backButton:disabled { border-right: none; }
#toolbar QToolButton#forwardButton:disabled { border-left: 1px solid @buttonBorder; }
/* Quiet extra actions; reload and new tab stay boxed and glossy. */
#toolbar QToolButton#sidebarButton, #toolbar QToolButton#shareButton, #toolbar QToolButton#downloadsButton { background: transparent; border-color: transparent; padding: 2px; }
#toolbar QToolButton#sidebarButton:hover, #toolbar QToolButton#shareButton:hover, #toolbar QToolButton#downloadsButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#toolbar QToolButton#sidebarButton:checked { background: @toolButtonPressed; border-color: @buttonBorder; }
#toolbar QToolButton#reloadButton, #toolbar QToolButton#newTabButton { padding: 2px; }
#toolbar QToolButton#reloadButton:disabled, #toolbar QToolButton#newTabButton:disabled { background: @toolButton; border-color: @buttonBorder; }

#addressFrame { background: @fieldGloss; border: 1px solid @addressBorder; border-radius: 6px; }
#addressFrame[focused="true"] { border: 2px solid @focusRing; }
#addressEdit { background: transparent; border: none; padding: 2px 3px; color: @fieldText; selection-background-color: @accent; selection-color: white; font-size: 13px; }
#addressEdit:focus { border: none; outline: none; }
#addressIcon { background: transparent; }
#addressFrame QToolButton { background: transparent; border: none; border-radius: 4px; padding: 2px; }
#addressFrame QToolButton:hover { background: @hover; }
#addressFrame QToolButton:checked { background: @pressed; }

#searchFrame { background: @fieldGloss; border: 1px solid @addressBorder; border-radius: 12px; }
#searchFrame[focused="true"] { border: 1.5px solid @focusRing; }
#searchEdit { background: transparent; border: none; padding: 2px 2px; color: @fieldText; selection-background-color: @accent; selection-color: white; font-size: 13px; }
#searchEdit:focus { border: none; outline: none; }
#searchFrame QToolButton { background: transparent; border: none; border-radius: 8px; padding: 1px; }
#searchFrame QToolButton:hover { background: @hover; }

QProgressBar#progressBar { background: transparent; border: none; max-height: 3px; min-height: 3px; margin: 0; }
QProgressBar#progressBar::chunk { background: @accentGrad; border-radius: 1px; }

#findBar { background: transparent; border: none; border-bottom: 1px solid @divider; }
#findBar QLineEdit { background: @fieldGloss; border: 1px solid @fieldBorder; border-radius: 12px; padding: 4px 9px; color: @text; min-width: 200px; }
#findBar QLineEdit:focus { border: 1.5px solid @focusRing; }
#findBar QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 4px; }
#findBar QToolButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#findBar QLabel { color: @chromeText; }
#findCount { color: @chromeText; min-width: 70px; }

#bookmarksBar { background: transparent; border: none; border-bottom: 1px solid @chromeEdge; }
#bookmarksBar QToolButton { background: transparent; border: 1px solid transparent; border-radius: 4px; padding: 1px 6px; color: @chromeText; font-size: 12px; }
#bookmarksBar QToolButton:hover { background: @toolButtonHover; border-color: @buttonBorder; }
#bookmarksBar QToolButton:pressed { background: @toolButtonPressed; }
#bookmarksBar QToolButton#sidebarButton { padding: 1px; }
#bookmarksBar QToolButton#sidebarButton:checked { background: @toolButtonPressed; border-color: @buttonBorder; }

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
QLineEdit, QSpinBox, QComboBox, QKeySequenceEdit { background: @fieldGloss; border: 1px solid @fieldBorder; border-radius: 5px; padding: 3px 7px; color: @text; selection-background-color: @accent; selection-color: white; }
QLineEdit:focus, QSpinBox:focus, QComboBox:focus, QKeySequenceEdit:focus { border: 1.5px solid @focusRing; }
QComboBox { border-radius: 10px; padding: 3px 8px; }
QComboBox::drop-down { border: none; border-left: 1px solid @fieldBorder; width: 18px; border-top-right-radius: 9px; border-bottom-right-radius: 9px; background: @accentGrad; }
QComboBox QAbstractItemView { background: @menuBg; color: @text; border: 1px solid @menuBorder; selection-background-color: @accent; selection-color: white; outline: none; }
QPushButton { background: @pushButton; border: 1px solid @buttonBorder; border-radius: 11px; padding: 4px 16px; color: @text; min-height: 18px; font-weight: 500; }
QPushButton:hover { background: @pushButtonHover; }
QPushButton:pressed { background: @pushButtonPressed; }
QPushButton:default { background: @pushButtonDefault; border-color: @defaultBorder; color: white; }
QPushButton:default:hover { background: @pushButtonDefaultHover; }
QPushButton:default:pressed { background: @pushButtonDefaultPressed; }
QPushButton:disabled { color: @disabled; background: @pushButtonDisabled; border-color: @border; }
QToolButton { color: @text; }
QCheckBox, QRadioButton { spacing: 7px; color: @text; }
QCheckBox::indicator, QRadioButton::indicator { width: 15px; height: 15px; }
QCheckBox::indicator { border: 1px solid @fieldBorder; border-radius: 3px; background: @fieldGloss; }
QCheckBox::indicator:checked { background: @accentGrad; border-color: @accent; image: @checkmark; }
QRadioButton::indicator { border: 1px solid @fieldBorder; border-radius: 8px; background: @fieldGloss; }
QRadioButton::indicator:checked { background: @accentGrad; border-color: @accent; }
QGroupBox { border: 1px solid @groupBorder; border-radius: 6px; margin-top: 12px; padding-top: 10px; font-weight: 700; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }
QLabel#hint { color: @textMuted; }
QListWidget, QTreeWidget, QTableWidget, QPlainTextEdit, QTextEdit { background: @window; border: 1px solid @border; border-radius: 5px; color: @text; outline: none; alternate-background-color: @rowAlt; }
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

/* ---- GWB Shield panel and dashboard ---- */
#addressFrame QToolButton#shieldButton { padding: 1px; }
#blockerPanel { background: @window; border: 1px solid @menuBorder; border-radius: 8px; }
#blockerPanel QLabel#blockerTitle { font-size: 15px; font-weight: 700; }
#blockerPanel QLabel#blockerHost, #blockerPanel QLabel#blockerStats, #blockerPanel QLabel#blockerHint { color: @textMuted; }
#blockerPanel QPushButton#blockerPrimaryButton { background: @pushButtonDefault; border: 1px solid @defaultBorder; border-radius: 6px; padding: 7px 10px; color: white; font-weight: 600; }
#blockerPanel QPushButton#blockerPrimaryButton:hover { background: @pushButtonDefaultHover; }
#blockerPanel QPushButton#blockerPrimaryButton:pressed { background: @pushButtonDefaultPressed; }
#blockerPanel QPushButton#blockerLinkButton { background: transparent; border: 1px solid transparent; border-radius: 5px; padding: 5px 8px; color: @text; }
#blockerPanel QPushButton#blockerLinkButton:hover { background: @hover; border-color: @border; }
#blockerPanel QFrame#blockerDivider { background: @border; border: none; }
#blockerPanel QCheckBox { color: @text; }
QDialog#blockerDashboard QLabel#blockerHint { color: @textMuted; }
QDialog#blockerDashboard QLabel#blockerStatsTitle { font-weight: 700; font-size: 14px; }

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
