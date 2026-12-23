#include "blocker_ui.h"

#include "app_context.h"
#include "icons.h"

#include "browser/util.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStringList>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <memory>

using namespace browser;

namespace {

struct ListSource {
    const char* fileName;
    const char* url;
    const char* label;
};

const ListSource kListSources[] = {
    { "ublock-filters.txt", "https://ublockorigin.github.io/uAssets/filters/filters.min.txt", "uBlock Origin filters" },
    { "ublock-quick-fixes.txt", "https://ublockorigin.github.io/uAssets/filters/quick-fixes.min.txt", "uBlock Origin quick fixes" },
    { "ublock-unbreak.txt", "https://ublockorigin.github.io/uAssets/filters/unbreak.min.txt", "uBlock Origin unbreak" },
    { "ublock-privacy.txt", "https://ublockorigin.github.io/uAssets/filters/privacy.min.txt", "uBlock Origin privacy" },
    { "ublock-badware.txt", "https://ublockorigin.github.io/uAssets/filters/badware.min.txt", "uBlock Origin badware" },
    { "easylist.txt", "https://easylist.to/easylist/easylist.txt", "EasyList" },
    { "easyprivacy.txt", "https://easylist.to/easylist/easyprivacy.txt", "EasyPrivacy" },
};

QString sizeText(const QString& path)
{
    const qint64 bytes = QFileInfo(path).size();
    if (bytes >= 1024 * 1024)
        return QStringLiteral("%1 MB").arg(QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1));
    return QStringLiteral("%1 KB").arg(qMax<qint64>(1, (bytes + 1023) / 1024));
}

} // namespace

// =============================================================================================
// Filter list updater
// =============================================================================================

void updateShieldFilterLists(QObject* owner, AppContext& ctx, std::function<void(bool, const QString&)> done)
{
    const int total = static_cast<int>(sizeof(kListSources) / sizeof(kListSources[0]));
    const QString dir = QString::fromStdString(util::pathJoin(ctx.paths.dataDir, "filters"));
    util::ensureDir(dir.toStdString());

    struct UpdateState {
        int pending = 0;
        int succeeded = 0;
        QStringList failed;
        std::function<void(bool, const QString&)> done;
    };
    auto state = std::make_shared<UpdateState>();
    state->pending = total;
    state->done = std::move(done);

    auto* manager = new QNetworkAccessManager(owner);
    for (int i = 0; i < total; ++i) {
        const ListSource& source = kListSources[i];
        QNetworkRequest request(QUrl(QString::fromLatin1(source.url)));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setTransferTimeout(30000);
        request.setRawHeader("User-Agent", "GWB-Shield/1.0 (filter list updater)");
        QNetworkReply* reply = manager->get(request);
        const QString target = dir + QLatin1Char('/') + QString::fromLatin1(source.fileName);
        const QString label = QString::fromLatin1(source.label);
        QObject::connect(reply, &QNetworkReply::finished, reply, [reply, state, target, label, dir]() {
            bool ok = false;
            if (reply->error() == QNetworkReply::NoError) {
                const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
                const bool httpOk = !status.isValid() || (status.toInt() >= 200 && status.toInt() < 300);
                const QByteArray data = reply->readAll();
                const QByteArray head = data.left(4096);
                const bool looksLikeList = data.size() >= 256
                    && (head.contains("[Adblock") || head.trimmed().startsWith('!'));
                if (httpOk && looksLikeList && util::writeFileAtomic(target.toStdString(), data.toStdString()))
                    ok = true;
            }
            if (ok)
                ++state->succeeded;
            else
                state->failed << label;
            reply->deleteLater();
            if (--state->pending > 0)
                return;
            QString summary = QStringLiteral("Updated %1 of %2 filter lists.").arg(state->succeeded).arg(total);
            if (!state->failed.isEmpty())
                summary += QStringLiteral(" Failed: %1.").arg(state->failed.join(QStringLiteral(", ")));
            if (state->succeeded == 0)
                summary = QStringLiteral("Could not download the filter lists. Check the network connection and try again.");
            else
                util::writeFileAtomic(util::pathJoin(dir.toStdString(), "filters/.gwb-lists-updated"), std::to_string(util::nowMillis()));
            if (QObject* mgr = reply->parent())
                mgr->deleteLater();
            if (state->done)
                state->done(state->succeeded > 0, summary);
        });
    }
}

// =============================================================================================
// Toolbar panel
// =============================================================================================

BlockerPanel::BlockerPanel(AppContext& ctx, const QString& host, bool darkMode, QWidget* parent)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint)
    , ctx_(ctx)
    , host_(host)
{
    setObjectName(QStringLiteral("blockerPanel"));
    setFrameShape(QFrame::NoFrame);
    setFixedWidth(330);

    const bool globalEnabled = ctx_.settings.enableContentBlocker;
    const bool hasHost = !host_.isEmpty();
    const bool siteAllowed = hasHost && ctx_.settings.isBlockerAllowed(host_.toStdString());
    const QColor activeColor = darkMode ? QColor(0x4c, 0xc4, 0x6a) : QColor(0x2f, 0x9e, 0x44);
    const QColor offColor = darkMode ? QColor(0x98, 0x98, 0x9f) : QColor(0x8a, 0x8a, 0x90);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 13, 14, 12);
    layout->setSpacing(8);

    auto* header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(9);
    const bool activeOnSite = globalEnabled && !siteAllowed;
    auto* icon = new QLabel(this);
    icon->setPixmap(iconPixmap(IconKind::Shield, 26, activeOnSite ? activeColor : offColor));
    icon->setFixedSize(28, 28);
    header->addWidget(icon, 0, Qt::AlignTop);
    auto* titleColumn = new QVBoxLayout;
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(1);
    auto* title = new QLabel(QStringLiteral("GWB Shield"), this);
    title->setObjectName(QStringLiteral("blockerTitle"));
    auto* hostLabel = new QLabel(hasHost ? host_ : QStringLiteral("No website open"), this);
    hostLabel->setObjectName(QStringLiteral("blockerHost"));
    hostLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titleColumn->addWidget(title);
    titleColumn->addWidget(hostLabel);
    header->addLayout(titleColumn, 1);
    layout->addLayout(header);

    auto* status = new QLabel(this);
    status->setObjectName(QStringLiteral("blockerStatus"));
    status->setWordWrap(true);
    if (!globalEnabled)
        status->setText(QStringLiteral("The shield is turned off. Ads and trackers are not filtered."));
    else if (!hasHost)
        status->setText(QStringLiteral("Open a website to block ads on that site."));
    else if (siteAllowed)
        status->setText(QStringLiteral("Blocking is off for this site."));
    else
        status->setText(QStringLiteral("Ads, trackers and ad elements are blocked on this site."));
    layout->addWidget(status);

    const browser::AdblockStats& stats = ctx_.adblockStats;
    auto* statsLabel = new QLabel(this);
    statsLabel->setObjectName(QStringLiteral("blockerStats"));
    statsLabel->setWordWrap(true);
    if (stats.lists == 0 && stats.totalRules() == 0)
        statsLabel->setText(QStringLiteral("No filter lists loaded yet."));
    else
        statsLabel->setText(QStringLiteral("%1 rules · %2 lists\nNetwork %3 · Cosmetic %4 · Exceptions %5")
            .arg(QString::number(static_cast<qulonglong>(stats.totalRules())))
            .arg(QString::number(static_cast<qulonglong>(stats.lists)))
            .arg(QString::number(static_cast<qulonglong>(stats.networkRules)))
            .arg(QString::number(static_cast<qulonglong>(stats.cosmeticRules)))
            .arg(QString::number(static_cast<qulonglong>(stats.exceptionRules))));
    layout->addWidget(statsLabel);

    if (stats.lists <= 1 && globalEnabled) {
        auto* hint = new QLabel(QStringLiteral("Only the small built-in list is loaded. Download EasyList, EasyPrivacy and uBO lists in Shield settings for stronger blocking."), this);
        hint->setObjectName(QStringLiteral("blockerHint"));
        hint->setWordWrap(true);
        layout->addWidget(hint);
    }

    if (hasHost) {
        siteButton_ = new QPushButton(this);
        siteButton_->setObjectName(QStringLiteral("blockerPrimaryButton"));
        siteButton_->setCursor(Qt::PointingHandCursor);
        siteButton_->setEnabled(globalEnabled);
        siteButton_->setText(siteAllowed ? QStringLiteral("Turn blocking back on for this site")
                                         : QStringLiteral("Turn blocking off for this site"));
        connect(siteButton_, &QPushButton::clicked, this, [this]() {
            if (callbacks.onToggleSite)
                callbacks.onToggleSite();
        });
        layout->addWidget(siteButton_);
    }

    globalCheck_ = new QCheckBox(QStringLiteral("Shield enabled"), this);
    globalCheck_->setChecked(globalEnabled);
    connect(globalCheck_, &QCheckBox::clicked, this, [this](bool checked) {
        if (callbacks.onToggleGlobal)
            callbacks.onToggleGlobal(checked);
    });
    layout->addWidget(globalCheck_);

    auto* divider = new QFrame(this);
    divider->setObjectName(QStringLiteral("blockerDivider"));
    divider->setFrameShape(QFrame::HLine);
    divider->setFixedHeight(1);
    layout->addWidget(divider);

    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(0, 0, 0, 0);
    footer->setSpacing(4);
    auto* reload = new QPushButton(QStringLiteral("Reload page"), this);
    reload->setObjectName(QStringLiteral("blockerLinkButton"));
    reload->setCursor(Qt::PointingHandCursor);
    connect(reload, &QPushButton::clicked, this, [this]() {
        if (callbacks.onReloadPage)
            callbacks.onReloadPage();
    });
    auto* settings = new QPushButton(QStringLiteral("Shield settings…"), this);
    settings->setObjectName(QStringLiteral("blockerLinkButton"));
    settings->setCursor(Qt::PointingHandCursor);
    connect(settings, &QPushButton::clicked, this, [this]() {
        if (callbacks.onOpenDashboard)
            callbacks.onOpenDashboard();
    });
    footer->addWidget(reload);
    footer->addStretch(1);
    footer->addWidget(settings);
    layout->addLayout(footer);
}

// =============================================================================================
// Dashboard
// =============================================================================================

BlockerDashboard::BlockerDashboard(AppContext& ctx, QWidget* parent)
    : QDialog(parent)
    , ctx_(ctx)
{
    setObjectName(QStringLiteral("blockerDashboard"));
    setWindowTitle(QStringLiteral("GWB Shield"));
    setMinimumSize(660, 480);
    resize(720, 540);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 12);
    root->setSpacing(10);

    auto* header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(10);
    auto* icon = new QLabel(this);
    icon->setPixmap(iconPixmap(IconKind::Shield, 30, QColor(0x2f, 0x9e, 0x44)));
    icon->setFixedSize(32, 32);
    header->addWidget(icon);
    auto* titleColumn = new QVBoxLayout;
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(1);
    auto* title = new QLabel(QStringLiteral("GWB Shield"), this);
    title->setObjectName(QStringLiteral("blockerStatsTitle"));
    auto* subtitle = new QLabel(QStringLiteral("Built-in ad and tracker blocker inspired by uBlock Origin. Lists stay on this device."), this);
    subtitle->setObjectName(QStringLiteral("blockerHint"));
    titleColumn->addWidget(title);
    titleColumn->addWidget(subtitle);
    header->addLayout(titleColumn, 1);
    root->addLayout(header);

    auto* tabs = new QTabWidget(this);
    tabs->setObjectName(QStringLiteral("blockerTabs"));
    root->addWidget(tabs, 1);

    // ---- Filter lists tab ----
    auto* listsTab = new QWidget(tabs);
    auto* listsLayout = new QVBoxLayout(listsTab);
    listsLayout->setContentsMargins(12, 12, 12, 12);
    listsLayout->setSpacing(8);
    statsLabel_ = new QLabel(listsTab);
    statsLabel_->setObjectName(QStringLiteral("blockerStatsTitle"));
    statsLabel_->setWordWrap(true);
    listsLayout->addWidget(statsLabel_);
    auto* listsHint = new QLabel(QStringLiteral("Enabled lists are compiled into native WebKit content-blocker rules. The built-in list works offline; downloading adds full EasyList, EasyPrivacy and uBlock Origin lists to your data folder."), listsTab);
    listsHint->setObjectName(QStringLiteral("blockerHint"));
    listsHint->setWordWrap(true);
    listsLayout->addWidget(listsHint);
    lists_ = new QListWidget(listsTab);
    lists_->setAlternatingRowColors(true);
    listsLayout->addWidget(lists_, 1);
    auto* listButtons = new QHBoxLayout;
    listButtons->setContentsMargins(0, 0, 0, 0);
    listButtons->setSpacing(6);
    updateButton_ = new QPushButton(QStringLiteral("Update lists"), listsTab);
    updateButton_->setDefault(true);
    auto* reloadButton = new QPushButton(QStringLiteral("Reload rules"), listsTab);
    auto* openFolderButton = new QPushButton(QStringLiteral("Open filters folder"), listsTab);
    listButtons->addWidget(updateButton_);
    listButtons->addWidget(reloadButton);
    listButtons->addWidget(openFolderButton);
    listButtons->addStretch(1);
    listsLayout->addLayout(listButtons);
    listsStatus_ = new QLabel(listsTab);
    listsStatus_->setObjectName(QStringLiteral("blockerHint"));
    listsStatus_->setWordWrap(true);
    listsLayout->addWidget(listsStatus_);
    auto* licenseNote = new QLabel(QStringLiteral("List sources: GWB Shield built-in list (APSL 2.0); uBlock Origin lists (GPLv3) and EasyList/EasyPrivacy (GPLv3 / CC BY-SA) are downloaded on request from their official servers and are not part of GWB."), listsTab);
    licenseNote->setObjectName(QStringLiteral("blockerHint"));
    licenseNote->setWordWrap(true);
    listsLayout->addWidget(licenseNote);
    tabs->addTab(listsTab, QStringLiteral("Filter lists"));

    connect(updateButton_, &QPushButton::clicked, this, [this]() {
        updateButton_->setEnabled(false);
        listsStatus_->setText(QStringLiteral("Downloading EasyList, EasyPrivacy and uBlock Origin filter lists…"));
        QPointer<BlockerDashboard> self(this);
        AppContext* ctxPtr = &ctx_;
        // Keep running if the dialog is closed: parent the network manager to the main window.
        QObject* owner = parentWidget() ? static_cast<QObject*>(parentWidget()) : static_cast<QObject*>(this);
        updateShieldFilterLists(owner, ctx_, [self, ctxPtr](bool anyUpdated, const QString& summary) {
            if (!self) {
                if (anyUpdated)
                    ctxPtr->refreshAdblock(true);
                return;
            }
            self->updateButton_->setEnabled(true);
            if (anyUpdated) {
                self->ctx_.refreshAdblock(true);
                self->refreshLists();
                if (self->onBlockerChanged)
                    self->onBlockerChanged(true);
            }
            self->listsStatus_->setText(summary);
        });
    });
    connect(reloadButton, &QPushButton::clicked, this, [this]() {
        ctx_.refreshAdblock(true);
        refreshLists();
        if (onBlockerChanged)
            onBlockerChanged(true);
        listsStatus_->setText(QStringLiteral("Filter lists recompiled."));
    });
    connect(openFolderButton, &QPushButton::clicked, this, [this]() {
        const QString dir = filtersDir();
        util::ensureDir(dir.toStdString());
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

    // ---- My filters tab ----
    auto* myFiltersTab = new QWidget(tabs);
    auto* myLayout = new QVBoxLayout(myFiltersTab);
    myLayout->setContentsMargins(12, 12, 12, 12);
    myLayout->setSpacing(8);
    auto* myHint = new QLabel(QStringLiteral("One filter per line, uBlock Origin / Adblock Plus syntax: ||ads.example.com^, example.com##.ad-banner, @@||example.com/ok.js. Saved to my-filters.txt in your filters folder."), myFiltersTab);
    myHint->setObjectName(QStringLiteral("blockerHint"));
    myHint->setWordWrap(true);
    myLayout->addWidget(myHint);
    myFilters_ = new QPlainTextEdit(myFiltersTab);
    myFilters_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    myFilters_->setPlaceholderText(QStringLiteral("! My filters\n||ads.example.com^\nexample.com##.ad-banner"));
    myLayout->addWidget(myFilters_, 1);
    auto* myButtons = new QHBoxLayout;
    myButtons->setContentsMargins(0, 0, 0, 0);
    saveFiltersButton_ = new QPushButton(QStringLiteral("Save and apply"), myFiltersTab);
    myButtons->addWidget(saveFiltersButton_);
    myButtons->addStretch(1);
    myLayout->addLayout(myButtons);
    myFiltersStatus_ = new QLabel(myFiltersTab);
    myFiltersStatus_->setObjectName(QStringLiteral("blockerHint"));
    myFiltersStatus_->setWordWrap(true);
    myLayout->addWidget(myFiltersStatus_);
    tabs->addTab(myFiltersTab, QStringLiteral("My filters"));

    {
        std::string text;
        if (util::readFile(myFiltersPath().toStdString(), text))
            myFilters_->setPlainText(QString::fromStdString(text));
    }
    connect(saveFiltersButton_, &QPushButton::clicked, this, [this]() { saveMyFilters(); });

    // ---- Allowlist tab ----
    auto* allowTab = new QWidget(tabs);
    auto* allowLayout = new QVBoxLayout(allowTab);
    allowLayout->setContentsMargins(12, 12, 12, 12);
    allowLayout->setSpacing(8);
    auto* allowHint = new QLabel(QStringLiteral("Blocking is turned off on these sites (including their subdomains). Use the shield button in the address bar to turn blocking off or on for the current site."), allowTab);
    allowHint->setObjectName(QStringLiteral("blockerHint"));
    allowHint->setWordWrap(true);
    allowLayout->addWidget(allowHint);
    allowlist_ = new QListWidget(allowTab);
    allowlist_->setAlternatingRowColors(true);
    allowLayout->addWidget(allowlist_, 1);
    auto* allowButtons = new QHBoxLayout;
    allowButtons->setContentsMargins(0, 0, 0, 0);
    removeAllowlistButton_ = new QPushButton(QStringLiteral("Remove selected"), allowTab);
    allowButtons->addWidget(removeAllowlistButton_);
    allowButtons->addStretch(1);
    allowLayout->addLayout(allowButtons);
    allowlistStatus_ = new QLabel(allowTab);
    allowlistStatus_->setObjectName(QStringLiteral("blockerHint"));
    allowlistStatus_->setWordWrap(true);
    allowLayout->addWidget(allowlistStatus_);
    tabs->addTab(allowTab, QStringLiteral("Allowlist"));

    connect(removeAllowlistButton_, &QPushButton::clicked, this, [this]() {
        bool changed = false;
        const auto selected = allowlist_->selectedItems();
        for (QListWidgetItem* item : selected) {
            const std::string domain = item->data(Qt::UserRole).toString().toStdString();
            auto& list = ctx_.settings.blockerAllowlist;
            for (auto it = list.begin(); it != list.end();) {
                if (*it == domain) {
                    it = list.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        if (changed) {
            ctx_.saveAll();
            refreshAllowlist();
            if (onBlockerChanged)
                onBlockerChanged(true);
            allowlistStatus_->setText(QStringLiteral("Removed from the allowlist. Blocking is active on those sites again."));
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    refreshLists();
    refreshAllowlist();
}

QString BlockerDashboard::filtersDir() const
{
    return QString::fromStdString(util::pathJoin(ctx_.paths.dataDir, "filters"));
}

QString BlockerDashboard::myFiltersPath() const
{
    return QString::fromStdString(util::pathJoin(ctx_.paths.dataDir, "filters/my-filters.txt"));
}

void BlockerDashboard::refreshLists()
{
    const browser::AdblockStats& stats = ctx_.adblockStats;
    statsLabel_->setText(QStringLiteral("%1 compiled filter rules in %2 lists  ·  Network %3 · Cosmetic %4 · Exceptions %5")
        .arg(QString::number(static_cast<qulonglong>(stats.totalRules())))
        .arg(QString::number(static_cast<qulonglong>(stats.lists)))
        .arg(QString::number(static_cast<qulonglong>(stats.networkRules)))
        .arg(QString::number(static_cast<qulonglong>(stats.cosmeticRules)))
        .arg(QString::number(static_cast<qulonglong>(stats.exceptionRules))));

    lists_->clear();
    const QString dataPrefix = QString::fromStdString(util::pathJoin(ctx_.paths.dataDir, "filters")) + QLatin1Char('/');
    const QString bundledPrefix = QString::fromStdString(util::pathJoin(ctx_.paths.resourcesDir, "filters")) + QLatin1Char('/');
    for (const std::string& path : ctx_.adblockLists) {
        const QString qpath = QString::fromStdString(path);
        const QString name = QFileInfo(qpath).fileName();
        QString kind = QStringLiteral("Extension");
        if (qpath.startsWith(dataPrefix)) {
            kind = name == QStringLiteral("my-filters.txt") ? QStringLiteral("My filters") : QStringLiteral("Downloaded");
        } else if (qpath.startsWith(bundledPrefix)) {
            kind = QStringLiteral("Built-in");
        }
        auto* item = new QListWidgetItem(QStringLiteral("%1  ·  %2  (%3)").arg(kind, name, sizeText(qpath)));
        item->setToolTip(qpath);
        lists_->addItem(item);
    }
    if (lists_->count() == 0)
        lists_->addItem(QStringLiteral("No filter lists found"));
}

void BlockerDashboard::refreshAllowlist()
{
    allowlist_->clear();
    for (const std::string& domain : ctx_.settings.blockerAllowlist) {
        auto* item = new QListWidgetItem(QString::fromStdString(domain));
        item->setData(Qt::UserRole, QString::fromStdString(domain));
        allowlist_->addItem(item);
    }
    removeAllowlistButton_->setEnabled(allowlist_->count() > 0);
    allowlistStatus_->setText(allowlist_->count() == 0 ? QStringLiteral("No sites on the allowlist.") : QString());
}

void BlockerDashboard::saveMyFilters()
{
    const QString path = myFiltersPath();
    const std::string text = myFilters_->toPlainText().toStdString();
    if (!util::writeFileAtomic(path.toStdString(), text)) {
        myFiltersStatus_->setText(QStringLiteral("Could not write %1.").arg(path));
        return;
    }
    ctx_.refreshAdblock(true);
    refreshLists();
    if (onBlockerChanged)
        onBlockerChanged(true);
    myFiltersStatus_->setText(QStringLiteral("Saved my-filters.txt and recompiled the rules."));
}
