// Minimal JSON value type used by the shared browser core (no external dependencies).
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace browser {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json();
    Json(std::nullptr_t);
    Json(bool value);
    Json(int value);
    Json(unsigned value);
    Json(long value);
    Json(long long value);
    Json(unsigned long long value);
    Json(double value);
    Json(const char* value);
    Json(const std::string& value);
    Json(std::string&& value);

    static Json object();
    static Json array();
    static Json parse(const std::string& text, std::string* error = nullptr, int maxDepth = 128);

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool fallback = false) const;
    long long asInt(long long fallback = 0) const;
    double asDouble(double fallback = 0.0) const;
    const std::string& asString() const;
    std::string str(const std::string& fallback = std::string()) const;

    std::size_t size() const;

    bool contains(const std::string& key) const;
    // Object access. operator[] inserts a null member when the key is missing.
    Json& operator[](const std::string& key);
    const Json& at(const std::string& key) const;
    Json at(const std::string& key, const Json& fallback) const;
    std::string getString(const std::string& key, const std::string& fallback = std::string()) const;
    bool getBool(const std::string& key, bool fallback = false) const;
    long long getInt(const std::string& key, long long fallback = 0) const;
    double getDouble(const std::string& key, double fallback = 0.0) const;
    Json getArray(const std::string& key) const;
    void set(const std::string& key, Json value);
    bool erase(const std::string& key);

    // Array access.
    Json& operator[](std::size_t index);
    const Json& at(std::size_t index) const;
    void push(Json value);
    void push(const std::string& value) { push(Json(value)); }

    const Array& items() const { return array_; }
    Array& items() { return array_; }
    const Object& members() const { return object_; }
    Object& members() { return object_; }
    std::vector<std::string> keys() const;

    std::string dump(int indent = -1) const;
    bool operator==(const Json& other) const;
    bool operator!=(const Json& other) const { return !(*this == other); }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

} // namespace browser
