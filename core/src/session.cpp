#include "browser/session.hpp"
#include "browser/json.hpp"
#include "browser/util.hpp"

#include <algorithm>

namespace browser {

SessionStore::SessionStore(std::string file, bool memoryOnly)
    : file_(std::move(file))
    , memoryOnly_(memoryOnly)
{
    if (!memoryOnly_ && !file_.empty())
        load();
}

void SessionStore::load()
{
    tabs_.clear();
    activeIndex_ = 0;
    hasSaved_ = false;
    std::string text;
    if (memoryOnly_ || file_.empty() || !util::readFile(file_, text))
        return;
    Json root = Json::parse(text);
    if (!root.isObject())
        return;
    Json nodeArray = root.getArray("tabs");
    for (const Json& node : nodeArray.items()) {
        SessionTab tab;
        tab.url = node.getString("url");
        tab.title = node.getString("title");
        tab.privateMode = node.getBool("privateMode");
        if (tab.url.empty() || tab.privateMode)
            continue;
        tabs_.push_back(std::move(tab));
    }
    activeIndex_ = static_cast<int>(root.getInt("activeIndex", 0));
    if (activeIndex_ < 0 || activeIndex_ >= static_cast<int>(tabs_.size()))
        activeIndex_ = tabs_.empty() ? 0 : static_cast<int>(tabs_.size()) - 1;
    hasSaved_ = !tabs_.empty();
}

void SessionStore::save(const std::vector<SessionTab>& tabs, int activeIndex) const
{
    if (memoryOnly_ || file_.empty())
        return;
    Json root = Json::object();
    Json array = Json::array();
    int active = 0;
    int persistedIndex = 0;
    for (std::size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].privateMode || tabs[i].url.empty())
            continue;
        Json node = Json::object();
        node["url"] = tabs[i].url;
        node["title"] = tabs[i].title;
        node["privateMode"] = false;
        array.push(std::move(node));
        if (static_cast<int>(i) == activeIndex)
            active = persistedIndex;
        ++persistedIndex;
    }
    // If the active tab was private, fall back to the first persisted tab.
    if (activeIndex >= 0 && activeIndex < static_cast<int>(tabs.size()) && tabs[activeIndex].privateMode)
        active = 0;
    root["tabs"] = std::move(array);
    root["activeIndex"] = active;
    util::writeFileAtomic(file_, root.dump(1));
}

void SessionStore::clear()
{
    tabs_.clear();
    activeIndex_ = 0;
    hasSaved_ = false;
    if (!memoryOnly_ && !file_.empty()) {
        Json root = Json::object();
        root["tabs"] = Json::array();
        root["activeIndex"] = 0;
        util::writeFileAtomic(file_, root.dump(1));
    }
}

} // namespace browser
