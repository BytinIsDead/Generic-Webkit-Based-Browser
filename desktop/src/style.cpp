#include "style.h"

#include <QApplication>
#include <QPalette>
#include <QStyleHints>
#include <QString>

namespace theme {

bool systemPrefersDark()
{
    QPalette palette = QApplication::palette();
    QColor window = palette.color(QPalette::Window);
    return window.lightness() < 128;
}

QString accentColor(bool privateMode)
{
    return privateMode ? QStringLiteral("#7d5cd6") : QStringLiteral("#0a84ff");
}

QString buildStyleSheet(bool dark, bool privateMode)
{
    // Palette tokens
    QString window, chrome, tabbar, tabActive, tabHover, text, textMuted, border, field, fieldBorder, hover, pressed,
        sidebar, menuBg, statusBg, scrollHandle, disabled, chromeText, tabTextMuted, fieldText;
    const QString lightChromeText = "#f2f2f7";
    if (dark) {
        window = "#1c1c1e";
        chrome = privateMode ? "#1f1f24" : "#2a2a2d";
        tabbar = privateMode ? "#141417" : "#202023";
        tabActive = chrome;
        tabHover = "#3a3a3e";
        text = "#f2f2f7";
        textMuted = "#9a9aa1";
        border = "#3d3d42";
        field = privateMode ? "#2c2c33" : "#3a3a3d";
        fieldBorder = "#4c4c52";
        hover = "rgba(255,255,255,0.10)";
        pressed = "rgba(255,255,255,0.18)";
        sidebar = privateMode ? "#1a1a1f" : "#242427";
        menuBg = "#2c2c2e";
        statusBg = chrome;
        scrollHandle = "#5a5a60";
        disabled = "#6b6b70";
        chromeText = lightChromeText;
        tabTextMuted = "#a0a0a8";
        fieldText = "#f2f2f7";
    } else {
        window = "#ffffff";
        chrome = privateMode ? "#2b2b30" : "#e9e9ec";
        tabbar = privateMode ? "#1f1f24" : "#d7d7dc";
        tabActive = chrome;
        tabHover = "rgba(0,0,0,0.07)";
        text = "#1d1d1f";
        textMuted = "#6e6e73";
        chromeText = privateMode ? lightChromeText : "#1d1d1f";
        tabTextMuted = privateMode ? "#b9b9c2" : "#5c5c62";
        fieldText = privateMode ? lightChromeText : "#1d1d1f";
        border = privateMode ? "#44444c" : "#c6c6cc";
        field = privateMode ? "#3a3a43" : "rgba(255,255,255,0.92)";
        fieldBorder = privateMode ? "#55555f" : "#bcbcc3";
        hover = privateMode ? "rgba(255,255,255,0.12)" : "rgba(0,0,0,0.07)";
        pressed = privateMode ? "rgba(255,255,255,0.2)" : "rgba(0,0,0,0.14)";
        sidebar = privateMode ? "#26262c" : "#f0f0f3";
        menuBg = "#fbfbfd";
        statusBg = chrome;
        scrollHandle = "#b4b4bb";
        disabled = "#a5a5ab";
    }
    const QString accent = accentColor(privateMode);

    QString css = QStringLiteral(R"QSS(
* { font-family: "SF Pro Text", "Helvetica Neue", "Segoe UI", "Cantarell", "Noto Sans", sans-serif; font-size: 13px; }
QMainWindow, QDialog { background: @window; color: @text; }
QWidget { color: @text; }
QToolTip { background: @menuBg; color: @text; border: 1px solid @border; padding: 4px 7px; border-radius: 5px; }

/* ---- Chrome (tab strip, toolbar, bookmarks bar, status bar) ---- */
#chrome { background: @chrome; }
#chrome, #chrome QToolButton, #chrome QLabel { color: @chromeText; }
#chrome QLineEdit { color: @fieldText; }
#tabBarRow { background: @tabbar; border-bottom: 1px solid @border; }
#tabBarRow QToolButton { background: transparent; border: none; border-radius: 6px; padding: 5px; color: @chromeText; }
#tabBarRow QToolButton:hover { background: @hover; }
#tabBarRow QToolButton:pressed { background: @pressed; }
QTabBar { background: transparent; }
QTabBar::tab { background: transparent; color: @tabTextMuted; padding: 6px 6px 6px 10px; margin: 5px 2px 0 2px; border-top-left-radius: 9px; border-top-right-radius: 9px; min-width: 150px; max-width: 230px; height: 22px; }
QTabBar::tab:selected { background: @tabchrome; color: @chromeText; }
QTabBar::tab:hover:!selected { background: @tabhover; }
QTabBar::tab QToolButton { background: transparent; border: none; border-radius: 5px; padding: 2px; }

#toolbar { background: @chrome; border-bottom: 1px solid @border; }
#toolbar QToolButton { background: transparent; border: none; border-radius: 7px; padding: 6px; }
#toolbar QToolButton:hover { background: @hover; }
#toolbar QToolButton:pressed { background: @pressed; }
#toolbar QToolButton:disabled { background: transparent; }
#toolbar QToolButton:checked { background: @pressed; }

#addressFrame { background: @field; border: 1px solid @fieldBorder; border-radius: 9px; }
#addressFrame[focused="true"] { border: 2px solid @accent; }
#addressEdit { background: transparent; border: none; padding: 5px 4px; color: @fieldText; selection-background-color: @accent; selection-color: white; font-size: 13px; }
#addressEdit:focus { border: none; outline: none; }
#addressIcon { background: transparent; }
#addressFrame QToolButton { background: transparent; border: none; border-radius: 6px; padding: 4px; }
#addressFrame QToolButton:hover { background: @hover; }
#addressFrame QToolButton:checked { background: @pressed; }

QProgressBar#progressBar { background: transparent; border: none; max-height: 3px; min-height: 3px; margin: 0; }
QProgressBar#progressBar::chunk { background: @accent; border-radius: 1px; }

#findBar { background: @chrome; border-bottom: 1px solid @border; }
#findBar QLineEdit { background: @field; border: 1px solid @fieldBorder; border-radius: 7px; padding: 4px 8px; color: @text; min-width: 200px; }
#findBar QLineEdit:focus { border: 1.5px solid @accent; }
#findBar QToolButton { background: transparent; border: none; border-radius: 6px; padding: 5px; }
#findBar QToolButton:hover { background: @hover; }
#findCount { color: @textMuted; min-width: 70px; }

#bookmarksBar { background: @chrome; border-bottom: 1px solid @border; }
#bookmarksBar QToolButton { background: transparent; border: none; border-radius: 6px; padding: 4px 7px; color: @chromeText; }
#bookmarksBar QToolButton:hover { background: @hover; }
#bookmarksBar QToolButton:pressed { background: @pressed; }

QStatusBar { background: @statusBg; border-top: 1px solid @border; color: @textMuted; min-height: 22px; }
QStatusBar::item { border: none; }
QStatusBar QLabel { color: @chromeText; padding: 0 6px; }
#statusLink { color: @text; }

/* ---- Menus ---- */
QMenuBar { background: @chrome; color: @text; border-bottom: 1px solid @border; padding: 1px 4px; }
QMenuBar::item { background: transparent; padding: 4px 9px; border-radius: 5px; }
QMenuBar::item:selected { background: @hover; }
QMenu { background: @menuBg; color: @text; border: 1px solid @border; border-radius: 8px; padding: 5px; }
QMenu::item { padding: 5px 24px 5px 14px; border-radius: 5px; }
QMenu::item:selected { background: @accent; color: white; }
QMenu::item:disabled { color: @disabled; }
QMenu::separator { height: 1px; background: @border; margin: 5px 8px; }

/* ---- Sidebar ---- */
#sidebar { background: @sidebar; border-right: 1px solid @border; }
#sidebarTitle { font-weight: 600; font-size: 14px; padding: 4px 5px; }
#sidebar QToolButton { background: transparent; border: none; border-radius: 6px; padding: 5px 7px; color: @text; }
#sidebar QToolButton:hover { background: @hover; }
#sidebar QToolButton:checked { background: @pressed; font-weight: 600; }
#sidebarSearch { background: @field; border: 1px solid @fieldBorder; border-radius: 7px; padding: 4px 8px; color: @text; }
QListWidget#sidebarList { background: transparent; border: none; outline: none; }
QListWidget#sidebarList::item { padding: 6px 5px; border-radius: 6px; color: @text; }
QListWidget#sidebarList::item:hover { background: @hover; }
QListWidget#sidebarList::item:selected { background: @accent; color: white; }

/* ---- Content area ---- */
QStackedWidget#contentStack { background: @window; }

/* ---- Generic controls (dialogs, preferences, managers) ---- */
QLineEdit, QSpinBox, QComboBox, QKeySequenceEdit { background: @field; border: 1px solid @fieldBorder; border-radius: 6px; padding: 4px 7px; color: @text; selection-background-color: @accent; selection-color: white; }
QLineEdit:focus, QComboBox:focus, QKeySequenceEdit:focus { border: 1.5px solid @accent; }
QComboBox::drop-down { border: none; width: 20px; }
QComboBox QAbstractItemView { background: @menuBg; color: @text; border: 1px solid @border; selection-background-color: @accent; selection-color: white; outline: none; }
QPushButton { background: @field; border: 1px solid @fieldBorder; border-radius: 6px; padding: 5px 14px; color: @text; min-height: 18px; }
QPushButton:hover { background: @hover; }
QPushButton:pressed { background: @pressed; }
QPushButton:default { background: @accent; border-color: @accent; color: white; }
QPushButton:disabled { color: @disabled; }
QToolButton { color: @text; }
QCheckBox, QRadioButton { spacing: 7px; color: @text; }
QCheckBox::indicator, QRadioButton::indicator { width: 15px; height: 15px; }
QCheckBox::indicator { border: 1px solid @fieldBorder; border-radius: 4px; background: @field; }
QCheckBox::indicator:checked { background: @accent; border-color: @accent; image: none; }
QGroupBox { border: 1px solid @border; border-radius: 8px; margin-top: 12px; padding-top: 10px; font-weight: 600; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }
QLabel#hint { color: @textMuted; }
QListWidget, QTreeWidget, QTableWidget, QPlainTextEdit, QTextEdit { background: @window; border: 1px solid @border; border-radius: 7px; color: @text; outline: none; alternate-background-color: @sidebar; }
QListWidget::item, QTreeWidget::item, QTableWidget::item { padding: 4px 5px; }
QListWidget::item:selected, QTreeWidget::item:selected, QTableWidget::item:selected { background: @accent; color: white; }
QHeaderView::section { background: @chrome; color: @textMuted; border: none; border-bottom: 1px solid @border; padding: 4px 6px; }
QTableWidget { gridline-color: @border; }
QListWidget#prefCategories { border: none; border-right: 1px solid @border; border-radius: 0; background: @sidebar; padding: 6px; }
QListWidget#prefCategories::item { padding: 7px 10px; border-radius: 6px; }
QListWidget#prefCategories::item:selected { background: @accent; color: white; }
QScrollBar:vertical { background: transparent; width: 11px; margin: 2px; }
QScrollBar::handle:vertical { background: @scrollHandle; border-radius: 4px; min-height: 28px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
QScrollBar:horizontal { background: transparent; height: 11px; margin: 2px; }
QScrollBar::handle:horizontal { background: @scrollHandle; border-radius: 4px; min-width: 28px; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QSplitter::handle { background: @border; width: 1px; }
#popupFrame { background: @window; border: 1px solid @border; border-radius: 10px; }
#sidebarSegments QToolButton { background: transparent; border: none; border-radius: 6px; padding: 5px 10px; color: @textMuted; }
#sidebarSegments QToolButton:checked { background: @field; color: @text; font-weight: 600; }
#findBar QLabel { color: @textMuted; }

/* ---- Non-modal page hang bar ---- */
#hangBar { background: @chrome; border-bottom: 1px solid @border; }
#hangBar QLabel { color: @chromeText; font-weight: 600; }
#hangBar QPushButton { background: @field; border: 1px solid @fieldBorder; border-radius: 6px; padding: 4px 12px; color: @text; min-height: 18px; }
#hangBar QPushButton:hover { background: @hover; }
#hangBar QPushButton#hangReloadButton { background: @accent; border-color: @accent; color: white; }
)QSS");

    css.replace("@window", window);
    css.replace("@chromeText", chromeText);
    css.replace("@fieldText", fieldText);
    css.replace("@tabTextMuted", tabTextMuted);
    css.replace("@chrome", chrome);
    css.replace("@chromeText", chromeText);
    css.replace("@fieldText", fieldText);
    css.replace("@tabTextMuted", tabTextMuted);
    css.replace("@tabbar", tabbar);
    css.replace("@tabchrome", tabActive);
    css.replace("@tabhover", tabHover);
    css.replace("@textMuted", textMuted);
    css.replace("@text", text);
    css.replace("@border", border);
    css.replace("@fieldBorder", fieldBorder);
    css.replace("@field", field);
    css.replace("@hover", hover);
    css.replace("@pressed", pressed);
    css.replace("@sidebar", sidebar);
    css.replace("@menuBg", menuBg);
    css.replace("@statusBg", statusBg);
    css.replace("@scrollHandle", scrollHandle);
    css.replace("@disabled", disabled);
    css.replace("@accent", accent);
    return css;
}

} // namespace theme
