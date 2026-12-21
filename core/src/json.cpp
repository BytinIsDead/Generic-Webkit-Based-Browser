#include "browser/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace browser {

namespace {
const std::string kEmptyString;

void appendUtf8(std::string& out, unsigned int cp)
{
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

void dumpString(std::string& out, const std::string& s)
{
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
}

void dumpValue(std::string& out, const Json& value, int indent, int depth)
{
    auto newline = [&](int d) {
        if (indent < 0)
            return;
        out.push_back('\n');
        out.append(static_cast<std::size_t>(indent * d), ' ');
    };
    switch (value.type()) {
    case Json::Type::Null:
        out += "null";
        break;
    case Json::Type::Bool:
        out += value.asBool() ? "true" : "false";
        break;
    case Json::Type::Number: {
        double n = value.asDouble();
        if (std::isnan(n) || std::isinf(n)) {
            out += "null";
            break;
        }
        if (n == std::floor(n) && std::fabs(n) < 1e15) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(n));
            out += buf;
        } else {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "%.17g", n);
            out += buf;
        }
        break;
    }
    case Json::Type::String:
        dumpString(out, value.asString());
        break;
    case Json::Type::Array: {
        const auto& items = value.items();
        if (items.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i)
                out.push_back(',');
            newline(depth + 1);
            dumpValue(out, items[i], indent, depth + 1);
        }
        newline(depth);
        out.push_back(']');
        break;
    }
    case Json::Type::Object: {
        const auto& members = value.members();
        if (members.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        bool first = true;
        for (const auto& member : members) {
            if (!first)
                out.push_back(',');
            first = false;
            newline(depth + 1);
            dumpString(out, member.first);
            out.push_back(':');
            if (indent >= 0)
                out.push_back(' ');
            dumpValue(out, member.second, indent, depth + 1);
        }
        newline(depth);
        out.push_back('}');
        break;
    }
    }
}

class Parser {
public:
    Parser(const std::string& text, int maxDepth)
        : text_(text)
        , maxDepth_(maxDepth)
    {
    }

    bool parse(Json& out, std::string& error)
    {
        skipWhitespace();
        if (!parseValue(out, 0)) {
            error = error_ + " at offset " + std::to_string(pos_);
            return false;
        }
        skipWhitespace();
        if (pos_ != text_.size()) {
            error = "Unexpected trailing characters at offset " + std::to_string(pos_);
            return false;
        }
        return true;
    }

private:
    bool fail(const std::string& message)
    {
        if (error_.empty())
            error_ = message;
        return false;
    }

    void skipWhitespace()
    {
        while (pos_ < text_.size()) {
            char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
                ++pos_;
            else
                break;
        }
    }

    bool parseValue(Json& out, int depth)
    {
        if (depth > maxDepth_)
            return fail("JSON nesting too deep");
        if (pos_ >= text_.size())
            return fail("Unexpected end of input");
        char c = text_[pos_];
        switch (c) {
        case '{': return parseObject(out, depth);
        case '[': return parseArray(out, depth);
        case '"': {
            std::string s;
            if (!parseString(s))
                return false;
            out = Json(std::move(s));
            return true;
        }
        case 't':
            if (text_.compare(pos_, 4, "true") == 0) {
                pos_ += 4;
                out = Json(true);
                return true;
            }
            return fail("Invalid literal");
        case 'f':
            if (text_.compare(pos_, 5, "false") == 0) {
                pos_ += 5;
                out = Json(false);
                return true;
            }
            return fail("Invalid literal");
        case 'n':
            if (text_.compare(pos_, 4, "null") == 0) {
                pos_ += 4;
                out = Json();
                return true;
            }
            return fail("Invalid literal");
        default:
            return parseNumber(out);
        }
    }

    bool parseObject(Json& out, int depth)
    {
        ++pos_; // {
        out = Json::object();
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skipWhitespace();
            if (pos_ >= text_.size() || text_[pos_] != '"')
                return fail("Expected object key");
            std::string key;
            if (!parseString(key))
                return false;
            skipWhitespace();
            if (pos_ >= text_.size() || text_[pos_] != ':')
                return fail("Expected ':' after object key");
            ++pos_;
            skipWhitespace();
            Json value;
            if (!parseValue(value, depth + 1))
                return false;
            out.set(key, std::move(value));
            skipWhitespace();
            if (pos_ >= text_.size())
                return fail("Unterminated object");
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return fail("Expected ',' or '}' in object");
        }
    }

    bool parseArray(Json& out, int depth)
    {
        ++pos_; // [
        out = Json::array();
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            skipWhitespace();
            Json value;
            if (!parseValue(value, depth + 1))
                return false;
            out.push(std::move(value));
            skipWhitespace();
            if (pos_ >= text_.size())
                return fail("Unterminated array");
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return fail("Expected ',' or ']' in array");
        }
    }

    bool parseHex4(unsigned int& value)
    {
        if (pos_ + 4 > text_.size())
            return fail("Truncated \\u escape");
        value = 0;
        for (int i = 0; i < 4; ++i) {
            char c = text_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9')
                value |= static_cast<unsigned int>(c - '0');
            else if (c >= 'a' && c <= 'f')
                value |= static_cast<unsigned int>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                value |= static_cast<unsigned int>(c - 'A' + 10);
            else
                return fail("Invalid \\u escape");
        }
        return true;
    }

    bool parseString(std::string& out)
    {
        ++pos_; // opening quote
        out.clear();
        while (pos_ < text_.size()) {
            unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"')
                return true;
            if (c == '\\') {
                if (pos_ >= text_.size())
                    return fail("Unterminated escape");
                char e = text_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (!parseHex4(cp))
                        return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 <= text_.size() && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            unsigned int low = 0;
                            if (!parseHex4(low))
                                return false;
                            if (low >= 0xDC00 && low <= 0xDFFF)
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            else
                                cp = 0xFFFD;
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("Invalid escape sequence");
                }
            } else if (c < 0x20) {
                return fail("Unescaped control character in string");
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return fail("Unterminated string");
    }

    bool parseNumber(Json& out)
    {
        std::size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-')
            ++pos_;
        if (pos_ >= text_.size())
            return fail("Invalid number");
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
                ++pos_;
        } else {
            return fail("Unexpected character");
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9')
                return fail("Invalid number fraction");
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
                ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-'))
                ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9')
                return fail("Invalid number exponent");
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
                ++pos_;
        }
        out = Json(std::strtod(text_.substr(start, pos_ - start).c_str(), nullptr));
        return true;
    }

    const std::string& text_;
    int maxDepth_;
    std::size_t pos_ = 0;
    std::string error_;
};

} // namespace

Json::Json() = default;
Json::Json(std::nullptr_t) { }
Json::Json(bool value)
    : type_(Type::Bool)
    , bool_(value)
{
}
Json::Json(int value)
    : type_(Type::Number)
    , number_(value)
{
}
Json::Json(unsigned value)
    : type_(Type::Number)
    , number_(value)
{
}
Json::Json(long value)
    : type_(Type::Number)
    , number_(static_cast<double>(value))
{
}
Json::Json(long long value)
    : type_(Type::Number)
    , number_(static_cast<double>(value))
{
}
Json::Json(unsigned long long value)
    : type_(Type::Number)
    , number_(static_cast<double>(value))
{
}
Json::Json(double value)
    : type_(Type::Number)
    , number_(value)
{
}
Json::Json(const char* value)
    : type_(Type::String)
    , string_(value ? value : "")
{
}
Json::Json(const std::string& value)
    : type_(Type::String)
    , string_(value)
{
}
Json::Json(std::string&& value)
    : type_(Type::String)
    , string_(std::move(value))
{
}

Json Json::object()
{
    Json j;
    j.type_ = Type::Object;
    return j;
}

Json Json::array()
{
    Json j;
    j.type_ = Type::Array;
    return j;
}

Json Json::parse(const std::string& text, std::string* error, int maxDepth)
{
    Parser parser(text, maxDepth);
    Json out;
    std::string message;
    if (!parser.parse(out, message)) {
        if (error)
            *error = message;
        return Json();
    }
    return out;
}

bool Json::asBool(bool fallback) const
{
    if (type_ == Type::Bool)
        return bool_;
    if (type_ == Type::Number)
        return number_ != 0.0;
    return fallback;
}

long long Json::asInt(long long fallback) const
{
    if (type_ == Type::Number)
        return static_cast<long long>(number_);
    if (type_ == Type::Bool)
        return bool_ ? 1 : 0;
    return fallback;
}

double Json::asDouble(double fallback) const
{
    if (type_ == Type::Number)
        return number_;
    return fallback;
}

const std::string& Json::asString() const
{
    return type_ == Type::String ? string_ : kEmptyString;
}

std::string Json::str(const std::string& fallback) const
{
    return type_ == Type::String ? string_ : fallback;
}

std::size_t Json::size() const
{
    if (type_ == Type::Array)
        return array_.size();
    if (type_ == Type::Object)
        return object_.size();
    return 0;
}

bool Json::contains(const std::string& key) const
{
    if (type_ != Type::Object)
        return false;
    for (const auto& member : object_) {
        if (member.first == key)
            return true;
    }
    return false;
}

Json& Json::operator[](const std::string& key)
{
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& member : object_) {
        if (member.first == key)
            return member.second;
    }
    object_.emplace_back(key, Json());
    return object_.back().second;
}

const Json& Json::at(const std::string& key) const
{
    static const Json nullValue;
    if (type_ == Type::Object) {
        for (const auto& member : object_) {
            if (member.first == key)
                return member.second;
        }
    }
    return nullValue;
}

Json Json::at(const std::string& key, const Json& fallback) const
{
    if (type_ == Type::Object) {
        for (const auto& member : object_) {
            if (member.first == key)
                return member.second;
        }
    }
    return fallback;
}

std::string Json::getString(const std::string& key, const std::string& fallback) const
{
    const Json& v = at(key);
    return v.isString() ? v.asString() : fallback;
}

bool Json::getBool(const std::string& key, bool fallback) const
{
    const Json& v = at(key);
    return v.isBool() ? v.asBool() : (v.isNumber() ? v.asBool() : fallback);
}

long long Json::getInt(const std::string& key, long long fallback) const
{
    const Json& v = at(key);
    return v.isNumber() ? v.asInt() : fallback;
}

double Json::getDouble(const std::string& key, double fallback) const
{
    const Json& v = at(key);
    return v.isNumber() ? v.asDouble() : fallback;
}

Json Json::getArray(const std::string& key) const
{
    const Json& v = at(key);
    return v.isArray() ? v : Json::array();
}

void Json::set(const std::string& key, Json value)
{
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& member : object_) {
        if (member.first == key) {
            member.second = std::move(value);
            return;
        }
    }
    object_.emplace_back(key, std::move(value));
}

bool Json::erase(const std::string& key)
{
    for (auto it = object_.begin(); it != object_.end(); ++it) {
        if (it->first == key) {
            object_.erase(it);
            return true;
        }
    }
    return false;
}

Json& Json::operator[](std::size_t index)
{
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    if (index >= array_.size())
        array_.resize(index + 1);
    return array_[index];
}

const Json& Json::at(std::size_t index) const
{
    static const Json nullValue;
    if (type_ == Type::Array && index < array_.size())
        return array_[index];
    return nullValue;
}

void Json::push(Json value)
{
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    array_.push_back(std::move(value));
}

std::vector<std::string> Json::keys() const
{
    std::vector<std::string> result;
    for (const auto& member : object_)
        result.push_back(member.first);
    return result;
}

std::string Json::dump(int indent) const
{
    std::string out;
    dumpValue(out, *this, indent, 0);
    return out;
}

bool Json::operator==(const Json& other) const
{
    if (type_ != other.type_)
        return false;
    switch (type_) {
    case Type::Null: return true;
    case Type::Bool: return bool_ == other.bool_;
    case Type::Number: return number_ == other.number_;
    case Type::String: return string_ == other.string_;
    case Type::Array: return array_ == other.array_;
    case Type::Object:
        if (object_.size() != other.object_.size())
            return false;
        for (const auto& member : object_) {
            if (!other.contains(member.first) || other.at(member.first) != member.second)
                return false;
        }
        return true;
    }
    return false;
}

} // namespace browser
