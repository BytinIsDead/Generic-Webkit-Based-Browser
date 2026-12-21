#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace browser {

namespace {
const long long kMergeWindowSeconds = 30 * 60;
}

HistoryStore::HistoryStore(std::string file, bool memoryOnly)
    : file_(std::move(file))
    , memoryOnly_(memoryOnly)
{
    if (!memoryOnly_ && !file_.empty())
        load();
}

void HistoryStore::load()
{
    entries_.clear();
    idCounter_ = 0;
    if (memoryOnly_ || file_.empty())
        return;
    std::string text;
    if (!util::readFile(file_, text))
        return;
    Json root = Json::parse(text);
    if (!root.isObject())
        return;
    idCounter_ = root.getInt("nextId", 0);
    Json itemArray = root.getArray("entries");
    for (const Json& item : itemArray.items()) {
        HistoryEntry entry;
        entry.id = item.getString("id");
        entry.url = item.getString("url");
        entry.title = item.getString("title");
        entry.visitedAt = item.getInt("visitedAt");
        entry.visitCount = static_cast<int>(item.getInt("visitCount", 1));
        if (entry.id.empty() || entry.url.empty())
            continue;
        entries_.push_back(std::move(entry));
    }
    for (const auto& entry : entries_) {
        if (util::startsWith(entry.id, "h")) {
            long long n = std::atoll(entry.id.c_str() + 1);
            if (n > idCounter_)
                idCounter_ = n;
        }
    }
}

void HistoryStore::save() const
{
    if (memoryOnly_ || file_.empty())
        return;
    Json root = Json::object();
    root["nextId"] = idCounter_;
    Json array = Json::array();
    for (const auto& entry : entries_) {
        Json item = Json::object();
        item["id"] = entry.id;
        item["url"] = entry.url;
        item["title"] = entry.title;
        item["visitedAt"] = entry.visitedAt;
        item["visitCount"] = entry.visitCount;
        array.push(std::move(item));
    }
    root["entries"] = std::move(array);
    util::writeFileAtomic(file_, root.dump(1));
}

const HistoryEntry* HistoryStore::addVisit(const std::string& url, const std::string& title, long long timestamp)
{
    if (!isBlockableScheme(url) && schemeFromUrl(url) != "file")
        return nullptr;
    if (isStartPageUrl(url))
        return nullptr;
    if (timestamp <= 0)
        timestamp = util::nowSeconds();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->url != url)
            continue;
        if (timestamp - it->visitedAt <= kMergeWindowSeconds && timestamp >= it->visitedAt) {
            it->visitedAt = timestamp;
            it->visitCount += 1;
            if (!title.empty())
                it->title = title;
            HistoryEntry updated = *it;
            entries_.erase(it);
            entries_.insert(entries_.begin(), updated);
            return &entries_.front();
        }
        break;
    }
    HistoryEntry entry;
    entry.id = "h" + std::to_string(++idCounter_);
    entry.url = url;
    entry.title = title;
    entry.visitedAt = timestamp;
    entry.visitCount = 1;
    entries_.insert(entries_.begin(), entry);
    return &entries_.front();
}

void HistoryStore::updateTitle(const std::string& url, const std::string& title, long long timestamp)
{
    if (title.empty() || isStartPageUrl(url))
        return;
    if (timestamp <= 0)
        timestamp = util::nowSeconds();
    for (auto& entry : entries_) {
        if (entry.url == url) {
            // Only rename recent entries (the title arrives shortly after the visit).
            if (timestamp - entry.visitedAt >= 0 && timestamp - entry.visitedAt <= 300) {
                entry.title = title;
                save();
            }
            return;
        }
    }
}

std::vector<HistoryEntry> HistoryStore::recent(std::size_t limit) const
{
    std::vector<HistoryEntry> result;
    for (const auto& entry : entries_) {
        if (result.size() >= limit)
            break;
        result.push_back(entry);
    }
    return result;
}

std::vector<HistoryEntry> HistoryStore::search(const std::string& query, std::size_t limit) const
{
    std::string trimmed = util::trim(query);
    if (trimmed.empty())
        return recent(limit);
    std::vector<std::string> tokens;
    for (const auto& token : util::split(util::toLower(trimmed), ' ')) {
        if (!token.empty())
            tokens.push_back(token);
    }
    std::vector<std::pair<double, const HistoryEntry*>> scored;
    for (const auto& entry : entries_) {
        std::string title = util::toLower(entry.title);
        std::string url = util::toLower(entry.url);
        bool allMatch = true;
        double score = 0;
        for (const auto& token : tokens) {
            bool inTitle = title.find(token) != std::string::npos;
            bool inUrl = url.find(token) != std::string::npos;
            if (!inTitle && !inUrl) {
                allMatch = false;
                break;
            }
            if (util::startsWith(title, token))
                score += 100;
            else if (inTitle)
                score += 60;
            if (inUrl)
                score += 20;
        }
        if (!allMatch)
            continue;
        // Favor recent and frequently visited pages.
        score += static_cast<double>(entry.visitCount) * 2.0;
        score += static_cast<double>(entry.visitedAt % 1000000) / 1e8;
        scored.emplace_back(score, &entry);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<HistoryEntry> result;
    for (const auto& item : scored) {
        if (result.size() >= limit)
            break;
        result.push_back(*item.second);
    }
    return result;
}

std::vector<SiteScore> HistoryStore::topSites(std::size_t limit) const
{
    struct Aggregate {
        double score = 0;
        long long latest = 0;
        std::string title;
    };
    std::map<std::string, Aggregate> byUrl;
    for (const auto& entry : entries_) {
        if (!util::startsWith(entry.url, "http://") && !util::startsWith(entry.url, "https://"))
            continue;
        Aggregate& agg = byUrl[entry.url];
        long long days = std::max(0LL, (util::nowSeconds() - entry.visitedAt) / 86400);
        double recency = 1.0 / (1.0 + static_cast<double>(days) * 0.15);
        agg.score += static_cast<double>(entry.visitCount) * recency;
        if (entry.visitedAt >= agg.latest) {
            agg.latest = entry.visitedAt;
            if (!entry.title.empty())
                agg.title = entry.title;
        }
    }
    std::vector<SiteScore> sites;
    for (const auto& pair : byUrl) {
        SiteScore site;
        site.url = pair.first;
        site.title = pair.second.title.empty() ? hostFromUrl(pair.first) : pair.second.title;
        site.score = pair.second.score;
        sites.push_back(std::move(site));
    }
    std::stable_sort(sites.begin(), sites.end(), [](const SiteScore& a, const SiteScore& b) { return a.score > b.score; });
    // Collapse sites from the same host so the grid shows a variety of sites.
    std::vector<SiteScore> result;
    std::set<std::string> hosts;
    for (const auto& site : sites) {
        std::string host = hostFromUrl(site.url);
        if (hosts.count(host))
            continue;
        hosts.insert(host);
        result.push_back(site);
        if (result.size() >= limit)
            break;
    }
    return result;
}

bool HistoryStore::remove(const std::string& id)
{
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->id == id) {
            entries_.erase(it);
            save();
            return true;
        }
    }
    return false;
}

void HistoryStore::clear()
{
    entries_.clear();
    save();
}

void HistoryStore::prune(std::size_t maxEntries)
{
    if (entries_.size() <= maxEntries)
        return;
    entries_.resize(maxEntries);
    save();
}

} // namespace browser
