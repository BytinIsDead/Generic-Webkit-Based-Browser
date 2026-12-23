// MainWindow, part 2: navigation policy, native dialogs, downloads and the Manifest V2 extension host.
#include "main_window.h"

#include "blocker_ui.h"
#include "dialogs.h"
#include "icons.h"
#include "web_view_host.h"
#include "browser/cookies.hpp"
#include "browser/extension_pages.hpp"
#include "browser/page_scripts.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <QApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#include <QSqlDatabase>
#include <QSqlQuery>
#endif

using namespace browser;

namespace {

// uBlock Origin and compatible packages bundle their lists in assets/ublock. GWB Shield
// compiles those lists natively, so their extension UI/background/content scripts are not
// started (the old MV2 popup rendered incorrectly and is replaced by the shield panel).
bool isNativeBlockerExtension(const ExtensionRecord& record)
{
    const std::string& dir = record.manifest.directory;
    if (dir.empty())
        return false;
    return util::fileExists(util::pathJoin(dir, "assets/ublock/filters.min.txt"))
        || util::fileExists(util::pathJoin(dir, "assets/ublock/filters.txt"));
}

bool isNativeBlockerExtensionId(const ExtensionStore& store, const std::string& extId)
{
    const ExtensionRecord* record = store.find(extId);
    return record && isNativeBlockerExtension(*record);
}

} // namespace

static const char* kAppName = "GWB";

#ifdef _WIN32
namespace {

// Writes imported cookies into the WebKit curl cookie database (CookieJarDB schema v2, expiry in
// milliseconds). The persistent WinCairo data store points its cookie storage at this file, so
// imported cookies are visible to the network process immediately and survive a restart.
bool writeCookiesToWebKitDatabase(const std::string& dbPath, const std::vector<ImportedCookie>& cookies)
{
    const QString connectionName = QStringLiteral("gwb-cookie-import");
    if (QSqlDatabase::contains(connectionName))
        QSqlDatabase::removeDatabase(connectionName);
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(QString::fromStdString(dbPath));
    if (!db.open())
        return false;
    bool ok = true;
    {
        QSqlQuery query(db);
        query.exec(QStringLiteral("PRAGMA busy_timeout=4000"));
        if (!query.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS Cookie (name TEXT NOT NULL, value TEXT, domain TEXT NOT NULL, path TEXT NOT NULL, expires INTEGER NOT NULL, size INTEGER NOT NULL, session INTEGER NOT NULL, httponly INTEGER NOT NULL DEFAULT 0, secure INTEGER NOT NULL DEFAULT 0, sameSite INTEGER NOT NULL DEFAULT 0, lastupdated INTEGER NOT NULL DEFAULT CURRENT_TIMESTAMP, UNIQUE(name, domain, path))"))) {
            db.close();
            return false;
        }
        query.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS domain_index ON Cookie(domain)"));
        query.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS path_index ON Cookie(path)"));
        query.exec(QStringLiteral("PRAGMA user_version=2"));
        db.transaction();
        query.prepare(QStringLiteral("INSERT OR REPLACE INTO Cookie (name, value, domain, path, expires, size, session, httponly, secure, sameSite) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
        for (const auto& cookie : cookies) {
            bool session = cookie.expiry <= 0;
            long long expires = session ? 0 : cookie.expiry * 1000;
            query.bindValue(0, QString::fromStdString(cookie.name));
            query.bindValue(1, QString::fromStdString(cookie.value));
            query.bindValue(2, QString::fromStdString(cookie.domain));
            query.bindValue(3, QString::fromStdString(cookie.path.empty() ? std::string("/") : cookie.path));
            query.bindValue(4, expires);
            query.bindValue(5, static_cast<int>(cookie.value.size()));
            query.bindValue(6, session ? 1 : 0);
            query.bindValue(7, cookie.httpOnly ? 1 : 0);
            query.bindValue(8, cookie.secure ? 1 : 0);
            query.bindValue(9, cookie.sameSite);
            if (!query.exec()) {
                ok = false;
                break;
            }
        }
        if (ok) {
            ok = db.commit();
        } else {
            db.rollback();
        }
    }
    db.close();
    return ok;
}

} // namespace
#endif

// =============================================================================================
// Navigation policy and custom schemes
// =============================================================================================

bool MainWindow::handleNavigationPolicy(const std::string& url, bool isMainFrame, bool userGesture)
{
    (void)userGesture;
    if (url.empty())
        return true;
    std::string scheme = schemeFromUrl(url);

    // Internal links on the Start Page: safari-start://history, bookmarks, reading-list, downloads, settings, private-tab.
    if (scheme == kStartScheme) {
        // The Start Page document itself is allowed; every other safari-start:// URL is an internal command.
        if (url.rfind("safari-start://start", 0) == 0)
            return true;
        QTimer::singleShot(0, this, [this, url]() { handleInternalLink(url); });
        return false;
    }
    if (scheme == kExtensionScheme) {
        // Extension pages are served by serveExtensionUrl(); they never replace a normal tab.
        return true;
    }
    if (scheme == "http" || scheme == "https" || scheme == "file" || scheme == "data" || scheme == "blob" || scheme == "about" || scheme == "javascript" || scheme == "view-source") {
        if (isMainFrame && isWebUrl(url)) {
            if (ctx_.settings.enableContentBlocker && !ctx_.settings.isBlockerAllowed(hostFromUrl(url))
                && ctx_.blocker.shouldBlock(url, url, "document")) {
                showStatus(QStringLiteral("Blocked by content blocker: %1").arg(QString::fromStdString(hostFromUrl(url))), 5000);
                return false;
            }
            if (ctx_.settings.enableExtensions && ctx_.extensionRuntime) {
                std::string blockingExtension;
                if (ctx_.extensionRuntime->shouldBlockUrl(url, url, "document", &blockingExtension)) {
                    const browser::ExtensionRecord* record = ctx_.extensions ? ctx_.extensions->find(blockingExtension) : nullptr;
                    showStatus(QStringLiteral("Blocked by %1").arg(QString::fromStdString(record ? record->manifest.name : blockingExtension)), 5000);
                    return false;
                }
            }
        }
        return true;
    }
    if (scheme == "mailto" || scheme == "tel" || scheme == "sms" || scheme == "magnet") {
        QDesktopServices::openUrl(QUrl(QString::fromStdString(url)));
        return false;
    }
    if (scheme.empty())
        return true;
    showStatus(QStringLiteral("This browser cannot open “%1:” links").arg(QString::fromStdString(scheme)), 5000);
    return false;
}

void MainWindow::handleInternalLink(const std::string& url)
{
    std::string rest = url.substr(std::string(kStartScheme).size());
    while (!rest.empty() && (rest[0] == ':' || rest[0] == '/'))
        rest.erase(0, 1);
    std::size_t cut = rest.find_first_of("?#");
    if (cut != std::string::npos)
        rest = rest.substr(0, cut);
    if (rest == "history")
        showHistoryDialog();
    else if (rest == "bookmarks")
        showBookmarksDialog();
    else if (rest == "reading-list")
        showReadingListDialog();
    else if (rest == "downloads")
        showDownloadsDialog();
    else if (rest == "settings")
        showPreferences();
    else if (rest == "private-tab")
        newPrivateTabAction();
}

bool MainWindow::serveExtensionUrl(const std::string& url, std::string& mime, std::string& body, BrowserEngine* requestingEngine)
{
    std::string scheme = schemeFromUrl(url);
    if (scheme == kStartScheme) {
        // Built-in Start Page (Top Sites, favorites, private banner, Safari-style shortcuts).
        Tab* tab = nullptr;
        for (auto& candidate : tabs_) {
            if (candidate->host && candidate->host->engine() == requestingEngine) {
                tab = candidate.get();
                break;
            }
        }
        if (!tab)
            tab = activeTab();
        if (!tab)
            return false;
        mime = "text/html; charset=utf-8";
        body = buildStartPageHtml(*tab);
        return true;
    }
    if (scheme != kExtensionScheme || !ctx_.extensions)
        return false;
    extpages::SchemeReply reply = extpages::serveSchemeRequest(*ctx_.extensions, url, false, "webkit", activeTab() ? activeTab()->id : -1);
    if (!reply.found)
        return false;
    mime = reply.mime;
    body = reply.body;
    return true;
}

bool MainWindow::handleScriptDialog(const ScriptDialogRequest& request, bool& accepted, std::string& response)
{
    QString origin = QString::fromStdString(hostFromUrl(request.url));
    if (origin.isEmpty())
        origin = QString::fromLatin1(kAppName);
    QString text = QString::fromStdString(request.message);
    accepted = true;
    switch (request.type) {
    case ScriptDialogType::Alert: {
        QMessageBox box(QMessageBox::Information, origin, text, QMessageBox::Ok, this);
        box.setTextFormat(Qt::PlainText);
        box.exec();
        accepted = true;
        return true;
    }
    case ScriptDialogType::Confirm:
    case ScriptDialogType::BeforeUnload: {
        QString question = request.type == ScriptDialogType::BeforeUnload
            ? QStringLiteral("Leave site?\nChanges you made may not be saved.")
            : text;
        QMessageBox box(QMessageBox::Question, origin, question, QMessageBox::Ok | QMessageBox::Cancel, this);
        box.setTextFormat(Qt::PlainText);
        box.setDefaultButton(QMessageBox::Cancel);
        if (request.type == ScriptDialogType::BeforeUnload) {
            box.setIcon(QMessageBox::Warning);
            box.setWindowTitle(origin);
        }
        accepted = box.exec() == QMessageBox::Ok;
        return true;
    }
    case ScriptDialogType::Prompt: {
        bool ok = false;
        QString value = QInputDialog::getText(this, origin, text, QLineEdit::Normal, QString::fromStdString(request.defaultText), &ok);
        accepted = ok;
        response = value.toStdString();
        return true;
    }
    }
    return false;
}

void MainWindow::onPopupBlocked(Tab& tab, const std::string& url)
{
    tab.blockedPopup = url;
    if (&tab == activeTab())
        popupButton_->setVisible(true);
    showStatus(QStringLiteral("Blocked a pop-up from %1").arg(QString::fromStdString(hostFromUrl(url).empty() ? url : hostFromUrl(url))), 5000);
}

void MainWindow::applyContentBlockerToTabs()
{
    std::string json = ctx_.combinedContentBlockerJson();
    for (auto& tabPtr : tabs_) {
        Tab& tab = *tabPtr;
        if (!tab.host || !tab.host->engine())
            continue;
        const bool siteAllowed = ctx_.settings.isBlockerAllowed(hostFromUrl(tab.url));
        if (ctx_.settings.enableContentBlocker && !siteAllowed) {
            if (!json.empty() && json != "[]")
                tab.host->engine()->installContentBlocker(json);
            if (isWebUrl(tab.url)) {
                std::string css = ctx_.blocker.cssForPage(tab.url);
                if (!css.empty())
                    tab.host->engine()->evaluateJavaScript(page_scripts::injectCssJs(css, "safari-content-blocker"), nullptr);
            }
        } else if (isWebUrl(tab.url)) {
            tab.host->engine()->evaluateJavaScript(
                "document.querySelectorAll('style[safari-content-blocker]').forEach(function(e){e.remove();});", nullptr);
        }
    }
}

void MainWindow::importCookiesFromFirefox()
{
    std::vector<std::string> candidates = findFirefoxCookieFiles();
    std::string path = candidates.empty() ? std::string() : candidates.front();
    if (path.empty()) {
        QString chosen = QFileDialog::getOpenFileName(this, QStringLiteral("Select Firefox cookies.sqlite"), QDir::homePath(),
            QStringLiteral("Firefox cookie database (cookies.sqlite *.sqlite);;All files (*)"));
        if (chosen.isEmpty()) {
            showStatus(QStringLiteral("No Firefox profile with cookies was found"), 6000);
            return;
        }
        path = chosen.toStdString();
    }
    FirefoxCookieImportResult result = readFirefoxCookiesFile(path);
    if (!result.ok) {
        QMessageBox::warning(this, QStringLiteral("Import Cookies from Firefox"),
            QStringLiteral("Could not read %1:\n%2").arg(QString::fromStdString(path), QString::fromStdString(result.error)));
        return;
    }
    if (result.cookies.empty()) {
        QMessageBox::information(this, QStringLiteral("Import Cookies from Firefox"),
            QStringLiteral("No cookies were found in %1.").arg(QString::fromStdString(path)));
        return;
    }
    bool stored = false;
    for (auto& tabPtr : tabs_) {
        Tab& tab = *tabPtr;
        if (tab.privateMode || !tab.host || !tab.host->engine())
            continue;
        if (tab.host->engine()->addCookies(result.cookies)) {
            stored = true;
            break;
        }
    }
#ifdef _WIN32
    if (!stored) {
        std::string webkitData = util::pathJoin(ctx_.paths.profileDir, "webkit-data");
        util::ensureDir(webkitData);
        stored = writeCookiesToWebKitDatabase(util::pathJoin(webkitData, "cookies.sqlite"), result.cookies);
    }
#endif
    if (!stored) {
        QMessageBox::warning(this, QStringLiteral("Import Cookies from Firefox"),
            QStringLiteral("None of the %1 cookies could be added. Keep a normal (non-private) tab open and try again.")
                .arg(static_cast<qulonglong>(result.cookies.size())));
        return;
    }
    QString message = QStringLiteral("Imported %1 cookies from Firefox").arg(static_cast<qulonglong>(result.cookies.size()));
    if (result.skipped > 0)
        message += QStringLiteral(" (%1 skipped)").arg(static_cast<qulonglong>(result.skipped));
    showStatus(message, 8000);
}

// =============================================================================================
// Downloads
// =============================================================================================

std::string MainWindow::handleDownloadRequested(const std::string& url, const std::string& filename, const std::string& mime)
{
    std::string destination;
    std::string safeName = util::sanitizeFilename(filename.empty() ? std::string("download") : filename);
    if (safeName.empty())
        safeName = "download";
    if (ctx_.settings.askWhereToSave) {
        QString suggested = QString::fromStdString(util::pathJoin(ctx_.downloadDirectory(), safeName));
        QString chosen = QFileDialog::getSaveFileName(this, QStringLiteral("Save File"), suggested);
        if (chosen.isEmpty())
            return std::string();
        destination = chosen.toStdString();
    } else {
        destination = ctx_.uniqueDownloadPath(safeName);
    }
    ctx_.downloads.begin(url, util::baseName(destination), destination, -1, mime);
    ctx_.downloads.save();
    ensureDownloadsDialog();
    downloadsDialog_->refresh();
    downloadsDialog_->show();
    downloadsDialog_->raise();
    showStatus(QStringLiteral("Downloading %1…").arg(QString::fromStdString(util::baseName(destination))), 5000);
    return destination;
}

void MainWindow::handleDownloadProgress(const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok, const std::string& error)
{
    (void)url;
    DownloadItem* item = ctx_.downloads.findByPath(path);
    if (!item)
        return;
    if (total > 0)
        ctx_.downloads.updateProgress(item->id, received, total);
    else if (received > 0)
        ctx_.downloads.updateProgress(item->id, received, 0);
    if (finished) {
        DownloadItem* finishedItem = ctx_.downloads.finish(item->id, ok, error);
        std::string name = finishedItem ? finishedItem->filename : util::baseName(path);
        ctx_.downloads.save();
        if (ok)
            showStatus(QStringLiteral("Downloaded %1").arg(QString::fromStdString(name)), 6000);
        else
            showStatus(QStringLiteral("Download failed: %1").arg(QString::fromStdString(error)), 6000);
    }
    if (downloadsDialog_)
        downloadsDialog_->refresh();
}

// =============================================================================================
// Extensions: runtime host, background pages, content scripts, action popups
// =============================================================================================

void MainWindow::attachRuntimeHost()
{
    if (!ctx_.extensionRuntime)
        return;
    ctx_.extensionRuntime->setHostCall([this](const std::string& operation, const Json& args, const std::string& extensionId) {
        return extensionHostCall(operation, args, extensionId);
    });
}

void MainWindow::reloadExtensionHosts()
{
    stopExtensionHosts();
    attachRuntimeHost();
    startExtensionHosts();
    // Installed/enabled extensions may bundle filter lists (uBlock Origin). Recompile when the
    // list signature changed and restart web tabs so the new rules apply to open pages.
    ctx_.refreshAdblock();
    if (ctx_.adblockSignature != appliedBlockerSignature_) {
        appliedBlockerSignature_ = ctx_.adblockSignature;
        applyContentBlockerToTabs();
        if (ctx_.settings.enableContentBlocker) {
            for (auto& tabPtr : tabs_) {
                Tab& t = *tabPtr;
                std::string target = !t.url.empty() ? t.url : t.pendingUrl;
                if (t.host && t.host->engine() && isWebUrl(target))
                    restartTabEngine(t);
            }
            updateHangBar();
        }
    }
}

void MainWindow::closeActionPopup()
{
    if (!actionPopup_)
        return;
    std::string extId = actionPopup_->extId;
    if (ctx_.extensionRuntime)
        ctx_.extensionRuntime->unregisterContext(extId, "page");
    extensionContextEngines_.erase(extId + "|page");
    // Deleting the popup deletes the WebViewHost and with it the popup engine.
    QWidget* popup = actionPopup_->popup;
    actionPopup_.reset();
    delete popup;
}

// =============================================================================================
// GWB Shield: toolbar panel, dashboard and applying blocker changes
// =============================================================================================

void MainWindow::closeBlockerPanel()
{
    if (!blockerPanel_)
        return;
    QWidget* panel = blockerPanel_;
    blockerPanel_ = nullptr;
    panel->removeEventFilter(this);
    panel->hide();
    panel->deleteLater();
}

void MainWindow::showBlockerPanel()
{
    if (!shieldButton_)
        return;
    if (blockerPanel_ && blockerPanel_->isVisible()) {
        closeBlockerPanel();
        return;
    }
    closeBlockerPanel();

    Tab* tab = activeTab();
    std::string url = tab ? (!tab->pendingUrl.empty() ? tab->pendingUrl : tab->url) : std::string();
    QString host = isWebUrl(url) ? QString::fromStdString(hostFromUrl(url)) : QString();
    auto* panel = new BlockerPanel(ctx_, host, darkMode_, this);
    blockerPanel_ = panel;
    panel->callbacks.onToggleSite = [this, host]() {
        QTimer::singleShot(0, this, [this, host]() {
            closeBlockerPanel();
            const std::string siteHost = normalizeBlockerDomain(host.toStdString());
            if (siteHost.empty())
                return;
            bool wasAllowed = ctx_.settings.isBlockerAllowed(siteHost);
            if (ctx_.settings.setBlockerAllowed(siteHost, !wasAllowed)) {
                ctx_.saveAll();
                applyBlockerSettings(true, siteHost);
                showStatus(wasAllowed ? QStringLiteral("Shield turned on for %1").arg(host)
                                      : QStringLiteral("Shield turned off for %1").arg(host), 4000);
            }
        });
    };
    panel->callbacks.onToggleGlobal = [this](bool enabled) {
        QTimer::singleShot(0, this, [this, enabled]() {
            closeBlockerPanel();
            if (ctx_.settings.enableContentBlocker != enabled) {
                ctx_.settings.enableContentBlocker = enabled;
                ctx_.saveAll();
                applyBlockerSettings(true);
                showStatus(enabled ? QStringLiteral("GWB Shield is on") : QStringLiteral("GWB Shield is off"), 4000);
            }
        });
    };
    panel->callbacks.onReloadPage = [this]() {
        QTimer::singleShot(0, this, [this]() {
            closeBlockerPanel();
            reloadPage(false);
        });
    };
    panel->callbacks.onOpenDashboard = [this]() {
        QTimer::singleShot(0, this, [this]() {
            closeBlockerPanel();
            openBlockerDashboard();
        });
    };

    panel->adjustSize();
    QPoint anchorPoint = shieldButton_->mapToGlobal(QPoint(shieldButton_->width(), shieldButton_->height() + 4));
    QPoint pos(anchorPoint.x() - panel->width(), anchorPoint.y());
    if (QScreen* screen = QGuiApplication::screenAt(anchorPoint)) {
        QRect available = screen->availableGeometry();
        if (pos.x() < available.left())
            pos.setX(available.left());
        if (pos.x() + panel->width() > available.right())
            pos.setX(available.right() - panel->width());
        if (pos.y() + panel->height() > available.bottom())
            pos.setY(std::max(available.top(), anchorPoint.y() - panel->height() - shieldButton_->height() - 8));
    }
    panel->move(pos);
    panel->installEventFilter(this);
    panel->show();
    panel->raise();
}

void MainWindow::openBlockerDashboard()
{
    closeBlockerPanel();
    BlockerDashboard dialog(ctx_, this);
    dialog.onBlockerChanged = [this](bool restartTabs) { applyBlockerSettings(restartTabs); };
    dialog.exec();
    refreshChrome();
    updateSecurityIcon();
}

void MainWindow::applyBlockerSettings(bool restartTabs, const std::string& onlyHost)
{
    ctx_.saveAll();
    ctx_.refreshAdblock();
    appliedBlockerSignature_ = ctx_.adblockSignature;
    appliedContentBlocker_ = ctx_.settings.enableContentBlocker;
    applyContentBlockerToTabs();
    if (restartTabs) {
        // Native content-blocker rule lists and allowlist exceptions are installed when an
        // engine is created, so recreate web engines to apply the change to open pages.
        // A per-site toggle only restarts tabs on that host (and its parent/child domains).
        for (auto& tabPtr : tabs_) {
            Tab& t = *tabPtr;
            std::string target = !t.url.empty() ? t.url : t.pendingUrl;
            if (!t.host || !t.host->engine() || !isWebUrl(target))
                continue;
            if (!onlyHost.empty()) {
                const std::string tabHost = hostFromUrl(target);
                const bool related = tabHost == onlyHost || util::endsWith(tabHost, "." + onlyHost)
                    || util::endsWith(onlyHost, "." + tabHost);
                if (!related)
                    continue;
            }
            restartTabEngine(t);
        }
        updateHangBar();
    }
    refreshChrome();
    updateSecurityIcon();
}

void MainWindow::stopExtensionHosts()
{
    closeActionPopup();
    if (ctx_.extensionRuntime)
        ctx_.extensionRuntime->reset();
    backgroundHosts_.clear();
    extensionContextEngines_.clear();
    while (QLayoutItem* item = extensionButtonsLayout_->takeAt(0)) {
        if (QWidget* widget = item->widget())
            delete widget;
        delete item;
    }
    extensionButtons_.clear();
    extensionButtonsSignature_.clear();
}

void MainWindow::startExtensionHosts()
{
    if (!ctx_.extensions || !ctx_.settings.enableExtensions)
        return;
    for (const browser::ExtensionRecord* record : ctx_.extensions->list()) {
        if (!record->enabled)
            continue;
        if (isNativeBlockerExtension(*record))
            continue; // lists are compiled natively; no background page or popup needed
        const ExtensionManifest& manifest = record->manifest;
        if (!manifest.hasBackground())
            continue;
        std::string bgUrl;
        if (!manifest.backgroundPage.empty()) {
            std::string relative = ExtensionManifest::safeRelativePath(manifest.backgroundPage);
            if (!relative.empty())
                bgUrl = std::string(kExtensionScheme) + "://" + manifest.id + "/" + relative;
        }
        if (bgUrl.empty())
            bgUrl = std::string(kExtensionScheme) + "://" + manifest.id + "/_generated_background_page.html";

        EngineOptions options = engineOptionsFor(false, true);
        std::unique_ptr<BrowserEngine> engine = createBrowserEngine(options);
        if (!engine)
            continue;
        setupExtensionEngineCallbacks(engine.get(), manifest.id, "bg");
        std::string token = util::randomHex(16);
        if (ctx_.extensionRuntime) {
            ctx_.extensionRuntime->registerContext(manifest.id, "bg", -1, "background", bgUrl, token);
            extensionContextEngines_[manifest.id + "|bg"] = engine.get();
        }
        engine->setDocumentStartScript(extpages::bootstrapJs(manifest, "bg", "background", -1, bgUrl, "webkit", token));
        BackgroundHost host;
        host.extId = manifest.id;
        host.engine = std::move(engine);
        backgroundHosts_.push_back(std::move(host));
        backgroundHosts_.back().engine->loadUrl(bgUrl);
    }

    // Re-inject content scripts into pages that are already open.
    for (auto& tab : tabs_) {
        if (tab->host && isWebUrl(tab->url))
            injectContentScripts(*tab);
    }
    refreshExtensionButtons();
}

void MainWindow::setupExtensionEngineCallbacks(BrowserEngine* engine, const std::string& extId, const std::string& contextId)
{
    (void)extId;
    (void)contextId;
    EngineCallbacks cb;
    cb.onScriptMessage = [this](const std::string& message, bool) { return handleExtensionMessage(message); };
    cb.onSchemeRequest = [this](const std::string& url, std::string& mime, std::string& body) {
        return serveExtensionUrl(url, mime, body);
    };
    cb.onNavigationPolicy = [this](const std::string& url, bool, bool) {
        std::string scheme = schemeFromUrl(url);
        if (scheme == kExtensionScheme)
            return true;
        if (scheme == "http" || scheme == "https" || scheme == "mailto") {
            // Links in extension popups and background pages open as normal browser tabs.
            QTimer::singleShot(0, this, [this, url]() {
                closeActionPopup();
                if (isWebUrl(url)) {
                    Tab* current = activeTab();
                    openUrlInNewTab(url, true, current ? current->privateMode : false);
                } else {
                    QDesktopServices::openUrl(QUrl(QString::fromStdString(url)));
                }
            });
        }
        return false;
    };
    cb.onNewTabRequested = [this](const std::string& url, bool, bool) {
        QTimer::singleShot(0, this, [this, url]() {
            closeActionPopup();
            if (isWebUrl(url))
                openUrlInNewTab(url, true, false);
        });
    };
    cb.onPopupBlocked = [this](const std::string& url) {
        if (isWebUrl(url))
            openUrlInNewTab(url, true, false);
    };
    cb.onScriptDialog = [this](const ScriptDialogRequest& request, bool& accepted, std::string& response) {
        return handleScriptDialog(request, accepted, response);
    };
    cb.onProcessTerminated = [this, engine](const std::string&) {
        // Restart a crashed background page or popup from a clean state.
        QTimer::singleShot(0, this, [this]() { reloadExtensionHosts(); });
        (void)engine;
    };
    engine->setCallbacks(std::move(cb));
}

std::string MainWindow::handleExtensionMessage(const std::string& message)
{
    if (!ctx_.extensionRuntime || !ctx_.settings.enableExtensions)
        return std::string();
    if (message.size() > 4ull * 1024 * 1024)
        return std::string();
    Json envelope = Json::parse(message);
    if (!envelope.isObject())
        return std::string();
    std::string extId = envelope.getString("ext");
    std::string ctxId = envelope.getString("ctx");
    std::string token = envelope.getString("token");
    if (extId.empty() || ctxId.empty())
        return std::string();
    // The page sends {ext, ctx, token, req}; the runtime takes the inner request
    // {id, method, params} and verifies the per-context capability token.
    Json request = envelope.contains("req") ? envelope.at("req") : envelope;
    if (!request.isObject())
        return std::string();
    std::string reply = ctx_.extensionRuntime->handleRequestWithToken(extId, ctxId, token, request.dump(), util::nowMillis());
    if (!reply.empty()) {
        // Direct answers come back as {id, ok, result|error}; the WebKit transport delivers
        // responses to the page as {pendingId, ok, result|error} (see resources/js/shim.js).
        std::string parseError;
        Json response = Json::parse(reply, &parseError);
        if (parseError.empty() && response.isObject() && response.contains("id")) {
            Json out = Json::object();
            out.set("pendingId", response.at("id"));
            out.set("ok", response.contains("ok") ? response.at("ok") : Json(true));
            if (response.contains("result"))
                out.set("result", response.at("result"));
            if (response.contains("error"))
                out.set("error", response.at("error"));
            reply = out.dump();
        }
    }
    flushExtensionEvents();
    refreshExtensionButtons();
    return reply;
}

void MainWindow::flushExtensionEvents()
{
    if (!ctx_.extensionRuntime)
        return;
    std::vector<ExtensionOutbound> outbound = ctx_.extensionRuntime->takeOutbound();
    for (const auto& out : outbound) {
        auto it = extensionContextEngines_.find(out.extensionId + "|" + out.contextId);
        if (it != extensionContextEngines_.end() && it->second)
            it->second->evaluateJavaScript(out.js, nullptr);
    }
}

void MainWindow::clearTabExtensionContexts(Tab& tab)
{
    for (const auto& key : tab.extContextKeys) {
        std::size_t split = key.find('|');
        if (split == std::string::npos)
            continue;
        std::string extId = key.substr(0, split);
        std::string ctxId = key.substr(split + 1);
        if (ctx_.extensionRuntime)
            ctx_.extensionRuntime->unregisterContext(extId, ctxId);
        extensionContextEngines_.erase(key);
    }
    tab.extContextKeys.clear();
}

void MainWindow::injectContentScripts(Tab& tab)
{
    if (!ctx_.settings.enableExtensions || !ctx_.extensionRuntime || !ctx_.extensions)
        return;
    if (!isWebUrl(tab.url) || !tab.host || !tab.host->engine())
        return;
    BrowserEngine* engine = tab.host->engine();
    clearTabExtensionContexts(tab);
    static const char* stages[] = { "document_start", "document_end", "document_idle" };
    for (const char* stage : stages) {
        std::vector<extpages::Injection> plan = extpages::contentScriptInjections(*ctx_.extensions, tab.url, tab.id, stage, "webkit");
        for (const auto& injection : plan) {
            if (isNativeBlockerExtensionId(*ctx_.extensions, injection.extensionId))
                continue;
            ctx_.extensionRuntime->registerContext(injection.extensionId, injection.contextId, tab.id, "content", tab.url, injection.token);
            std::string key = injection.extensionId + "|" + injection.contextId;
            extensionContextEngines_[key] = engine;
            tab.extContextKeys.push_back(key);
            engine->evaluateJavaScript(injection.js, nullptr);
        }
    }
    flushExtensionEvents();
}

void MainWindow::refreshExtensionButtons()
{
    if (!extensionButtonsLayout_)
        return;
    if (!ctx_.settings.enableExtensions || !ctx_.extensions || !ctx_.extensionRuntime) {
        if (!extensionButtonsSignature_.empty()) {
            extensionButtonsSignature_.clear();
            while (QLayoutItem* item = extensionButtonsLayout_->takeAt(0)) {
                if (QWidget* widget = item->widget())
                    delete widget;
                delete item;
            }
            extensionButtons_.clear();
        }
        return;
    }

    struct ButtonInfo {
        const browser::ExtensionRecord* record;
        ExtensionActionState state;
        std::string title;
    };
    std::vector<ButtonInfo> infos;
    std::string signature;
    for (const browser::ExtensionRecord* record : ctx_.extensions->list()) {
        if (!record->enabled || isNativeBlockerExtension(*record))
            continue;
        const auto& raw = record->manifest.raw;
        bool hasAction = raw.contains("browser_action") || raw.contains("page_action");
        if (!hasAction)
            continue;
        ExtensionActionState state = ctx_.extensionRuntime->actionState(record->manifest.id);
        std::string title = !state.title.empty() ? state.title : (!record->manifest.defaultTitle.empty() ? record->manifest.defaultTitle : record->manifest.name);
        infos.push_back({ record, state, title });
        signature += record->manifest.id + "|" + title + "|" + state.badgeText + "|" + state.badgeColor + "|" + state.icon + ";";
    }
    if (signature == extensionButtonsSignature_ && extensionButtons_.size() == infos.size())
        return;
    extensionButtonsSignature_ = signature;
    while (QLayoutItem* item = extensionButtonsLayout_->takeAt(0)) {
        if (QWidget* widget = item->widget())
            delete widget;
        delete item;
    }
    extensionButtons_.clear();

    const QColor iconColor = (darkMode_) ? QColor(0xf0, 0xf0, 0xf3) : QColor(0x2c, 0x2c, 0x30);
    for (const auto& info : infos) {
        const ExtensionManifest& manifest = info.record->manifest;
        QPixmap pixmap = iconPixmap(IconKind::Puzzle, 18, iconColor);
        std::string iconRel = !info.state.icon.empty() ? info.state.icon : manifest.iconPath();
        if (!iconRel.empty()) {
            QString iconFile = QString::fromStdString(util::pathJoin(manifest.directory, iconRel));
            QPixmap custom(iconFile);
            if (!custom.isNull())
                pixmap = custom.scaled(18, 18, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        if (!info.state.badgeText.empty()) {
            const int scale = 2;
            QPixmap badged(pixmap.width() * scale, pixmap.height() * scale);
            badged.setDevicePixelRatio(scale);
            badged.fill(Qt::transparent);
            QPainter painter(&badged);
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.drawPixmap(0, 0, pixmap);
            QColor badgeColor(QString::fromStdString(info.state.badgeColor));
            if (!badgeColor.isValid())
                badgeColor = QColor("#d93025");
            QFont font;
            font.setPixelSize(8);
            font.setBold(true);
            painter.setFont(font);
            QString text = QString::fromStdString(info.state.badgeText).left(4);
            QFontMetrics fm(font);
            int width = std::max(11, fm.horizontalAdvance(text) + 5);
            QRectF badgeRect(18 - width + 2, 18 - 11, width, 11);
            painter.setPen(Qt::NoPen);
            painter.setBrush(badgeColor);
            painter.drawRoundedRect(badgeRect, 5.5, 5.5);
            painter.setPen(QColor("white"));
            painter.drawText(badgeRect, Qt::AlignCenter, text);
            painter.end();
            pixmap = badged;
        }
        auto* button = new QToolButton();
        button->setIcon(QIcon(pixmap));
        button->setIconSize(QSize(18, 18));
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(QString::fromStdString(info.title));
        std::string extId = manifest.id;
        connect(button, &QToolButton::clicked, this, [this, extId, button]() { onExtensionButtonClicked(extId, button); });
        extensionButtonsLayout_->addWidget(button);
        extensionButtons_[extId] = button;
    }
}

void MainWindow::onExtensionButtonClicked(const std::string& extId, QToolButton* anchor)
{
    if (!ctx_.extensions || !ctx_.extensionRuntime)
        return;
    if (isNativeBlockerExtensionId(*ctx_.extensions, extId)) {
        showBlockerPanel();
        return;
    }
    const ExtensionManifest* manifest = ctx_.extensions->enabledManifest(extId);
    if (!manifest)
        return;
    const ExtensionActionState& state = ctx_.extensionRuntime->actionState(extId);
    std::string popupPath = !state.popup.empty() ? state.popup : manifest->popup;
    if (!popupPath.empty()) {
        openActionPopup(extId, popupPath, anchor);
        return;
    }
    ctx_.extensionRuntime->actionClicked(extId, activeTab() ? tabJson(*activeTab()) : Json::object());
    flushExtensionEvents();
}

void MainWindow::openActionPopup(const std::string& extId, const std::string& popupPath, QWidget* anchor)
{
    closeActionPopup();
    if (!ctx_.extensions)
        return;
    if (isNativeBlockerExtensionId(*ctx_.extensions, extId)) {
        showBlockerPanel();
        return;
    }
    const ExtensionManifest* manifest = ctx_.extensions->enabledManifest(extId);
    if (!manifest)
        return;
    std::string relative = ExtensionManifest::safeRelativePath(popupPath);
    if (relative.empty())
        return;
    std::string popupUrl = std::string(kExtensionScheme) + "://" + extId + "/" + relative;
    int tabId = activeTab() ? activeTab()->id : -1;

    auto* popup = new QWidget(this, Qt::Popup | Qt::FramelessWindowHint);
    popup->setObjectName("actionPopup");
    auto* popupLayout = new QHBoxLayout(popup);
    popupLayout->setContentsMargins(0, 0, 0, 0);
    popupLayout->setSpacing(0);
    auto* frame = new QFrame(popup);
    frame->setObjectName("popupFrame");
    auto* frameLayout = new QVBoxLayout(frame);
    frameLayout->setContentsMargins(1, 1, 1, 1);
    frameLayout->setSpacing(0);
    auto* host = new WebViewHost(frame);
    frameLayout->addWidget(host);
    popupLayout->addWidget(frame);

    EngineOptions options = engineOptionsFor(false, true);
    host->setEngine(createBrowserEngine(options));
    BrowserEngine* engine = host->engine();
    if (!engine) {
        delete popup;
        return;
    }
    setupExtensionEngineCallbacks(engine, extId, "page");
    std::string token = util::randomHex(16);
    if (ctx_.extensionRuntime) {
        ctx_.extensionRuntime->registerContext(extId, "page", tabId, "page", popupUrl, token);
        extensionContextEngines_[extId + "|page"] = engine;
    }
    engine->setDocumentStartScript(extpages::bootstrapJs(*manifest, "page", "page", tabId, popupUrl, "webkit", token));

    const int popupWidth = 360;
    const int popupHeight = 440;
    popup->resize(popupWidth, popupHeight);
    QPoint pos = anchor ? anchor->mapToGlobal(QPoint(anchor->width() - popupWidth, anchor->height() + 6)) : QCursor::pos();
    if (QScreen* screen = QGuiApplication::screenAt(pos)) {
        QRect available = screen->availableGeometry();
        if (pos.x() < available.left())
            pos.setX(available.left());
        if (pos.x() + popupWidth > available.right())
            pos.setX(available.right() - popupWidth);
        if (pos.y() + popupHeight > available.bottom()) {
            QPoint anchorTop = anchor ? anchor->mapToGlobal(QPoint(0, 0)) : pos;
            pos.setY(std::max(available.top(), anchorTop.y() - popupHeight - 6));
        }
    }
    popup->move(pos);
    popup->installEventFilter(this);
    actionPopup_ = std::make_unique<ActionPopup>();
    actionPopup_->extId = extId;
    actionPopup_->popup = popup;
    actionPopup_->host = host;
    popup->show();
    QPointer<QWidget> guard(popup);
    QTimer::singleShot(0, this, [this, guard, engine, popupUrl]() {
        if (guard)
            engine->loadUrl(popupUrl);
    });
}

Json MainWindow::tabJson(const Tab& tab) const
{
    Json json = Json::object();
    int index = indexOfTab(&tab);
    json.set("id", tab.id);
    json.set("windowId", 1);
    json.set("index", index < 0 ? 0 : index);
    json.set("active", &tab == activeTab());
    json.set("highlighted", &tab == activeTab());
    json.set("pinned", false);
    json.set("incognito", tab.privateMode);
    std::string url = tab.url.empty() ? (tab.pendingUrl.empty() ? std::string("about:blank") : tab.pendingUrl) : tab.url;
    json.set("url", url);
    json.set("title", tab.title.empty() ? url : tab.title);
    json.set("status", tab.loading ? "loading" : "complete");
    json.set("favIconUrl", std::string());
    json.set("selected", &tab == activeTab());
    return json;
}

Json MainWindow::extensionHostCall(const std::string& operation, const Json& args, const std::string& extensionId)
{
    (void)extensionId;
    if (operation == "tabs.query") {
        Json result = Json::array();
        bool onlyActive = args.isObject() && args.contains("active") && args.getBool("active", false);
        std::vector<std::string> urlPatterns;
        if (args.isObject() && args.contains("url")) {
            const Json& urlValue = args.at("url");
            if (urlValue.isString())
                urlPatterns.push_back(urlValue.asString());
            else if (urlValue.isArray()) {
                for (const auto& pattern : urlValue.items()) {
                    if (pattern.isString())
                        urlPatterns.push_back(pattern.asString());
                    else
                        urlPatterns.push_back("*://*/*");
                }
            } else {
                urlPatterns.push_back("*://*/*");
            }
        }
        for (const auto& tabPtr : tabs_) {
            const Tab& tab = *tabPtr;
            if (onlyActive && &tab != activeTab())
                continue;
            if (!urlPatterns.empty()) {
                bool matched = false;
                for (const auto& pattern : urlPatterns) {
                    if (matchPattern(pattern, tab.url)) {
                        matched = true;
                        break;
                    }
                }
                if (!matched)
                    continue;
            }
            result.push(tabJson(tab));
        }
        return result;
    }
    if (operation == "tabs.get") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        return tab ? tabJson(*tab) : Json(nullptr);
    }
    if (operation == "tabs.create" || operation == "windows.create") {
        std::string url = args.getString("url", "");
        if (url.empty())
            url = kStartPageUrl;
        bool foreground = args.contains("active") ? args.getBool("active", true) : true;
        Tab* tab = createTab(url, foreground, false);
        return tab ? tabJson(*tab) : Json::object();
    }
    if (operation == "tabs.update") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        if (!tab)
            return Json(nullptr);
        Json props = args.at("props");
        if (!props.isObject())
            props = args;
        std::string url = props.getString("url", "");
        if (!url.empty())
            navigateTab(*tab, url);
        if (props.getBool("active", false) && tab != activeTab()) {
            int index = indexOfTab(tab);
            if (index >= 0)
                selectTab(index);
        }
        return tabJson(*tab);
    }
    if (operation == "tabs.remove") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        if (tab) {
            int index = indexOfTab(tab);
            if (index >= 0)
                closeTab(index);
        }
        return Json(nullptr);
    }
    if (operation == "tabs.reload") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        if (tab) {
            bool bypass = args.getBool("bypassCache", false);
            Json props = args.at("props");
            if (props.isObject() && props.getBool("bypassCache", false))
                bypass = true;
            if (!bypass && isStartPageUrl(tab->url))
                loadStartPage(*tab);
            else if (bypass)
                tab->host->engine()->reloadIgnoringCache();
            else
                tab->host->engine()->reload();
        }
        return Json(nullptr);
    }
    if (operation == "tabs.executeScript") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        std::string code = args.getString("code", "");
        if (tab && !code.empty())
            tab->host->engine()->evaluateJavaScript(code, nullptr);
        return Json(nullptr);
    }
    if (operation == "tabs.insertCSS") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        std::string code = args.getString("code", "");
        Json details = args.at("details");
        if (code.empty() && details.isObject()) {
            code = details.getString("code", "");
            std::string file = details.getString("file", "");
            if (code.empty() && !file.empty() && ctx_.extensions) {
                // Resolve the CSS file relative to the calling extension's directory.
                std::string rel = ExtensionManifest::safeRelativePath(file);
                std::string dir = ctx_.extensions->directoryFor(extensionId);
                if (!rel.empty() && !dir.empty())
                    util::readFile(util::pathJoin(dir, rel), code);
            }
        }
        if (tab && !code.empty())
            tab->host->engine()->evaluateJavaScript(page_scripts::injectCssJs(code, "safari-ext-css"), nullptr);
        return Json(nullptr);
    }
    if (operation == "tabs.removeCSS") {
        Tab* tab = tabById(static_cast<int>(args.getInt("tabId", -1)));
        std::string code;
        Json details = args.at("details");
        if (details.isObject())
            code = details.getString("code", "");
        if (tab && tab->host && tab->host->engine())
            tab->host->engine()->evaluateJavaScript(page_scripts::removeCssJs(code, "safari-ext-css"), nullptr);
        return Json(nullptr);
    }
    if (operation == "windows.get" || operation == "windows.update" || operation == "windows.getAll") {
        Json windowObj = Json::object();
        windowObj.set("id", 1);
        windowObj.set("focused", true);
        windowObj.set("state", "normal");
        windowObj.set("type", "normal");
        windowObj.set("incognito", false);
        windowObj.set("alwaysOnTop", false);
        Json windowTabs = Json::array();
        for (const auto& tabPtr : tabs_)
            windowTabs.push(tabJson(*tabPtr));
        windowObj.set("tabs", windowTabs);
        if (operation == "windows.getAll") {
            Json all = Json::array();
            all.push(windowObj);
            return all;
        }
        return windowObj;
    }
    return Json(nullptr);
}
