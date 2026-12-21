#include "browser/autofill.hpp"
#include "browser/util.hpp"

namespace browser {

Json AutofillProfile::toJson() const
{
    Json json = Json::object();
    json["id"] = id;
    json["label"] = label;
    json["fullName"] = fullName;
    json["email"] = email;
    json["phone"] = phone;
    json["organization"] = organization;
    json["addressLine"] = addressLine;
    json["city"] = city;
    json["postalCode"] = postalCode;
    json["country"] = country;
    return json;
}

AutofillProfile AutofillProfile::fromJson(const Json& json)
{
    AutofillProfile p;
    p.id = json.getString("id");
    p.label = json.getString("label");
    p.fullName = json.getString("fullName");
    p.email = json.getString("email");
    p.phone = json.getString("phone");
    p.organization = json.getString("organization");
    p.addressLine = json.getString("addressLine");
    p.city = json.getString("city");
    p.postalCode = json.getString("postalCode");
    p.country = json.getString("country");
    return p;
}

AutofillStore::AutofillStore(std::string file, bool memoryOnly)
    : file_(std::move(file))
    , memoryOnly_(memoryOnly)
{
    if (!memoryOnly_ && !file_.empty())
        load();
}

void AutofillStore::load()
{
    profiles_.clear();
    defaultProfileId_.clear();
    idCounter_ = 0;
    std::string text;
    if (memoryOnly_ || file_.empty() || !util::readFile(file_, text))
        return;
    Json root = Json::parse(text);
    if (!root.isObject())
        return;
    idCounter_ = root.getInt("nextId", 0);
    defaultProfileId_ = root.getString("defaultProfileId");
    Json nodeArray = root.getArray("profiles");
    for (const Json& node : nodeArray.items()) {
        AutofillProfile p = AutofillProfile::fromJson(node);
        if (p.id.empty())
            continue;
        profiles_.push_back(std::move(p));
    }
    if (!find(defaultProfileId_))
        defaultProfileId_ = profiles_.empty() ? std::string() : profiles_.front().id;
}

void AutofillStore::save() const
{
    if (memoryOnly_ || file_.empty())
        return;
    Json root = Json::object();
    root["nextId"] = idCounter_;
    root["defaultProfileId"] = defaultProfileId_;
    Json array = Json::array();
    for (const auto& p : profiles_)
        array.push(p.toJson());
    root["profiles"] = std::move(array);
    util::writeFileAtomic(file_, root.dump(1));
}

const AutofillProfile* AutofillStore::find(const std::string& id) const
{
    for (const auto& p : profiles_) {
        if (p.id == id)
            return &p;
    }
    return nullptr;
}

std::string AutofillStore::addProfile(const AutofillProfile& profile)
{
    AutofillProfile p = profile;
    p.id = "af" + std::to_string(++idCounter_);
    if (p.label.empty())
        p.label = "Personal";
    if (defaultProfileId_.empty())
        defaultProfileId_ = p.id;
    profiles_.push_back(p);
    save();
    return p.id;
}

bool AutofillStore::updateProfile(const AutofillProfile& profile)
{
    for (auto& p : profiles_) {
        if (p.id == profile.id) {
            p = profile;
            if (p.label.empty())
                p.label = "Personal";
            save();
            return true;
        }
    }
    return false;
}

bool AutofillStore::removeProfile(const std::string& id)
{
    for (auto it = profiles_.begin(); it != profiles_.end(); ++it) {
        if (it->id == id) {
            profiles_.erase(it);
            if (defaultProfileId_ == id)
                defaultProfileId_ = profiles_.empty() ? std::string() : profiles_.front().id;
            save();
            return true;
        }
    }
    return false;
}

void AutofillStore::setDefaultProfile(const std::string& id)
{
    if (find(id)) {
        defaultProfileId_ = id;
        save();
    }
}

const AutofillProfile* AutofillStore::defaultProfile() const
{
    const AutofillProfile* p = find(defaultProfileId_);
    if (p)
        return p;
    return profiles_.empty() ? nullptr : &profiles_.front();
}

} // namespace browser
