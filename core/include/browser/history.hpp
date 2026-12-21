// Browsing history with full-text search and Top Sites ranking.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace browser {

struct HistoryEntry {
    std::string id;
    std::string url;
    std::string title;
    long long visitedAt = 0; // seconds since epoch
    int visitCount = 0;
};

struct SiteScore {
    std::string url;
    std::string title;
    double score = 0;
};

class HistoryStore {
public:
    // memoryOnly: nothing is written to disk (private browsing).
    explicit HistoryStore(std::string file = std::string(), bool memoryOnly = false);

    void load();
    void save() const;

    const HistoryEntry* addVisit(const std::string& url, const std::string& title, long long timestamp = 0);
    void updateTitle(const std::string& url, const std::string& title, long long timestamp = 0);
    std::vector<HistoryEntry> search(const std::string& query, std::size_t limit = 500) const;
    std::vector<HistoryEntry> recent(std::size_t limit) const;
    std::vector<SiteScore> topSites(std::size_t limit = 12) const;
    bool remove(const std::string& id);
    void clear();
    void prune(std::size_t maxEntries = 5000);
    std::size_t size() const { return entries_.size(); }
    const std::vector<HistoryEntry>& entries() const { return entries_; }

private:
    std::string file_;
    bool memoryOnly_ = false;
    std::vector<HistoryEntry> entries_;
    long long idCounter_ = 0;
};

} // namespace browser
