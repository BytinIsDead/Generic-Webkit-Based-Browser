#include "browser/cookies.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

namespace browser {

namespace {

constexpr std::size_t kMaxPageSize = 65536;
constexpr std::size_t kMaxTreeDepth = 64;
constexpr std::size_t kMaxChainLength = 1000000;

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    in.seekg(0, std::ios::end);
    std::streamoff size = in.tellg();
    if (size < 0)
        return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (size > 0)
        in.read(reinterpret_cast<char*>(out.data()), size);
    return in.good() || in.eof();
}

uint16_t readBe16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readBe32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

int64_t readSignedBe(const uint8_t* p, std::size_t length)
{
    uint64_t value = 0;
    for (std::size_t i = 0; i < length; ++i)
        value = (value << 8) | p[i];
    if (length < 8 && length > 0 && (p[0] & 0x80))
        value |= (~0ULL) << (length * 8);
    return static_cast<int64_t>(value);
}

bool readVarint(const uint8_t* data, std::size_t length, std::size_t& pos, uint64_t& value)
{
    value = 0;
    for (int i = 0; i < 9; ++i) {
        if (pos >= length)
            return false;
        uint8_t byte = data[pos++];
        if (i == 8) {
            value = (value << 8) | byte;
            return true;
        }
        value = (value << 7) | (byte & 0x7f);
        if ((byte & 0x80) == 0)
            return true;
    }
    return true;
}

void appendUtf8(std::string& out, uint32_t codePoint)
{
    if (codePoint <= 0x7f) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else if (codePoint <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else if (codePoint <= 0x10ffff) {
        out.push_back(static_cast<char>(0xf0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    }
}

std::string decodeUtf16(const uint8_t* data, std::size_t length, bool bigEndian)
{
    std::string out;
    std::size_t count = length / 2;
    for (std::size_t i = 0; i < count; ++i) {
        uint16_t unit = bigEndian ? static_cast<uint16_t>((data[i * 2] << 8) | data[i * 2 + 1])
                                  : static_cast<uint16_t>((data[i * 2 + 1] << 8) | data[i * 2]);
        uint32_t codePoint = unit;
        if (unit >= 0xd800 && unit <= 0xdbff && i + 1 < count) {
            uint16_t next = bigEndian ? static_cast<uint16_t>((data[(i + 1) * 2] << 8) | data[(i + 1) * 2 + 1])
                                      : static_cast<uint16_t>((data[(i + 1) * 2 + 1] << 8) | data[(i + 1) * 2]);
            if (next >= 0xdc00 && next <= 0xdfff) {
                codePoint = 0x10000 + ((static_cast<uint32_t>(unit) - 0xd800) << 10) + (static_cast<uint32_t>(next) - 0xdc00);
                ++i;
            }
        }
        appendUtf8(out, codePoint);
    }
    return out;
}

std::string decodeText(const uint8_t* data, std::size_t length, uint32_t encoding)
{
    if (encoding == 2)
        return decodeUtf16(data, length, false);
    if (encoding == 3)
        return decodeUtf16(data, length, true);
    return std::string(reinterpret_cast<const char*>(data), length);
}

// ------------------------------------------------------------------------------------------------
// Minimal read-only SQLite reader (main database file + committed WAL frames)
// ------------------------------------------------------------------------------------------------

class SqliteReader {
public:
    bool open(const std::string& path, std::string* error)
    {
        if (!readFileBytes(path, mainData_) || mainData_.size() < 100) {
            if (error)
                *error = "The file is too small to be a SQLite database";
            return false;
        }
        static const char kMagic[16] = { 'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', '\0' };
        if (std::memcmp(mainData_.data(), kMagic, 16) != 0) {
            if (error)
                *error = "This is not a SQLite database file";
            return false;
        }
        pageSize_ = readBe16(mainData_.data() + 16);
        if (pageSize_ == 1)
            pageSize_ = 65536;
        if (pageSize_ < 512 || pageSize_ > kMaxPageSize || (pageSize_ & (pageSize_ - 1)) != 0) {
            if (error)
                *error = "The SQLite database has an invalid page size";
            return false;
        }
        uint32_t reserved = mainData_[20];
        if (reserved >= pageSize_ / 4) {
            if (error)
                *error = "The SQLite database has an invalid reserved-space size";
            return false;
        }
        usableSize_ = pageSize_ - reserved;
        encoding_ = readBe32(mainData_.data() + 56);
        if (encoding_ != 1 && encoding_ != 2 && encoding_ != 3)
            encoding_ = 1;
        pageCount_ = static_cast<uint32_t>(mainData_.size() / pageSize_);
        if (pageCount_ == 0) {
            if (error)
                *error = "The SQLite database has no pages";
            return false;
        }
        loadWal(path);
        return true;
    }

    uint32_t pageSize() const { return pageSize_; }
    uint32_t usableSize() const { return usableSize_; }
    uint32_t pageCount() const { return pageCount_; }
    uint32_t encoding() const { return encoding_; }

    const uint8_t* page(uint32_t number) const
    {
        if (number == 0 || number > pageCount_)
            return nullptr;
        auto it = walPages_.find(number);
        if (it != walPages_.end())
            return it->second.data();
        std::size_t offset = static_cast<std::size_t>(number - 1) * pageSize_;
        if (offset + pageSize_ > mainData_.size())
            return nullptr;
        return mainData_.data() + offset;
    }

private:
    void loadWal(const std::string& path)
    {
        std::vector<uint8_t> wal;
        if (!readFileBytes(path + "-wal", wal) || wal.size() < 32)
            return;
        uint32_t magic = readBe32(wal.data());
        if (magic != 0x377f0682u && magic != 0x377f0683u)
            return;
        uint32_t walPageSize = readBe32(wal.data() + 8);
        if (walPageSize == 0)
            walPageSize = pageSize_;
        if (walPageSize != pageSize_)
            return;
        uint32_t salt1 = readBe32(wal.data() + 16);
        uint32_t salt2 = readBe32(wal.data() + 20);
        std::map<uint32_t, std::vector<uint8_t>> pending;
        uint32_t committedPages = pageCount_;
        bool haveCommit = false;
        std::size_t offset = 32;
        const std::size_t frameSize = 24 + static_cast<std::size_t>(pageSize_);
        while (offset + frameSize <= wal.size()) {
            const uint8_t* header = wal.data() + offset;
            uint32_t pageNumber = readBe32(header);
            uint32_t dbSizeAfter = readBe32(header + 4);
            uint32_t frameSalt1 = readBe32(header + 8);
            uint32_t frameSalt2 = readBe32(header + 12);
            if (pageNumber == 0 || frameSalt1 != salt1 || frameSalt2 != salt2)
                break;
            pending[pageNumber].assign(wal.begin() + static_cast<std::ptrdiff_t>(offset + 24),
                wal.begin() + static_cast<std::ptrdiff_t>(offset + frameSize));
            if (dbSizeAfter != 0) {
                for (auto& item : pending)
                    walPages_[item.first] = std::move(item.second);
                pending.clear();
                committedPages = dbSizeAfter;
                haveCommit = true;
            }
            offset += frameSize;
        }
        if (haveCommit) {
            pageCount_ = committedPages;
            for (auto it = walPages_.begin(); it != walPages_.end();) {
                if (it->first > pageCount_)
                    it = walPages_.erase(it);
                else
                    ++it;
            }
        }
    }

    std::vector<uint8_t> mainData_;
    std::map<uint32_t, std::vector<uint8_t>> walPages_;
    uint32_t pageSize_ = 0;
    uint32_t usableSize_ = 0;
    uint32_t pageCount_ = 0;
    uint32_t encoding_ = 1;
};

struct RecordField {
    enum Kind { Null, Integer, Text, Blob, Real };
    Kind kind = Null;
    int64_t integer = 0;
    std::string text;
};

bool parseRecord(const uint8_t* payload, std::size_t payloadSize, uint32_t encoding, std::vector<RecordField>& fields)
{
    fields.clear();
    std::size_t pos = 0;
    uint64_t headerSize = 0;
    if (!readVarint(payload, payloadSize, pos, headerSize))
        return false;
    if (headerSize < pos || headerSize > payloadSize)
        return false;

    std::vector<uint64_t> serialTypes;
    while (pos < headerSize) {
        uint64_t serial = 0;
        if (!readVarint(payload, static_cast<std::size_t>(headerSize), pos, serial))
            return false;
        serialTypes.push_back(serial);
    }
    std::size_t dataPos = static_cast<std::size_t>(headerSize);
    for (uint64_t serial : serialTypes) {
        RecordField field;
        std::size_t length = 0;
        if (serial == 0) {
            field.kind = RecordField::Null;
        } else if (serial >= 1 && serial <= 4) {
            length = static_cast<std::size_t>(serial);
            if (dataPos + length > payloadSize)
                return false;
            field.kind = RecordField::Integer;
            field.integer = readSignedBe(payload + dataPos, length);
        } else if (serial == 5) {
            length = 6;
            if (dataPos + length > payloadSize)
                return false;
            field.kind = RecordField::Integer;
            field.integer = readSignedBe(payload + dataPos, 6);
        } else if (serial == 6 || serial == 7) {
            length = 8;
            if (dataPos + length > payloadSize)
                return false;
            if (serial == 6) {
                field.kind = RecordField::Integer;
                field.integer = readSignedBe(payload + dataPos, 8);
            } else {
                field.kind = RecordField::Real;
            }
        } else if (serial == 8) {
            field.kind = RecordField::Integer;
            field.integer = 0;
        } else if (serial == 9) {
            field.kind = RecordField::Integer;
            field.integer = 1;
        } else if (serial >= 12) {
            length = static_cast<std::size_t>((serial - (serial % 2 == 0 ? 12 : 13)) / 2);
            if (dataPos + length > payloadSize)
                return false;
            if (serial % 2 == 0) {
                field.kind = RecordField::Blob;
            } else {
                field.kind = RecordField::Text;
                field.text = decodeText(payload + dataPos, length, encoding);
            }
        } else {
            field.kind = RecordField::Null; // reserved serial types 10 and 11
        }
        fields.push_back(std::move(field));
        dataPos += length;
    }
    return true;
}

// Reads a table B-tree leaf cell payload, following overflow pages when needed.
bool readLeafPayload(const SqliteReader& db, const uint8_t* pageData, uint32_t cellOffset, std::size_t& cellPos, uint64_t& payloadSize, uint64_t& rowid, std::vector<uint8_t>& payload)
{
    std::size_t pageSize = db.pageSize();
    std::size_t usable = db.usableSize();
    if (cellOffset + 4 > usable)
        return false;
    cellPos = cellOffset;
    if (!readVarint(pageData, usable, cellPos, payloadSize))
        return false;
    if (!readVarint(pageData, usable, cellPos, rowid))
        return false;
    if (payloadSize > (1ULL << 31))
        return false;

    uint64_t local = payloadSize;
    uint32_t X = static_cast<uint32_t>(usable - 35);
    if (payloadSize > X) {
        uint32_t M = ((db.usableSize() - 12) * 32 / 255) - 23;
        uint32_t K = M + static_cast<uint32_t>((payloadSize - M) % (usable - 4));
        local = (K <= X) ? K : M;
    }
    if (cellPos + local > usable)
        return false;
    payload.assign(pageData + cellPos, pageData + cellPos + local);
    if (local == payloadSize)
        return true;

    uint64_t overflowPage = 0;
    if (cellPos + local + 4 > usable)
        return false;
    overflowPage = readBe32(pageData + cellPos + local);
    uint64_t remaining = payloadSize - local;
    std::size_t guard = 0;
    while (remaining > 0) {
        if (overflowPage == 0 || overflowPage > db.pageCount() || ++guard > kMaxChainLength)
            return false;
        const uint8_t* overflow = db.page(static_cast<uint32_t>(overflowPage));
        if (!overflow)
            return false;
        uint32_t next = readBe32(overflow);
        std::size_t take = static_cast<std::size_t>(std::min<uint64_t>(remaining, usable - 4));
        payload.insert(payload.end(), overflow + 4, overflow + 4 + take);
        remaining -= take;
        overflowPage = next;
    }
    (void)pageSize;
    return true;
}

struct TableRows {
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> rows;
    std::string error;
    bool ok = false;
};

bool collectTableRows(const SqliteReader& db, uint32_t rootPage, TableRows& out)
{
    if (rootPage == 0 || rootPage > db.pageCount()) {
        out.error = "The SQLite table root page is invalid";
        return false;
    }
    std::vector<std::pair<uint32_t, std::size_t>> stack;
    stack.push_back({ rootPage, 0 });
    while (!stack.empty()) {
        auto [pageNumber, depth] = stack.back();
        stack.pop_back();
        if (depth > kMaxTreeDepth) {
            out.error = "The SQLite B-tree is too deep";
            return false;
        }
        const uint8_t* pageData = db.page(pageNumber);
        if (!pageData) {
            out.error = "The SQLite database is missing a page";
            return false;
        }
        std::size_t header = pageNumber == 1 ? 100 : 0;
        std::size_t usable = db.usableSize();
        if (header + 8 > usable) {
            out.error = "The SQLite page header is truncated";
            return false;
        }
        uint8_t type = pageData[header];
        uint32_t cellCount = readBe16(pageData + header + 3);
        if (type == 0x0d) {
            // Table B-tree leaf: cell pointer array starts after the 8-byte header.
            if (header + 8 + cellCount * 2 > usable) {
                out.error = "The SQLite leaf page is truncated";
                return false;
            }
            for (uint32_t i = 0; i < cellCount; ++i) {
                uint32_t cellOffset = readBe16(pageData + header + 8 + i * 2);
                std::size_t cellPos = 0;
                uint64_t payloadSize = 0;
                uint64_t rowid = 0;
                std::vector<uint8_t> payload;
                if (!readLeafPayload(db, pageData, cellOffset, cellPos, payloadSize, rowid, payload))
                    continue;
                out.rows.push_back({ rowid, std::move(payload) });
            }
        } else if (type == 0x05) {
            // Table B-tree interior: 12-byte header, right-most pointer at +8.
            if (header + 12 + cellCount * 2 > usable) {
                out.error = "The SQLite interior page is truncated";
                return false;
            }
            uint32_t rightMost = readBe32(pageData + header + 8);
            for (uint32_t i = 0; i < cellCount; ++i) {
                uint32_t cellOffset = readBe16(pageData + header + 12 + i * 2);
                if (cellOffset + 4 > usable) {
                    out.error = "The SQLite interior cell is truncated";
                    return false;
                }
                uint32_t child = readBe32(pageData + cellOffset);
                if (child > db.pageCount()) {
                    out.error = "The SQLite child page is invalid";
                    return false;
                }
                stack.push_back({ child, depth + 1 });
            }
            if (rightMost > db.pageCount()) {
                out.error = "The SQLite right-most child page is invalid";
                return false;
            }
            stack.push_back({ rightMost, depth + 1 });
        } else {
            out.error = "Unexpected SQLite page type in the cookie table";
            return false;
        }
    }
    out.ok = true;
    return true;
}

const RecordField* fieldAt(const std::vector<RecordField>& fields, int index)
{
    if (index < 0 || static_cast<std::size_t>(index) >= fields.size())
        return nullptr;
    return &fields[static_cast<std::size_t>(index)];
}

std::string fieldText(const std::vector<RecordField>& fields, int index)
{
    const RecordField* field = fieldAt(fields, index);
    if (!field)
        return std::string();
    if (field->kind == RecordField::Text)
        return field->text;
    if (field->kind == RecordField::Blob)
        return field->text;
    if (field->kind == RecordField::Integer)
        return std::to_string(field->integer);
    return std::string();
}

int64_t fieldInt(const std::vector<RecordField>& fields, int index, int64_t fallback = 0)
{
    const RecordField* field = fieldAt(fields, index);
    if (!field)
        return fallback;
    if (field->kind == RecordField::Integer)
        return field->integer;
    if (field->kind == RecordField::Text) {
        try {
            return std::stoll(field->text);
        } catch (...) {
            return fallback;
        }
    }
    return fallback;
}

std::vector<std::string> parseColumnNames(const std::string& sql)
{
    std::vector<std::string> names;
    std::size_t open = sql.find('(');
    if (open == std::string::npos)
        return names;
    std::vector<std::string> parts;
    std::string current;
    int depth = 0;
    char quote = 0;
    for (std::size_t i = open + 1; i < sql.size(); ++i) {
        char c = sql[i];
        if (quote) {
            current.push_back(c);
            if (c == quote) {
                if (quote == '\'' && i + 1 < sql.size() && sql[i + 1] == '\'') {
                    current.push_back(sql[++i]);
                } else if (quote == '"' && i + 1 < sql.size() && sql[i + 1] == '"') {
                    current.push_back(sql[++i]);
                } else {
                    quote = 0;
                }
            }
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') {
            quote = c;
            current.push_back(c);
            continue;
        }
        if (c == '[') {
            quote = ']';
            current.push_back(c);
            continue;
        }
        if (c == '(') {
            ++depth;
            current.push_back(c);
            continue;
        }
        if (c == ')') {
            if (depth == 0) {
                parts.push_back(current);
                break;
            }
            --depth;
            current.push_back(c);
            continue;
        }
        if (c == ',' && depth == 0) {
            parts.push_back(current);
            current.clear();
            continue;
        }
        current.push_back(c);
    }
    for (std::string part : parts) {
        part = util::trim(part);
        if (part.empty())
            continue;
        std::string first;
        if (part[0] == '"' || part[0] == '`' || part[0] == '[') {
            char end = part[0] == '[' ? ']' : part[0];
            std::size_t endPos = part.find(end, 1);
            first = endPos == std::string::npos ? part.substr(1) : part.substr(1, endPos - 1);
        } else {
            std::size_t endPos = 0;
            while (endPos < part.size() && !std::isspace(static_cast<unsigned char>(part[endPos])) && part[endPos] != '(')
                ++endPos;
            first = part.substr(0, endPos);
        }
        std::string upper;
        for (char c : first)
            upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (upper == "PRIMARY" || upper == "UNIQUE" || upper == "CHECK" || upper == "FOREIGN" || upper == "CONSTRAINT")
            continue;
        names.push_back(first);
    }
    return names;
}

int columnIndex(const std::map<std::string, int>& columns, const std::string& name)
{
    auto it = columns.find(util::toLower(name));
    return it == columns.end() ? -1 : it->second;
}

} // namespace

FirefoxCookieImportResult readFirefoxCookiesFile(const std::string& path)
{
    FirefoxCookieImportResult result;
    if (path.empty()) {
        result.error = "No cookie file was selected";
        return result;
    }
    if (!util::fileExists(path)) {
        result.error = "Cookie file not found: " + path;
        return result;
    }

    SqliteReader db;
    std::string error;
    if (!db.open(path, &error)) {
        result.error = error;
        return result;
    }

    // Find the moz_cookies table in sqlite_master (root page of sqlite_master is page 1).
    uint32_t cookieRoot = 0;
    std::string tableSql;
    TableRows master;
    if (!collectTableRows(db, 1, master)) {
        result.error = master.error.empty() ? "Cannot read the SQLite schema" : master.error;
        return result;
    }
    for (const auto& row : master.rows) {
        std::vector<RecordField> fields;
        if (!parseRecord(row.second.data(), row.second.size(), db.encoding(), fields))
            continue;
        if (fields.size() < 5)
            continue;
        std::string objectType = fieldText(fields, 0);
        std::string name = fieldText(fields, 1);
        if (objectType == "table" && name == "moz_cookies") {
            cookieRoot = static_cast<uint32_t>(fieldInt(fields, 3, 0));
            tableSql = fieldText(fields, 4);
            break;
        }
    }
    if (cookieRoot == 0) {
        result.error = "This is not a Firefox cookies database (no moz_cookies table)";
        return result;
    }

    std::vector<std::string> columnNames = parseColumnNames(tableSql);
    std::map<std::string, int> columns;
    for (std::size_t i = 0; i < columnNames.size(); ++i)
        columns[util::toLower(columnNames[i])] = static_cast<int>(i);
    int nameCol = columnIndex(columns, "name");
    int valueCol = columnIndex(columns, "value");
    int hostCol = columnIndex(columns, "host");
    int pathCol = columnIndex(columns, "path");
    int expiryCol = columnIndex(columns, "expiry");
    int secureCol = columnIndex(columns, "isSecure");
    int httpOnlyCol = columnIndex(columns, "isHttpOnly");
    int sameSiteCol = columnIndex(columns, "sameSite");
    if (nameCol < 0 || valueCol < 0 || hostCol < 0) {
        if (columns.empty()) {
            // Fallback to the column order of every Firefox moz_cookies schema.
            nameCol = 2;
            valueCol = 3;
            hostCol = 4;
            pathCol = 5;
            expiryCol = 6;
            secureCol = 9;
            httpOnlyCol = 10;
            sameSiteCol = 12;
        } else {
            result.error = "The moz_cookies table does not have the expected columns";
            return result;
        }
    }

    TableRows rows;
    if (!collectTableRows(db, cookieRoot, rows)) {
        result.error = rows.error.empty() ? "Cannot read the moz_cookies table" : rows.error;
        return result;
    }

    for (const auto& row : rows.rows) {
        std::vector<RecordField> fields;
        if (!parseRecord(row.second.data(), row.second.size(), db.encoding(), fields)) {
            ++result.skipped;
            continue;
        }
        ImportedCookie cookie;
        cookie.name = fieldText(fields, nameCol);
        cookie.value = fieldText(fields, valueCol);
        cookie.domain = util::toLower(util::trim(fieldText(fields, hostCol)));
        cookie.path = util::trim(fieldText(fields, pathCol));
        if (cookie.path.empty() || cookie.path[0] != '/')
            cookie.path = "/";
        long long expiry = expiryCol >= 0 ? fieldInt(fields, expiryCol, 0) : 0;
        // Firefox stores expiry in seconds. Be tolerant of microsecond values from old builds.
        if (expiry > 10000000000000LL)
            expiry /= 1000000;
        if (expiry < 0)
            expiry = 0;
        cookie.expiry = expiry;
        cookie.secure = secureCol >= 0 && fieldInt(fields, secureCol, 0) != 0;
        cookie.httpOnly = httpOnlyCol >= 0 && fieldInt(fields, httpOnlyCol, 0) != 0;
        int sameSite = sameSiteCol >= 0 ? static_cast<int>(fieldInt(fields, sameSiteCol, 0)) : 0;
        if (sameSite < 0)
            sameSite = 0;
        if (sameSite > 2)
            sameSite = 2;
        cookie.sameSite = sameSite;
        if (cookie.name.empty() || cookie.domain.empty() || cookie.domain == ".") {
            ++result.skipped;
            continue;
        }
        result.cookies.push_back(std::move(cookie));
    }
    result.ok = true;
    return result;
}

std::vector<std::string> findFirefoxCookieFiles()
{
    std::vector<std::string> roots;
    const std::string home = util::getEnv("HOME");
#ifdef _WIN32
    std::string appData = util::getEnv("APPDATA");
    if (!appData.empty())
        roots.push_back(util::pathJoin(appData, "Mozilla/Firefox/Profiles"));
#elif defined(__APPLE__)
    if (!home.empty())
        roots.push_back(util::pathJoin(home, "Library/Application Support/Firefox/Profiles"));
#else
    if (!home.empty()) {
        roots.push_back(util::pathJoin(home, ".mozilla/firefox"));
        roots.push_back(util::pathJoin(home, "snap/firefox/common/.mozilla/firefox"));
        roots.push_back(util::pathJoin(home, ".var/app/org.mozilla.firefox/.mozilla/firefox"));
    }
    const std::string homeSnap = util::getEnv("SNAP_USER_COMMON");
    if (!homeSnap.empty())
        roots.push_back(util::pathJoin(homeSnap, ".mozilla/firefox"));
#endif
    struct Candidate {
        std::string path;
        std::filesystem::file_time_type modified;
    };
    std::vector<Candidate> found;
    for (const auto& root : roots) {
        std::error_code ec;
        if (!std::filesystem::is_directory(root, ec))
            continue;
        std::vector<std::filesystem::path> dirs;
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            std::error_code entryEc;
            if (entry.is_directory(entryEc))
                dirs.push_back(entry.path());
        }
        dirs.push_back(std::filesystem::path(root));
        for (const auto& dir : dirs) {
            std::filesystem::path candidate = dir / "cookies.sqlite";
            std::error_code statEc;
            if (!std::filesystem::is_regular_file(candidate, statEc))
                continue;
            Candidate item;
            item.path = candidate.generic_string();
            item.modified = std::filesystem::last_write_time(candidate, statEc);
            // With WAL mode, Firefox writes recent changes to cookies.sqlite-wal, so the main
            // file's mtime can stay old while the profile is in active use.
            std::filesystem::path wal = dir / "cookies.sqlite-wal";
            std::error_code walEc;
            if (std::filesystem::is_regular_file(wal, walEc)) {
                std::error_code walTimeEc;
                auto walTime = std::filesystem::last_write_time(wal, walTimeEc);
                if (!walTimeEc && walTime > item.modified)
                    item.modified = walTime;
            }
            found.push_back(item);
        }
    }
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) { return a.modified > b.modified; });
    std::vector<std::string> result;
    for (const auto& item : found)
        result.push_back(item.path);
    return result;
}

} // namespace browser
