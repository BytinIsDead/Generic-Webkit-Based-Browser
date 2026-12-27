// Small string, file and time helpers shared by the browser core.
#pragma once

#include <string>
#include <vector>

namespace browser {
namespace util {

std::string trim(const std::string& value);
std::string toLower(std::string value);
std::string toUpper(std::string value);
bool startsWith(const std::string& value, const std::string& prefix);
bool endsWith(const std::string& value, const std::string& suffix);
bool containsIgnoreCase(const std::string& haystack, const std::string& needle);
std::string replaceAll(std::string value, const std::string& from, const std::string& to);
std::vector<std::string> split(const std::string& value, char separator);
std::string join(const std::vector<std::string>& parts, const std::string& separator);

std::string urlEncode(const std::string& value);
std::string htmlEscape(const std::string& value);
std::string jsString(const std::string& value);
std::string base64Encode(const std::string& value);
std::string dataUrl(const std::string& mime, const std::string& bytes);

long long nowMillis();
long long nowSeconds();

bool readFile(const std::string& path, std::string& out);
bool writeFileAtomic(const std::string& path, const std::string& content);
bool fileExists(const std::string& path);
bool ensureDir(const std::string& path);
std::string pathJoin(const std::string& a, const std::string& b);
std::string dirName(const std::string& path);
std::string baseName(const std::string& path);
std::string extensionOf(const std::string& path);
std::string getEnv(const std::string& name);
// JavaScriptCore tier-up tuning values (JSC_*) that the Windows frontend sets before the
// first web view is created, so they are inherited by the WebKit web process. jscTuningEnv()
// lists the 11 JSC_thresholdFor* options at half of their JSC defaults; applyJscTuningEnv()
// sets only variables that are not already in the environment (a user's JSC_* value wins)
// and returns how many it set.
struct EnvSetting {
    std::string name;
    std::string value;
};
std::vector<EnvSetting> jscTuningEnv();
std::size_t applyJscTuningEnv();
struct HardwareInfo {
    unsigned int cpuCount = 0;          // logical processors; 0 when unknown
    unsigned long long memoryBytes = 0; // total physical RAM; 0 when unknown
};
// Logical processor count and total physical RAM, detected once per process.
HardwareInfo hardwareInfo();
// Tab unloading threshold: true when the machine has fewer than 2 CPU cores or 4 GB of RAM
// or less. GWB_LOW_END=1 forces true and GWB_LOW_END=0 forces false.
bool tabUnloadLowHardware(unsigned int cpuCount, unsigned long long memoryBytes);
bool tabUnloadLowHardware();
// True on low-end machines: 4 GB of RAM or less, or two CPU cores or fewer. The GWB_LOW_END
// environment variable (1/0) overrides the detection.
bool lowEndDevice();
std::string sanitizeFilename(const std::string& name);
std::string fnv1aHex(const std::string& value);
// Cryptographically seeded random bytes as lowercase hex (used for extension capability tokens).
std::string randomHex(std::size_t bytes);
std::string formatBytes(long long bytes);
std::string mimeTypeForExtension(const std::string& extension);
std::string normalizeWhitespace(const std::string& value);

} // namespace util
} // namespace browser
