// Firefox cookie import (cookies.sqlite reader) and cookie helpers shared by all platforms.
//
// The reader is a small read-only SQLite file reader: it understands table B-trees, overflow
// pages and WAL files, so cookies.sqlite can be read while Firefox is running (Firefox keeps
// recent changes in cookies.sqlite-wal until it checkpoints).
#pragma once

#include <string>
#include <vector>

namespace browser {

struct ImportedCookie {
    std::string name;
    std::string value;
    std::string domain; // leading "." means a domain cookie (sent to subdomains too)
    std::string path;
    long long expiry = 0; // Unix time in seconds; 0 or less means a session cookie
    bool secure = false;
    bool httpOnly = false;
    int sameSite = 0; // 0 = none/unset, 1 = lax, 2 = strict
};

struct FirefoxCookieImportResult {
    bool ok = false;
    std::string error;
    std::vector<ImportedCookie> cookies;
    std::size_t skipped = 0;
};

// Reads the moz_cookies table from a Firefox cookies.sqlite file (and its -wal file when present).
FirefoxCookieImportResult readFirefoxCookiesFile(const std::string& path);

// Best-effort list of existing Firefox cookies.sqlite files (newest profile first).
std::vector<std::string> findFirefoxCookieFiles();

} // namespace browser
