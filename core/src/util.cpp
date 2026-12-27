#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace browser {
namespace util {

std::string trim(const std::string& value)
{
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])))
        --end;
    return value.substr(begin, end - begin);
}

std::string toLower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string toUpper(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return value;
}

bool startsWith(const std::string& value, const std::string& prefix)
{
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

bool endsWith(const std::string& value, const std::string& suffix)
{
    return value.size() >= suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool containsIgnoreCase(const std::string& haystack, const std::string& needle)
{
    if (needle.empty())
        return true;
    return toLower(haystack).find(toLower(needle)) != std::string::npos;
}

std::string replaceAll(std::string value, const std::string& from, const std::string& to)
{
    if (from.empty())
        return value;
    std::size_t pos = 0;
    while ((pos = value.find(from, pos)) != std::string::npos) {
        value.replace(pos, from.size(), to);
        pos += to.size();
    }
    return value;
}

std::vector<std::string> split(const std::string& value, char separator)
{
    std::vector<std::string> parts;
    std::string current;
    for (char c : value) {
        if (c == separator) {
            parts.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    parts.push_back(current);
    return parts;
}

std::string join(const std::vector<std::string>& parts, const std::string& separator)
{
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i)
            out += separator;
        out += parts[i];
    }
    return out;
}

std::string urlEncode(const std::string& value)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string htmlEscape(const std::string& value)
{
    std::string out;
    out.reserve(value.size() + 16);
    for (char c : value) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out.push_back(c);
        }
    }
    return out;
}

std::string jsString(const std::string& value)
{
    std::string out = "\"";
    for (unsigned char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '<': out += "\\u003c"; break; // keeps "</script>" harmless in inline HTML
        case '>': out += "\\u003e"; break;
        case '&': out += "\\u0026"; break;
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
    return out;
}

std::string base64Encode(const std::string& value)
{
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((value.size() + 2) / 3) * 4);
    int bits = 0;
    unsigned int buffer = 0;
    for (unsigned char c : value) {
        buffer = (buffer << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(table[(buffer >> bits) & 0x3F]);
        }
    }
    if (bits > 0) {
        out.push_back(table[(buffer << (6 - bits)) & 0x3F]);
        while (out.size() % 4)
            out.push_back('=');
    }
    return out;
}

std::string dataUrl(const std::string& mime, const std::string& bytes)
{
    return "data:" + mime + ";base64," + base64Encode(bytes);
}

long long nowMillis()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

long long nowSeconds()
{
    return nowMillis() / 1000;
}

bool readFile(const std::string& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool ensureDir(const std::string& path)
{
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec || std::filesystem::is_directory(path);
}

bool writeFileAtomic(const std::string& path, const std::string& content)
{
    std::error_code ec;
    std::filesystem::path target(path);
    if (target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), ec);
    std::string temp = path + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out)
            return false;
    }
    std::filesystem::rename(temp, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        ec.clear();
        std::filesystem::rename(temp, target, ec);
    }
    return !ec;
}

bool fileExists(const std::string& path)
{
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::string pathJoin(const std::string& a, const std::string& b)
{
    if (a.empty())
        return b;
    if (b.empty())
        return a;
    if (b.front() == '/' || (b.size() > 1 && b[1] == ':'))
        return b;
    if (a.back() == '/' || a.back() == '\\')
        return a + b;
    return a + "/" + b;
}

std::string dirName(const std::string& path)
{
    return std::filesystem::path(path).parent_path().generic_string();
}

std::string baseName(const std::string& path)
{
    return std::filesystem::path(path).filename().generic_string();
}

std::string extensionOf(const std::string& path)
{
    std::string name = baseName(path);
    auto dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0)
        return std::string();
    return toLower(name.substr(dot + 1));
}

std::string getEnv(const std::string& name)
{
    const char* value = std::getenv(name.c_str());
    return value ? std::string(value) : std::string();
}

std::vector<EnvSetting> jscTuningEnv()
{
    // Half of the JavaScriptCore defaults (the values JSC_jitPolicyScale=0.5 produces on
    // platforms whose environment path marks options as overridden). On Windows the
    // environment path assigns an option without marking it overridden, so
    // notifyOptionsChanged() would not run scaleJITPolicy() for JSC_jitPolicyScale; the
    // threshold options are set directly so JavaScript (Baseline/DFG/FTL) and WebAssembly
    // (BBQ/OMG) tier up with half as many executions.
    return {
        { "JSC_thresholdForJITAfterWarmUp", "250" },
        { "JSC_thresholdForJITSoon", "50" },
        { "JSC_thresholdForOptimizeAfterWarmUp", "500" },
        { "JSC_thresholdForOptimizeAfterLongWarmUp", "500" },
        { "JSC_thresholdForOptimizeSoon", "500" },
        { "JSC_thresholdForFTLOptimizeAfterWarmUp", "32000" },
        { "JSC_thresholdForFTLOptimizeSoon", "500" },
        { "JSC_thresholdForBBQOptimizeAfterWarmUp", "50" },
        { "JSC_thresholdForBBQOptimizeSoon", "25" },
        { "JSC_thresholdForOMGOptimizeAfterWarmUp", "12500" },
        { "JSC_thresholdForOMGOptimizeSoon", "125" },
    };
}

#if defined(_WIN32)
namespace {

std::wstring widenEnv(const std::string& value)
{
    if (value.empty())
        return std::wstring();
    int length = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0)
        return std::wstring();
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), &wide[0], length);
    return wide;
}

bool envVarIsSet(const std::string& name)
{
    const std::wstring wideName = widenEnv(name);
    if (wideName.empty())
        return false;
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
    return length > 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}

bool setEnvVar(const std::string& name, const std::string& value)
{
    const std::wstring wideName = widenEnv(name);
    if (wideName.empty())
        return false;
    const std::wstring wideValue = widenEnv(value);
    return SetEnvironmentVariableW(wideName.c_str(), wideValue.c_str()) != 0;
}

} // namespace
#endif

std::size_t applyJscTuningEnv()
{
    std::size_t applied = 0;
    for (const EnvSetting& setting : jscTuningEnv()) {
#if defined(_WIN32)
        if (envVarIsSet(setting.name))
            continue;
        if (setEnvVar(setting.name, setting.value))
            ++applied;
#else
        if (std::getenv(setting.name.c_str()))
            continue;
        if (::setenv(setting.name.c_str(), setting.value.c_str(), 1) == 0)
            ++applied;
#endif
    }
    return applied;
}

namespace {

// -1 = not set, 0 = forced off (GWB_LOW_END=0), 1 = forced on (GWB_LOW_END=1).
int lowEndOverride()
{
    const std::string value = toLower(trim(getEnv("GWB_LOW_END")));
    if (value == "1" || value == "true" || value == "yes" || value == "on")
        return 1;
    if (value == "0" || value == "false" || value == "no" || value == "off")
        return 0;
    return -1;
}

} // namespace

HardwareInfo hardwareInfo()
{
    // Checked once; the machine's RAM and core count do not change while the browser runs.
    static const HardwareInfo detected = []() {
        HardwareInfo info;
#if defined(_WIN32)
        MEMORYSTATUSEX status;
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status))
            info.memoryBytes = status.ullTotalPhys;
        SYSTEM_INFO systemInfo;
        GetSystemInfo(&systemInfo);
        if (systemInfo.dwNumberOfProcessors > 0)
            info.cpuCount = systemInfo.dwNumberOfProcessors;
#elif defined(__APPLE__)
        unsigned long long memory = 0;
        size_t size = sizeof(memory);
        if (sysctlbyname("hw.memsize", &memory, &size, nullptr, 0) == 0)
            info.memoryBytes = memory;
        int cpus = 0;
        size = sizeof(cpus);
        if (sysctlbyname("hw.ncpu", &cpus, &size, nullptr, 0) == 0 && cpus > 0)
            info.cpuCount = static_cast<unsigned int>(cpus);
#else
        // POSIX: works on Linux, the BSDs, illumos/Solaris and other Unix systems.
        long pages = sysconf(_SC_PHYS_PAGES);
        long pageSize = sysconf(_SC_PAGESIZE);
        if (pages > 0 && pageSize > 0)
            info.memoryBytes = static_cast<unsigned long long>(pages) * static_cast<unsigned long long>(pageSize);
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        if (cpus > 0)
            info.cpuCount = static_cast<unsigned int>(cpus);
#endif
        return info;
    }();
    return detected;
}

bool tabUnloadLowHardware(unsigned int cpuCount, unsigned long long memoryBytes)
{
    const unsigned long long fourGiB = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    if (cpuCount > 0 && cpuCount < 2)
        return true;
    if (memoryBytes > 0 && memoryBytes <= fourGiB)
        return true;
    return false;
}

bool tabUnloadLowHardware()
{
    const int overrideValue = lowEndOverride();
    if (overrideValue >= 0)
        return overrideValue == 1;
    const HardwareInfo info = hardwareInfo();
    return tabUnloadLowHardware(info.cpuCount, info.memoryBytes);
}

bool lowEndDevice()
{
    const int overrideValue = lowEndOverride();
    if (overrideValue >= 0)
        return overrideValue == 1;
    const HardwareInfo info = hardwareInfo();
    const unsigned long long fourGiB = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    if (info.memoryBytes > 0 && info.memoryBytes <= fourGiB)
        return true;
    if (info.cpuCount > 0 && info.cpuCount <= 2)
        return true;
    return false;
}

std::string sanitizeFilename(const std::string& name)
{
    std::string out;
    for (unsigned char c : name) {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    out = trim(out);
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();
    if (out.empty())
        out = "download";
    if (out.size() > 180)
        out.resize(180);
    return out;
}

std::string randomHex(std::size_t bytes)
{
    std::random_device device;
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i) {
        unsigned value = device() & 0xffu;
        out.push_back(digits[value >> 4]);
        out.push_back(digits[value & 0x0fu]);
    }
    return out;
}

std::string fnv1aHex(const std::string& value)
{
    unsigned long long hash = 1469598103934665603ULL;
    for (unsigned char c : value) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", hash);
    return buf;
}

std::string formatBytes(long long bytes)
{
    if (bytes < 0)
        return "";
    static const char* units[] = { "B", "KB", "MB", "GB", "TB" };
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    char buf[32];
    if (unit == 0)
        std::snprintf(buf, sizeof(buf), "%lld %s", bytes, units[unit]);
    else
        std::snprintf(buf, sizeof(buf), "%.1f %s", value, units[unit]);
    return buf;
}

std::string mimeTypeForExtension(const std::string& extension)
{
    std::string ext = toLower(extension);
    if (ext == "html" || ext == "htm") return "text/html";
    if (ext == "js" || ext == "mjs") return "text/javascript";
    if (ext == "css") return "text/css";
    if (ext == "json") return "application/json";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "gif") return "image/gif";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "webp") return "image/webp";
    if (ext == "ico") return "image/x-icon";
    if (ext == "woff") return "font/woff";
    if (ext == "woff2") return "font/woff2";
    if (ext == "txt") return "text/plain";
    if (ext == "wasm") return "application/wasm";
    return "application/octet-stream";
}

std::string normalizeWhitespace(const std::string& value)
{
    std::string out;
    bool inSpace = false;
    for (unsigned char c : value) {
        if (std::isspace(c)) {
            inSpace = true;
        } else {
            if (inSpace && !out.empty())
                out.push_back(' ');
            inSpace = false;
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

} // namespace util
} // namespace browser
