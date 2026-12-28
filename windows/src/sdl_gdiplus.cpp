#include "sdl_gdiplus.h"

#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb_image.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <utility>

namespace Gdiplus {

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

float clamp01(float value)
{
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

uint8_t toByte(float value)
{
    if (value <= 0.0f)
        return 0;
    if (value >= 255.0f)
        return 255;
    return static_cast<uint8_t>(std::lround(value));
}

SDL_FColor toFColor(const Color& color)
{
    return SDL_FColor { color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f };
}

Color lerpColor(const Color& a, const Color& b, float t)
{
    t = clamp01(t);
    return Color(
        toByte(a.a + (b.a - a.a) * t),
        toByte(a.r + (b.r - a.r) * t),
        toByte(a.g + (b.g - a.g) * t),
        toByte(a.b + (b.b - a.b) * t));
}

double cross(const PointF& a, const PointF& b)
{
    return static_cast<double>(a.x) * b.y - static_cast<double>(a.y) * b.x;
}

double cross(const PointF& a, const PointF& b, const PointF& c)
{
    return (static_cast<double>(b.x) - a.x) * (c.y - a.y) - (static_cast<double>(b.y) - a.y) * (c.x - a.x);
}

bool nearlySame(const PointF& a, const PointF& b)
{
    return std::fabs(a.x - b.x) < 0.01f && std::fabs(a.y - b.y) < 0.01f;
}

double polygonSignedArea(const std::vector<PointF>& poly)
{
    double area = 0.0;
    for (std::size_t i = 0; i < poly.size(); ++i)
        area += cross(poly[i], poly[(i + 1) % poly.size()]);
    return area * 0.5;
}

bool pointInTriangle(const PointF& p, const PointF& a, const PointF& b, const PointF& c)
{
    const double d1 = cross(a, b, p);
    const double d2 = cross(b, c, p);
    const double d3 = cross(c, a, p);
    return d1 >= -1e-6 && d2 >= -1e-6 && d3 >= -1e-6;
}

// Ear clipping triangulation of a simple polygon (convex or concave).
std::vector<int> triangulate(const std::vector<PointF>& poly)
{
    std::vector<int> out;
    const int n = static_cast<int>(poly.size());
    if (n < 3)
        return out;
    std::vector<int> idx(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        idx[static_cast<std::size_t>(i)] = i;
    if (polygonSignedArea(poly) < 0.0)
        std::reverse(idx.begin(), idx.end());
    int guard = 0;
    while (idx.size() > 3 && guard < n * n + 64) {
        ++guard;
        bool found = false;
        const int m = static_cast<int>(idx.size());
        for (int i = 0; i < m; ++i) {
            const int i0 = idx[static_cast<std::size_t>((i + m - 1) % m)];
            const int i1 = idx[static_cast<std::size_t>(i)];
            const int i2 = idx[static_cast<std::size_t>((i + 1) % m)];
            const PointF& a = poly[static_cast<std::size_t>(i0)];
            const PointF& b = poly[static_cast<std::size_t>(i1)];
            const PointF& c = poly[static_cast<std::size_t>(i2)];
            if (cross(a, b, c) <= 1e-7)
                continue;
            bool contains = false;
            for (int j = 0; j < m; ++j) {
                const int jj = idx[static_cast<std::size_t>(j)];
                if (jj == i0 || jj == i1 || jj == i2)
                    continue;
                if (pointInTriangle(poly[static_cast<std::size_t>(jj)], a, b, c)) {
                    contains = true;
                    break;
                }
            }
            if (contains)
                continue;
            out.push_back(i0);
            out.push_back(i1);
            out.push_back(i2);
            idx.erase(idx.begin() + i);
            found = true;
            break;
        }
        if (!found) {
            for (std::size_t k = 1; k + 1 < idx.size(); ++k) {
                out.push_back(idx[0]);
                out.push_back(idx[k]);
                out.push_back(idx[k + 1]);
            }
            idx.clear();
            break;
        }
    }
    if (idx.size() == 3) {
        out.push_back(idx[0]);
        out.push_back(idx[1]);
        out.push_back(idx[2]);
    }
    return out;
}

// Clips a polygon against a convex clip polygon (Sutherland-Hodgman).
std::vector<PointF> clipConvexPolygon(std::vector<PointF> subject, std::vector<PointF> clip)
{
    if (subject.size() < 3 || clip.size() < 3)
        return {};
    if (polygonSignedArea(clip) < 0.0)
        std::reverse(clip.begin(), clip.end());
    for (std::size_t e = 0; e < clip.size() && !subject.empty(); ++e) {
        const PointF& a = clip[e];
        const PointF& b = clip[(e + 1) % clip.size()];
        std::vector<PointF> input = subject;
        subject.clear();
        auto inside = [&](const PointF& p) {
            return cross(a, b, p) >= -1e-6;
        };
        for (std::size_t i = 0; i < input.size(); ++i) {
            const PointF& s = input[i];
            const PointF& t = input[(i + 1) % input.size()];
            const bool sIn = inside(s);
            const bool tIn = inside(t);
            if (sIn && tIn) {
                subject.push_back(t);
            } else if (sIn && !tIn) {
                const double ds = cross(a, b, s);
                const double dt = cross(a, b, t);
                const double denom = ds - dt;
                if (std::fabs(denom) > 1e-12) {
                    const double u = ds / denom;
                    subject.push_back(PointF(static_cast<float>(s.x + (t.x - s.x) * u),
                        static_cast<float>(s.y + (t.y - s.y) * u)));
                }
            } else if (!sIn && tIn) {
                const double ds = cross(a, b, s);
                const double dt = cross(a, b, t);
                const double denom = ds - dt;
                if (std::fabs(denom) > 1e-12) {
                    const double u = ds / denom;
                    subject.push_back(PointF(static_cast<float>(s.x + (t.x - s.x) * u),
                        static_cast<float>(s.y + (t.y - s.y) * u)));
                }
                subject.push_back(t);
            }
        }
    }
    return subject;
}

std::vector<PointF> sampleArcPoints(float x, float y, float w, float h, float startDeg, float sweepDeg)
{
    const float cx = x + w * 0.5f;
    const float cy = y + h * 0.5f;
    const float rx = w * 0.5f;
    const float ry = h * 0.5f;
    int steps = static_cast<int>(std::ceil(std::fabs(sweepDeg) / 360.0f * 48.0f));
    steps = std::max(2, std::min(96, steps));
    if (std::fabs(sweepDeg) >= 359.5f)
        steps = 48;
    std::vector<PointF> pts;
    pts.reserve(static_cast<std::size_t>(steps) + 1);
    for (int i = 0; i <= steps; ++i) {
        const float a = (startDeg + sweepDeg * static_cast<float>(i) / static_cast<float>(steps)) * (kPi / 180.0f);
        pts.push_back(PointF(cx + rx * std::cos(a), cy + ry * std::sin(a)));
    }
    return pts;
}

std::vector<PointF> ellipsePolygon(float x, float y, float w, float h)
{
    std::vector<PointF> pts;
    const float cx = x + w * 0.5f;
    const float cy = y + h * 0.5f;
    const float rx = w * 0.5f;
    const float ry = h * 0.5f;
    const int count = 48;
    pts.reserve(count);
    for (int i = 0; i < count; ++i) {
        const float a = (360.0f * static_cast<float>(i) / static_cast<float>(count)) * (kPi / 180.0f);
        pts.push_back(PointF(cx + rx * std::cos(a), cy + ry * std::sin(a)));
    }
    return pts;
}

std::vector<PointF> rectPolygon(float x, float y, float w, float h)
{
    return { PointF(x, y), PointF(x + w, y), PointF(x + w, y + h), PointF(x, y + h) };
}

// ---------------------------------------------------------------------------------------------
// Text: stb_truetype glyph cache per SDL renderer
// ---------------------------------------------------------------------------------------------

struct Face {
    bool tried = false;
    bool valid = false;
    std::vector<unsigned char> data;
    stbtt_fontinfo info {};
};

Face g_faces[4];

struct Glyph {
    SDL_Texture* texture = nullptr;
    int w = 0;
    int h = 0;
    int xoff = 0;
    int yoff = 0;
};

struct TextCache {
    std::map<uint64_t, Glyph> glyphs;
};

std::map<SDL_Renderer*, TextCache*> g_textCaches;

std::string fontDirectory()
{
    const char* overrideDir = SDL_getenv("GWB_UI_FONT_DIR");
    if (overrideDir && *overrideDir) {
        std::string dir = overrideDir;
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
            dir.push_back('/');
        return dir;
    }
#ifdef _WIN32
    const char* windir = SDL_getenv("WINDIR");
    if (!windir || !*windir)
        windir = "C:\\Windows";
    return std::string(windir) + "\\Fonts\\";
#else
    return "/usr/share/fonts/truetype/dejavu/";
#endif
}

bool readFileBytes(const std::string& path, std::vector<unsigned char>& out)
{
    out.clear();
#ifdef _WIN32
    std::wstring wide;
    {
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        if (wideLen > 1) {
            wide.resize(static_cast<std::size_t>(wideLen));
            MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wide[0], wideLen);
            wide.resize(static_cast<std::size_t>(wideLen - 1));
        }
    }
    FILE* file = wide.empty() ? nullptr : _wfopen(wide.c_str(), L"rb");
#else
    FILE* file = std::fopen(path.c_str(), "rb");
#endif
    if (!file)
        return false;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(file);
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (got != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

void ensureFace(int style)
{
    Face& face = g_faces[style & 3];
    if (face.tried)
        return;
    face.tried = true;
    const std::string dir = fontDirectory();
    static const char* const segoe[4] = { "segoeui.ttf", "segoeuib.ttf", "segoeuii.ttf", "segoeuiz.ttf" };
    static const char* const dejavu[4] = { "DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSans-Oblique.ttf",
        "DejaVuSans-BoldOblique.ttf" };
    static const char* const arial[4] = { "arial.ttf", "arialbd.ttf", "ariali.ttf", "arialbi.ttf" };
    const std::string candidates[3] = { dir + segoe[style & 3], dir + dejavu[style & 3], dir + arial[style & 3] };
    for (const std::string& path : candidates) {
        if (!readFileBytes(path, face.data))
            continue;
        const int offset = stbtt_GetFontOffsetForIndex(face.data.data(), 0);
        if (offset >= 0 && stbtt_InitFont(&face.info, face.data.data(), offset)) {
            face.valid = true;
            return;
        }
        face.data.clear();
    }
    if ((style & 3) != 0) {
        ensureFace(0);
        const Face& regular = g_faces[0];
        if (regular.valid) {
            face.data = regular.data;
            const int offset = stbtt_GetFontOffsetForIndex(face.data.data(), 0);
            if (offset >= 0 && stbtt_InitFont(&face.info, face.data.data(), offset))
                face.valid = true;
        }
    }
}

bool faceMetrics(int style, int px, float& scale, float& ascent, float& descent, float& lineGap)
{
    ensureFace(style);
    const Face& face = g_faces[style & 3];
    if (!face.valid || px <= 0)
        return false;
    scale = stbtt_ScaleForPixelHeight(&face.info, static_cast<float>(px));
    int a = 0, d = 0, g = 0;
    stbtt_GetFontVMetrics(&face.info, &a, &d, &g);
    ascent = static_cast<float>(a) * scale;
    descent = static_cast<float>(d) * scale;
    lineGap = static_cast<float>(g) * scale;
    return true;
}

TextCache& textCacheFor(SDL_Renderer* renderer)
{
    TextCache*& cache = g_textCaches[renderer];
    if (!cache)
        cache = new TextCache();
    return *cache;
}

const Glyph& glyphFor(SDL_Renderer* renderer, int style, int px, uint32_t codepoint)
{
    TextCache& cache = textCacheFor(renderer);
    const uint64_t key = (static_cast<uint64_t>(style & 3) << 56) | (static_cast<uint64_t>(px & 0xffffu) << 32)
        | static_cast<uint64_t>(codepoint);
    auto it = cache.glyphs.find(key);
    if (it != cache.glyphs.end())
        return it->second;
    Glyph glyph;
    ensureFace(style);
    const Face& face = g_faces[style & 3];
    if (!face.valid) {
        auto inserted = cache.glyphs.emplace(key, glyph);
        return inserted.first->second;
    }
    const float scale = stbtt_ScaleForPixelHeight(&face.info, static_cast<float>(px));
    int advance = 0, leftSideBearing = 0;
    stbtt_GetCodepointHMetrics(&face.info, static_cast<int>(codepoint), &advance, &leftSideBearing);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointBitmapBox(&face.info, static_cast<int>(codepoint), scale, scale, &x0, &y0, &x1, &y1);
    const int gw = x1 - x0;
    const int gh = y1 - y0;
    if (gw > 0 && gh > 0 && gw <= 2048 && gh <= 2048) {
        std::vector<unsigned char> alpha(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh), 0);
        stbtt_MakeCodepointBitmap(&face.info, alpha.data(), gw, gh, gw, scale, scale, static_cast<int>(codepoint));
        std::vector<unsigned char> rgba(alpha.size() * 4);
        for (std::size_t i = 0; i < alpha.size(); ++i) {
            rgba[i * 4 + 0] = 255;
            rgba[i * 4 + 1] = 255;
            rgba[i * 4 + 2] = 255;
            rgba[i * 4 + 3] = alpha[i];
        }
        SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, gw, gh);
        if (texture) {
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
            SDL_UpdateTexture(texture, nullptr, rgba.data(), gw * 4);
            glyph.texture = texture;
            glyph.w = gw;
            glyph.h = gh;
        }
    }
    glyph.xoff = x0;
    glyph.yoff = y0;
    auto inserted = cache.glyphs.emplace(key, glyph);
    return inserted.first->second;
}

std::vector<uint32_t> decodeWide(const wchar_t* text, int length)
{
    std::vector<uint32_t> out;
    if (!text)
        return out;
    const std::size_t count = length < 0 ? std::wcslen(text) : static_cast<std::size_t>(length);
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        if (sizeof(wchar_t) == 2) {
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < count) {
                const uint32_t low = static_cast<uint32_t>(text[i + 1]);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    ++i;
                }
            } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                cp = '?';
            }
        }
        out.push_back(cp);
    }
    return out;
}

float advanceFor(int style, int px, uint32_t cp, uint32_t previous, bool hasPrevious)
{
    ensureFace(style);
    const Face& face = g_faces[style & 3];
    if (!face.valid)
        return 0.0f;
    const float scale = stbtt_ScaleForPixelHeight(&face.info, static_cast<float>(px));
    int advance = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&face.info, static_cast<int>(cp), &advance, &lsb);
    float result = static_cast<float>(advance) * scale;
    if (hasPrevious) {
        const int kern = stbtt_GetCodepointKernAdvance(&face.info, static_cast<int>(previous), static_cast<int>(cp));
        result += static_cast<float>(kern) * scale;
    }
    return result;
}

float measureCps(int style, int px, const std::vector<uint32_t>& cps, std::size_t begin = 0, std::size_t end = static_cast<std::size_t>(-1))
{
    const std::size_t stop = std::min(end, cps.size());
    float width = 0.0f;
    uint32_t previous = 0;
    bool hasPrevious = false;
    for (std::size_t i = begin; i < stop; ++i) {
        width += advanceFor(style, px, cps[i], previous, hasPrevious);
        previous = cps[i];
        hasPrevious = true;
    }
    return width;
}

std::vector<uint32_t> ellipsisCodepoints(int style)
{
    ensureFace(style);
    const Face& face = g_faces[style & 3];
    if (face.valid && stbtt_FindGlyphIndex(&face.info, 0x2026) != 0)
        return { 0x2026 };
    return { '.', '.', '.' };
}

std::set<Bitmap*> g_bitmaps;

#ifdef _WIN32
FILE* openWideFile(const wchar_t* filename)
{
    return filename ? _wfopen(filename, L"rb") : nullptr;
}
#else
FILE* openWideFile(const wchar_t* filename)
{
    if (!filename)
        return nullptr;
    std::wstring w(filename);
    std::string path(w.begin(), w.end());
    return std::fopen(path.c_str(), "rb");
}
#endif

bool readWideBytes(const wchar_t* filename, std::vector<unsigned char>& out)
{
    out.clear();
    FILE* file = openWideFile(filename);
    if (!file)
        return false;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size <= 0 || size > 32 * 1024 * 1024) {
        std::fclose(file);
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (got != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

uint32_t readLe16(const unsigned char* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}

uint32_t readLe32(const unsigned char* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16)
        | (static_cast<uint32_t>(p[3]) << 24);
}

// Decodes the largest image of a Windows .ico container (PNG or BMP DIB entry). Sites often
// serve .ico favicons (including PNG bytes under that name); stb_image has no ICO reader.
bool decodeIco(const std::vector<unsigned char>& bytes, int& outW, int& outH, std::vector<uint8_t>& outPixels)
{
    if (bytes.size() < 6 || readLe16(bytes.data()) != 0 || readLe16(bytes.data() + 2) != 1)
        return false;
    const int count = static_cast<int>(readLe16(bytes.data() + 4));
    if (count <= 0 || bytes.size() < 6 + static_cast<std::size_t>(count) * 16)
        return false;
    int best = -1;
    long bestScore = -1;
    for (int i = 0; i < count; ++i) {
        const unsigned char* entry = bytes.data() + 6 + static_cast<std::size_t>(i) * 16;
        const int width = entry[0] ? entry[0] : 256;
        const int height = entry[1] ? entry[1] : 256;
        const int bits = static_cast<int>(readLe16(entry + 6));
        const long score = static_cast<long>(width) * height * (bits > 0 ? bits : 32);
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    if (best < 0)
        return false;
    const unsigned char* entry = bytes.data() + 6 + static_cast<std::size_t>(best) * 16;
    const uint32_t size = readLe32(entry + 8);
    const uint32_t offset = readLe32(entry + 12);
    if (size == 0 || offset > bytes.size() || size > bytes.size() - offset)
        return false;
    const unsigned char* data = bytes.data() + offset;
    if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        int w = 0, h = 0, components = 0;
        unsigned char* decoded = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &components, 4);
        if (!decoded || w <= 0 || h <= 0) {
            if (decoded)
                stbi_image_free(decoded);
            return false;
        }
        outW = w;
        outH = h;
        outPixels.assign(decoded, decoded + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        stbi_image_free(decoded);
        return true;
    }
    if (size < 40)
        return false;
    const uint32_t headerSize = readLe32(data);
    const int dibWidth = static_cast<int>(readLe32(data + 4));
    const int dibHeightField = static_cast<int>(readLe32(data + 8));
    const int planes = static_cast<int>(readLe16(data + 12));
    const int bitCount = static_cast<int>(readLe16(data + 14));
    const uint32_t compression = readLe32(data + 16);
    if (headerSize < 40 || dibWidth <= 0 || planes != 1 || (bitCount != 32 && bitCount != 24) || (compression != 0 && compression != 3))
        return false;
    const bool topDown = dibHeightField < 0;
    const int height = topDown ? -dibHeightField : dibHeightField / 2;
    const int width = dibWidth;
    if (height <= 0 || width > 1024 || height > 1024)
        return false;
    const std::size_t pixelOffset = headerSize;
    const std::size_t rowStride = ((static_cast<std::size_t>(width) * static_cast<std::size_t>(bitCount) + 31) / 32) * 4;
    const std::size_t maskStride = ((static_cast<std::size_t>(width) + 31) / 32) * 4;
    if (pixelOffset > size || rowStride * static_cast<std::size_t>(height) > size - pixelOffset)
        return false;
    const std::size_t maskOffset = pixelOffset + rowStride * static_cast<std::size_t>(height);
    const bool hasMask = maskOffset <= size && maskStride * static_cast<std::size_t>(height) <= size - maskOffset;
    bool hasAlpha = false;
    if (bitCount == 32) {
        for (std::size_t i = 3; i < rowStride * static_cast<std::size_t>(height); i += 4) {
            if (data[pixelOffset + i] != 0) {
                hasAlpha = true;
                break;
            }
        }
    }
    const bool useMaskAlpha = hasMask && (bitCount == 24 || !hasAlpha);
    const bool forceOpaque = bitCount == 32 && !hasAlpha && !hasMask;
    outW = width;
    outH = height;
    outPixels.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 0);
    for (int y = 0; y < height; ++y) {
        const int sourceRow = topDown ? y : (height - 1 - y);
        const unsigned char* row = data + pixelOffset + static_cast<std::size_t>(sourceRow) * rowStride;
        const unsigned char* maskRow = hasMask ? data + maskOffset + static_cast<std::size_t>(sourceRow) * maskStride : nullptr;
        for (int x = 0; x < width; ++x) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (bitCount == 32) {
                b = row[x * 4];
                g = row[x * 4 + 1];
                r = row[x * 4 + 2];
                a = forceOpaque ? 255 : row[x * 4 + 3];
            } else {
                b = row[x * 3];
                g = row[x * 3 + 1];
                r = row[x * 3 + 2];
            }
            if (useMaskAlpha && maskRow) {
                const bool transparent = (maskRow[x / 8] & (1 << (7 - (x % 8)))) != 0;
                a = transparent ? 0 : 255;
            }
            uint8_t* dst = outPixels.data()
                + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4;
            dst[0] = r;
            dst[1] = g;
            dst[2] = b;
            dst[3] = a;
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Path
// ---------------------------------------------------------------------------------------------

void GraphicsPath::AddArc(float x, float y, float width, float height, float startAngle, float sweepAngle)
{
    std::vector<PointF> arc = sampleArcPoints(x, y, width, height, startAngle, sweepAngle);
    if (arc.empty())
        return;
    if (figures.empty() || figures.back().closed)
        figures.push_back(Figure {});
    Figure& figure = figures.back();
    if (!figure.points.empty() && !nearlySame(figure.points.back(), arc.front()))
        figure.points.push_back(arc.front());
    for (std::size_t i = figure.points.empty() ? 0 : 1; i < arc.size(); ++i)
        figure.points.push_back(arc[i]);
}

void GraphicsPath::AddRectangle(const RectF& rect)
{
    Figure figure;
    figure.points = { PointF(rect.x, rect.y), PointF(rect.x + rect.Width, rect.y),
        PointF(rect.x + rect.Width, rect.y + rect.Height), PointF(rect.x, rect.y + rect.Height) };
    figure.closed = true;
    figures.push_back(std::move(figure));
}

void GraphicsPath::AddLine(float x1, float y1, float x2, float y2)
{
    if (figures.empty() || figures.back().closed)
        figures.push_back(Figure {});
    Figure& figure = figures.back();
    const PointF start(x1, y1);
    const PointF end(x2, y2);
    if (figure.points.empty() || !nearlySame(figure.points.back(), start))
        figure.points.push_back(start);
    if (!nearlySame(figure.points.back(), end))
        figure.points.push_back(end);
}

void GraphicsPath::CloseFigure()
{
    if (figures.empty() || figures.back().closed)
        return;
    Figure& figure = figures.back();
    figure.closed = true;
    if (figure.points.size() > 2 && nearlySame(figure.points.front(), figure.points.back()))
        figure.points.pop_back();
}

// ---------------------------------------------------------------------------------------------
// Bitmap
// ---------------------------------------------------------------------------------------------

Bitmap::Bitmap(int width, int height, int)
    : width_(std::max(0, width))
    , height_(std::max(0, height))
{
    g_bitmaps.insert(this);
    if (width_ <= 0 || height_ <= 0) {
        status_ = GenericError;
        return;
    }
    pixels_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4, 0);
    status_ = Ok;
}

Bitmap::Bitmap(const wchar_t* filename)
{
    g_bitmaps.insert(this);
    std::vector<unsigned char> bytes;
    if (!filename || !readWideBytes(filename, bytes))
        return;
    int w = 0, h = 0;
    std::vector<uint8_t> icoPixels;
    if (decodeIco(bytes, w, h, icoPixels)) {
        width_ = w;
        height_ = h;
        pixels_ = std::move(icoPixels);
        status_ = Ok;
        return;
    }
    int components = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &components, 4);
    if (!data || w <= 0 || h <= 0) {
        if (data)
            stbi_image_free(data);
        return;
    }
    width_ = w;
    height_ = h;
    pixels_.assign(data, data + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    stbi_image_free(data);
    status_ = Ok;
}

Bitmap::~Bitmap()
{
    g_bitmaps.erase(this);
    if (texture_ && textureRenderer_)
        SDL_DestroyTexture(texture_);
    texture_ = nullptr;
    textureRenderer_ = nullptr;
}

Bitmap* Bitmap::Clone(int x, int y, int width, int height, int pixelFormat)
{
    if (status_ != Ok || width <= 0 || height <= 0) {
        Bitmap* bad = new Bitmap(0, 0, pixelFormat);
        return bad;
    }
    Bitmap* copy = new Bitmap(width, height, pixelFormat);
    if (copy->status_ != Ok) {
        delete copy;
        Bitmap* bad = new Bitmap(0, 0, pixelFormat);
        return bad;
    }
    for (int row = 0; row < height; ++row) {
        const int sy = y + row;
        if (sy < 0 || sy >= height_)
            continue;
        for (int col = 0; col < width; ++col) {
            const int sx = x + col;
            if (sx < 0 || sx >= width_)
                continue;
            const std::size_t src = (static_cast<std::size_t>(sy) * width_ + sx) * 4;
            const std::size_t dst = (static_cast<std::size_t>(row) * width + col) * 4;
            std::memcpy(&copy->pixels_[dst], &pixels_[src], 4);
        }
    }
    return copy;
}

void Bitmap::blendPixel(int x, int y, const Color& color)
{
    if (x < 0 || y < 0 || x >= width_ || y >= height_)
        return;
    uint8_t* p = &pixels_[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)) * 4];
    const float sa = color.a / 255.0f;
    if (sa <= 0.0f)
        return;
    if (sa >= 1.0f) {
        p[0] = color.r;
        p[1] = color.g;
        p[2] = color.b;
        p[3] = 255;
        return;
    }
    const float da = p[3] / 255.0f;
    const float oa = sa + da * (1.0f - sa);
    if (oa <= 0.0f)
        return;
    const float inv = da * (1.0f - sa);
    p[0] = toByte((color.r * sa + p[0] * inv) / oa);
    p[1] = toByte((color.g * sa + p[1] * inv) / oa);
    p[2] = toByte((color.b * sa + p[2] * inv) / oa);
    p[3] = toByte(oa * 255.0f);
}

// Frees text glyph textures and bitmap textures that belong to renderer. Call this before
// SDL_DestroyRenderer.
void ReleaseRenderer(SDL_Renderer* renderer)
{
    if (!renderer)
        return;
    auto it = g_textCaches.find(renderer);
    if (it != g_textCaches.end()) {
        for (auto& entry : it->second->glyphs) {
            if (entry.second.texture)
                SDL_DestroyTexture(entry.second.texture);
        }
        delete it->second;
        g_textCaches.erase(it);
    }
    for (Bitmap* bitmap : g_bitmaps) {
        if (bitmap && bitmap->textureRenderer_ == renderer) {
            if (bitmap->texture_)
                SDL_DestroyTexture(bitmap->texture_);
            bitmap->texture_ = nullptr;
            bitmap->textureRenderer_ = nullptr;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Graphics
// ---------------------------------------------------------------------------------------------

Graphics::Graphics(SDL_Renderer* renderer)
    : renderer_(renderer)
{
    if (renderer_) {
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(renderer_, nullptr);
    }
}

Graphics::Graphics(Bitmap* target)
    : bitmap_(target)
{
    if (bitmap_) {
        state_.clipActive = true;
        state_.clipX = 0.0f;
        state_.clipY = 0.0f;
        state_.clipW = static_cast<float>(bitmap_->width_);
        state_.clipH = static_cast<float>(bitmap_->height_);
        state_.clipPolygon = rectPolygon(0.0f, 0.0f, state_.clipW, state_.clipH);
    }
}

Graphics::~Graphics()
{
    if (renderer_) {
        SDL_SetRenderClipRect(renderer_, nullptr);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    }
}

GraphicsState Graphics::Save()
{
    saved_.push_back(state_);
    return GraphicsState { static_cast<int>(saved_.size()) };
}

void Graphics::Restore(GraphicsState state)
{
    if (state.depth <= 0 || state.depth > static_cast<int>(saved_.size()))
        return;
    state_ = saved_[static_cast<std::size_t>(state.depth - 1)];
    saved_.resize(static_cast<std::size_t>(state.depth - 1));
    applyClip();
}

void Graphics::applyClip()
{
    if (!renderer_)
        return;
    if (!state_.clipActive) {
        SDL_SetRenderClipRect(renderer_, nullptr);
        return;
    }
    if (state_.clipPolygon.size() < 3) {
        SDL_Rect empty { 0, 0, 0, 0 };
        SDL_SetRenderClipRect(renderer_, &empty);
        return;
    }
    float minX = state_.clipPolygon[0].x;
    float minY = state_.clipPolygon[0].y;
    float maxX = minX;
    float maxY = minY;
    for (const PointF& p : state_.clipPolygon) {
        minX = std::min(minX, p.x);
        minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x);
        maxY = std::max(maxY, p.y);
    }
    SDL_Rect rect { static_cast<int>(std::floor(minX)), static_cast<int>(std::floor(minY)),
        static_cast<int>(std::ceil(maxX) - std::floor(minX)), static_cast<int>(std::ceil(maxY) - std::floor(minY)) };
    if (rect.w <= 0 || rect.h <= 0) {
        rect = { 0, 0, 0, 0 };
    }
    SDL_SetRenderClipRect(renderer_, &rect);
}

void Graphics::SetClip(const Rect& rect)
{
    state_.clipActive = true;
    state_.clipX = static_cast<float>(rect.x);
    state_.clipY = static_cast<float>(rect.y);
    state_.clipW = static_cast<float>(rect.Width);
    state_.clipH = static_cast<float>(rect.Height);
    state_.clipPolygon = rectPolygon(state_.clipX, state_.clipY, state_.clipW, state_.clipH);
    applyClip();
}

void Graphics::SetClip(const GraphicsPath* path, CombineMode mode)
{
    std::vector<PointF> poly;
    if (path) {
        for (const GraphicsPath::Figure& figure : path->figures) {
            std::vector<PointF> fig = figure.points;
            if (fig.size() < 3)
                continue;
            if (poly.empty()) {
                poly = fig;
            } else {
                // Simple union approximation by bounding box is not needed for the caller
                // (rounded address field); keep the first figure.
                break;
            }
        }
    }
    state_.clipActive = true;
    if (mode == CombineModeIntersect && !state_.clipPolygon.empty()) {
        state_.clipPolygon = clipConvexPolygon(poly, state_.clipPolygon);
    } else {
        state_.clipPolygon = poly;
    }
    applyClip();
}

Color Graphics::gradientColorAt(const LinearGradientBrush* brush, const PointF& point) const
{
    if (!brush)
        return Color();
    const float dx = static_cast<float>(brush->p2.x - brush->p1.x);
    const float dy = static_cast<float>(brush->p2.y - brush->p1.y);
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 1e-6f
        ? ((point.x - static_cast<float>(brush->p1.x)) * dx + (point.y - static_cast<float>(brush->p1.y)) * dy) / len2
        : 0.0f;
    return lerpColor(brush->c1, brush->c2, t);
}

void Graphics::emitTriangle(const PointF& a, const PointF& b, const PointF& c, const Color& color,
    const LinearGradientBrush* gradient)
{
    fillPolygon({ a, b, c }, color, gradient);
}

void Graphics::emitQuad(const PointF& a, const PointF& b, const PointF& c, const PointF& d, const Color& color,
    const LinearGradientBrush* gradient)
{
    emitTriangle(a, b, c, color, gradient);
    emitTriangle(a, c, d, color, gradient);
}

void Graphics::emitPolygon(const std::vector<PointF>& polygon, const Color& color,
    const LinearGradientBrush* gradient)
{
    fillPolygon(polygon, color, gradient);
}

void Graphics::emitDisc(const PointF& center, float radius, const Color& color)
{
    if (radius <= 0.0f || !renderer_)
        return;
    const int count = 20;
    std::vector<PointF> disc;
    disc.reserve(count);
    for (int i = 0; i < count; ++i) {
        const float a = (360.0f * static_cast<float>(i) / static_cast<float>(count)) * (kPi / 180.0f);
        disc.push_back(PointF(center.x + std::cos(a) * radius, center.y + std::sin(a) * radius));
    }
    for (int i = 0; i < count; ++i)
        emitTriangle(center, disc[static_cast<std::size_t>(i)], disc[static_cast<std::size_t>((i + 1) % count)], color, nullptr);
}

void Graphics::fillPolygon(const std::vector<PointF>& polygon, const Color& color,
    const LinearGradientBrush* gradient)
{
    if (!renderer_ || polygon.size() < 3)
        return;
    std::vector<PointF> clipped = polygon;
    if (state_.clipActive) {
        if (state_.clipPolygon.size() < 3)
            return;
        clipped = clipConvexPolygon(polygon, state_.clipPolygon);
        if (clipped.size() < 3)
            return;
    }
    const std::vector<int> triangles = triangulate(clipped);
    if (triangles.empty())
        return;
    std::vector<SDL_Vertex> vertices(clipped.size());
    for (std::size_t i = 0; i < clipped.size(); ++i) {
        const Color c = gradient ? gradientColorAt(gradient, clipped[i]) : color;
        vertices[i].position = SDL_FPoint { clipped[i].x, clipped[i].y };
        vertices[i].color = toFColor(c);
        vertices[i].tex_coord = SDL_FPoint { 0.0f, 0.0f };
    }
    std::vector<int> indices(triangles.size());
    for (std::size_t i = 0; i < triangles.size(); ++i)
        indices[i] = triangles[i];
    SDL_RenderGeometry(renderer_, nullptr, vertices.data(), static_cast<int>(vertices.size()),
        indices.data(), static_cast<int>(indices.size()));
}

void Graphics::FillRectangle(const SolidBrush* brush, float x, float y, float w, float h)
{
    if (!brush || w <= 0.0f || h <= 0.0f)
        return;
    if (bitmap_) {
        const int left = std::max(0, static_cast<int>(std::floor(x)));
        const int top = std::max(0, static_cast<int>(std::floor(y)));
        int right = std::min(bitmap_->width_, static_cast<int>(std::ceil(x + w)));
        int bottom = std::min(bitmap_->height_, static_cast<int>(std::ceil(y + h)));
        if (state_.clipActive) {
            right = std::min(right, static_cast<int>(std::ceil(state_.clipX + state_.clipW)));
            bottom = std::min(bottom, static_cast<int>(std::ceil(state_.clipY + state_.clipH)));
        }
        for (int py = top; py < bottom; ++py) {
            for (int px = left; px < right; ++px)
                bitmap_->blendPixel(px, py, brush->color);
        }
        return;
    }
    fillPolygon(rectPolygon(x, y, w, h), brush->color, nullptr);
}

void Graphics::FillRectangle(const LinearGradientBrush* brush, float x, float y, float w, float h)
{
    if (!brush || w <= 0.0f || h <= 0.0f)
        return;
    if (bitmap_) {
        const int left = std::max(0, static_cast<int>(std::floor(x)));
        const int top = std::max(0, static_cast<int>(std::floor(y)));
        int right = std::min(bitmap_->width_, static_cast<int>(std::ceil(x + w)));
        int bottom = std::min(bitmap_->height_, static_cast<int>(std::ceil(y + h)));
        if (state_.clipActive) {
            right = std::min(right, static_cast<int>(std::ceil(state_.clipX + state_.clipW)));
            bottom = std::min(bottom, static_cast<int>(std::ceil(state_.clipY + state_.clipH)));
        }
        for (int py = top; py < bottom; ++py) {
            for (int px = left; px < right; ++px) {
                const Color c = gradientColorAt(brush, PointF(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f));
                bitmap_->blendPixel(px, py, c);
            }
        }
        return;
    }
    fillPolygon(rectPolygon(x, y, w, h), Color(), brush);
}

void Graphics::FillPath(const SolidBrush* brush, const GraphicsPath* path)
{
    if (!brush || !path)
        return;
    for (const GraphicsPath::Figure& figure : path->figures) {
        if (figure.points.size() < 3)
            continue;
        if (bitmap_) {
            // Simple scanline fill for a software bitmap target.
            float minY = figure.points[0].y;
            float maxY = minY;
            for (const PointF& p : figure.points) {
                minY = std::min(minY, p.y);
                maxY = std::max(maxY, p.y);
            }
            const int top = std::max(0, static_cast<int>(std::floor(minY)));
            const int bottom = std::min(bitmap_->height_, static_cast<int>(std::ceil(maxY)));
            std::vector<PointF> poly = figure.points;
            if (state_.clipActive)
                poly = clipConvexPolygon(poly, state_.clipPolygon);
            if (poly.size() < 3)
                continue;
            for (int py = top; py < bottom; ++py) {
                const float sy = static_cast<float>(py) + 0.5f;
                std::vector<float> xs;
                for (std::size_t i = 0; i < poly.size(); ++i) {
                    const PointF& a = poly[i];
                    const PointF& b = poly[(i + 1) % poly.size()];
                    if ((a.y <= sy && b.y > sy) || (b.y <= sy && a.y > sy)) {
                        const float t = (sy - a.y) / (b.y - a.y);
                        xs.push_back(a.x + (b.x - a.x) * t);
                    }
                }
                std::sort(xs.begin(), xs.end());
                for (std::size_t i = 0; i + 1 < xs.size(); i += 2) {
                    const int left = std::max(0, static_cast<int>(std::floor(xs[i])));
                    const int right = std::min(bitmap_->width_, static_cast<int>(std::ceil(xs[i + 1])));
                    for (int px = left; px < right; ++px)
                        bitmap_->blendPixel(px, py, brush->color);
                }
            }
        } else {
            fillPolygon(figure.points, brush->color, nullptr);
        }
    }
}

void Graphics::FillPath(const LinearGradientBrush* brush, const GraphicsPath* path)
{
    if (!brush || !path)
        return;
    for (const GraphicsPath::Figure& figure : path->figures) {
        if (figure.points.size() >= 3 && !bitmap_)
            fillPolygon(figure.points, Color(), brush);
    }
}

void Graphics::strokePolyline(const std::vector<PointF>& points, bool closed, const Pen* pen)
{
    if (!pen || points.size() < 2 || pen->width <= 0.0f)
        return;
    const int n = static_cast<int>(points.size());
    const float half = pen->width * 0.5f;
    if (bitmap_) {
        const int left = state_.clipActive ? std::max(0, static_cast<int>(std::floor(state_.clipX))) : 0;
        const int top = state_.clipActive ? std::max(0, static_cast<int>(std::floor(state_.clipY))) : 0;
        const int right = state_.clipActive
            ? std::min(bitmap_->width_, static_cast<int>(std::ceil(state_.clipX + state_.clipW)))
            : bitmap_->width_;
        const int bottom = state_.clipActive
            ? std::min(bitmap_->height_, static_cast<int>(std::ceil(state_.clipY + state_.clipH)))
            : bitmap_->height_;
        const int thickness = std::max(1, static_cast<int>(std::lround(pen->width)));
        const int segments = closed && n > 2 ? n : n - 1;
        for (int i = 0; i < segments; ++i) {
            const PointF& a = points[static_cast<std::size_t>(i)];
            const PointF& b = points[static_cast<std::size_t>((i + 1) >= n ? 0 : i + 1)];
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            const int steps = std::max(1, static_cast<int>(std::ceil(std::max(std::fabs(dx), std::fabs(dy)))));
            for (int s = 0; s <= steps; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(steps);
                const int px = static_cast<int>(std::lround(a.x + dx * t));
                const int py = static_cast<int>(std::lround(a.y + dy * t));
                for (int oy = 0; oy < thickness; ++oy) {
                    const int yy = py + oy - (thickness - 1) / 2;
                    for (int ox = 0; ox < thickness; ++ox) {
                        const int xx = px + ox - (thickness - 1) / 2;
                        if (xx >= left && xx < right && yy >= top && yy < bottom)
                            bitmap_->blendPixel(xx, yy, pen->color);
                    }
                }
            }
        }
        return;
    }
    auto segmentNormal = [](const PointF& a, const PointF& b, PointF& out) -> bool {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::hypot(dx, dy);
        if (len < 1e-6f)
            return false;
        out = PointF(-dy / len, dx / len);
        return true;
    };
    const bool closedValid = closed && n > 2;
    std::vector<PointF> normals(points.size());
    for (int i = 0; i < n; ++i) {
        PointF prevNormal;
        PointF nextNormal;
        bool hasPrev = false;
        bool hasNext = false;
        if (closedValid) {
            hasPrev = segmentNormal(points[static_cast<std::size_t>((i + n - 1) % n)], points[static_cast<std::size_t>(i)], prevNormal);
            hasNext = segmentNormal(points[static_cast<std::size_t>(i)], points[static_cast<std::size_t>((i + 1) % n)], nextNormal);
        } else {
            if (i > 0)
                hasPrev = segmentNormal(points[static_cast<std::size_t>(i - 1)], points[static_cast<std::size_t>(i)], prevNormal);
            if (i + 1 < n)
                hasNext = segmentNormal(points[static_cast<std::size_t>(i)], points[static_cast<std::size_t>(i + 1)], nextNormal);
        }
        PointF normal;
        if (hasPrev && hasNext) {
            const float mx = prevNormal.x + nextNormal.x;
            const float my = prevNormal.y + nextNormal.y;
            const float len = std::hypot(mx, my);
            if (len < 1e-4f) {
                normal = prevNormal;
            } else {
                normal = PointF(mx / len, my / len);
                const float dot = normal.x * nextNormal.x + normal.y * nextNormal.y;
                float scale = dot > 0.25f ? 1.0f / dot : 4.0f;
                scale = std::min(scale, 2.5f);
                normal.x *= scale;
                normal.y *= scale;
            }
        } else if (hasPrev) {
            normal = prevNormal;
        } else if (hasNext) {
            normal = nextNormal;
        }
        normals[static_cast<std::size_t>(i)] = normal;
    }
    const int segments = closedValid ? n : n - 1;
    for (int i = 0; i < segments; ++i) {
        const int j = (i + 1) >= n ? 0 : i + 1;
        const PointF& a = points[static_cast<std::size_t>(i)];
        const PointF& b = points[static_cast<std::size_t>(j)];
        const PointF& na = normals[static_cast<std::size_t>(i)];
        const PointF& nb = normals[static_cast<std::size_t>(j)];
        const PointF p0(a.x + na.x * half, a.y + na.y * half);
        const PointF p1(a.x - na.x * half, a.y - na.y * half);
        const PointF p2(b.x - nb.x * half, b.y - nb.y * half);
        const PointF p3(b.x + nb.x * half, b.y + nb.y * half);
        emitQuad(p0, p1, p2, p3, pen->color, nullptr);
    }
    if (pen->join == LineJoinRound) {
        const int start = closedValid ? 0 : 1;
        const int end = closedValid ? n : n - 1;
        for (int i = start; i < end; ++i)
            emitDisc(points[static_cast<std::size_t>(i)], half, pen->color);
    }
    if (!closedValid) {
        if (pen->startCap == LineCapRound)
            emitDisc(points.front(), half, pen->color);
        if (pen->endCap == LineCapRound)
            emitDisc(points.back(), half, pen->color);
    }
}

void Graphics::strokeEllipse(float x, float y, float w, float h, float startAngle, float sweepAngle, bool closed,
    const Pen* pen)
{
    std::vector<PointF> pts = sampleArcPoints(x, y, w, h, startAngle, sweepAngle);
    if (closed && pts.size() > 1 && nearlySame(pts.front(), pts.back()))
        pts.pop_back();
    strokePolyline(pts, closed, pen);
}

void Graphics::DrawPath(const Pen* pen, const GraphicsPath* path)
{
    if (!pen || !path)
        return;
    for (const GraphicsPath::Figure& figure : path->figures)
        strokePolyline(figure.points, figure.closed, pen);
}

void Graphics::FillPolygon(const SolidBrush* brush, const PointF* points, int count)
{
    if (!brush || !points || count < 3)
        return;
    std::vector<PointF> poly(points, points + count);
    if (bitmap_) {
        GraphicsPath path;
        GraphicsPath::Figure figure;
        figure.points = poly;
        figure.closed = true;
        path.figures.push_back(figure);
        FillPath(brush, &path);
        return;
    }
    fillPolygon(poly, brush->color, nullptr);
}

void Graphics::DrawPolygon(const Pen* pen, const PointF* points, int count)
{
    if (!pen || !points || count < 2)
        return;
    strokePolyline(std::vector<PointF>(points, points + count), count > 2, pen);
}

void Graphics::FillEllipse(const SolidBrush* brush, float x, float y, float w, float h)
{
    if (!brush || w <= 0.0f || h <= 0.0f)
        return;
    if (bitmap_) {
        GraphicsPath path;
        GraphicsPath::Figure figure;
        figure.points = ellipsePolygon(x, y, w, h);
        figure.closed = true;
        path.figures.push_back(figure);
        FillPath(brush, &path);
        return;
    }
    fillPolygon(ellipsePolygon(x, y, w, h), brush->color, nullptr);
}

void Graphics::DrawEllipse(const Pen* pen, float x, float y, float w, float h)
{
    if (!pen || w <= 0.0f || h <= 0.0f)
        return;
    strokeEllipse(x, y, w, h, 0.0f, 360.0f, true, pen);
}

void Graphics::DrawLine(const Pen* pen, float x1, float y1, float x2, float y2)
{
    strokePolyline({ PointF(x1, y1), PointF(x2, y2) }, false, pen);
}

void Graphics::DrawLines(const Pen* pen, const PointF* points, int count)
{
    if (!pen || !points || count < 2)
        return;
    strokePolyline(std::vector<PointF>(points, points + count), false, pen);
}

void Graphics::DrawRectangle(const Pen* pen, float x, float y, float w, float h)
{
    if (!pen || w <= 0.0f || h <= 0.0f)
        return;
    strokePolyline(rectPolygon(x, y, w, h), true, pen);
}

void Graphics::DrawArc(const Pen* pen, float x, float y, float w, float h, float startAngle, float sweepAngle)
{
    if (!pen || w <= 0.0f || h <= 0.0f)
        return;
    strokeEllipse(x, y, w, h, startAngle, sweepAngle, false, pen);
}

void Graphics::DrawImage(Bitmap* bitmap, const Rect& dest)
{
    if (!bitmap)
        return;
    DrawImage(bitmap, dest, 0.0f, 0.0f, static_cast<float>(bitmap->width_), static_cast<float>(bitmap->height_), UnitPixel);
}

void Graphics::DrawImage(Bitmap* bitmap, const Rect& dest, float srcX, float srcY, float srcW, float srcH, Unit)
{
    if (!renderer_ || !bitmap || bitmap->status_ != Ok || bitmap->width_ <= 0 || bitmap->height_ <= 0)
        return;
    if (!bitmap->texture_ || bitmap->textureRenderer_ != renderer_) {
        if (bitmap->texture_ && bitmap->textureRenderer_ == nullptr)
            bitmap->texture_ = nullptr;
        SDL_Texture* texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
            bitmap->width_, bitmap->height_);
        if (!texture)
            return;
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(texture, nullptr, bitmap->pixels_.data(), bitmap->width_ * 4);
        bitmap->texture_ = texture;
        bitmap->textureRenderer_ = renderer_;
    }
    SDL_SetTextureScaleMode(bitmap->texture_, SDL_SCALEMODE_LINEAR);
    const SDL_FRect src { srcX, srcY, srcW, srcH };
    const SDL_FRect dst { static_cast<float>(dest.x), static_cast<float>(dest.y), static_cast<float>(dest.Width),
        static_cast<float>(dest.Height) };
    SDL_RenderTexture(renderer_, bitmap->texture_, &src, &dst);
}

void Graphics::drawTextSdl(const wchar_t* text, int length, const Font* font, const RectF& layout,
    const StringFormat* format, const SolidBrush* brush)
{
    if (!renderer_ || !text || !font || !brush)
        return;
    const int style = font->style & 3;
    const int px = std::max(1, std::min(400, static_cast<int>(std::lround(font->size))));
    float scale = 1.0f, ascentUnits = 0.0f, descentUnits = 0.0f, lineGapUnits = 0.0f;
    if (!faceMetrics(style, px, scale, ascentUnits, descentUnits, lineGapUnits))
        return;
    const float ascent = ascentUnits;
    float lineHeight = ascentUnits - descentUnits + lineGapUnits;
    if (lineHeight < 1.0f)
        lineHeight = static_cast<float>(px) * 1.2f;
    const bool noWrap = format && (format->flags & StringFormatFlagsNoWrap) != 0;
    const StringTrimming trimming = format ? format->trimming : StringTrimmingNone;
    const float maxWidth = std::max(1.0f, layout.Width);
    const int maxLines = std::max(1, static_cast<int>(std::floor(std::max(1.0f, layout.Height) / lineHeight + 0.001f)));
    std::vector<uint32_t> cps = decodeWide(text, length);
    const std::vector<uint32_t> ellipsis = ellipsisCodepoints(style);

    std::vector<std::vector<uint32_t>> lines;
    bool truncated = false;
    const bool wrap = trimming == StringTrimmingEllipsisWord && !noWrap;
    if (wrap) {
        auto wrapParagraph = [&](const std::vector<uint32_t>& paragraph) {
            if (paragraph.empty()) {
                lines.push_back({});
                return;
            }
            std::vector<uint32_t> line;
            float lineWidth = 0.0f;
            std::size_t lastBreak = static_cast<std::size_t>(-1);
            auto measureLine = [&]() {
                return measureCps(style, px, line);
            };
            for (uint32_t cp : paragraph) {
                const float adv = advanceFor(style, px, cp, line.empty() ? 0 : line.back(), !line.empty());
                if (!line.empty() && lineWidth + adv > maxWidth) {
                    if (lastBreak != static_cast<std::size_t>(-1) && lastBreak > 0 && lastBreak < line.size()) {
                        std::vector<uint32_t> rest(line.begin() + static_cast<std::ptrdiff_t>(lastBreak), line.end());
                        line.resize(lastBreak);
                        while (!line.empty() && line.back() == ' ')
                            line.pop_back();
                        lines.push_back(line);
                        line = rest;
                        while (!line.empty() && line.front() == ' ')
                            line.erase(line.begin());
                        lineWidth = measureLine();
                        lastBreak = static_cast<std::size_t>(-1);
                        for (std::size_t k = 0; k < line.size(); ++k) {
                            if (line[k] == ' ')
                                lastBreak = k + 1;
                        }
                    } else {
                        lines.push_back(line);
                        line.clear();
                        lineWidth = 0.0f;
                        lastBreak = static_cast<std::size_t>(-1);
                    }
                }
                const float adv2 = advanceFor(style, px, cp, line.empty() ? 0 : line.back(), !line.empty());
                line.push_back(cp);
                lineWidth += adv2;
                if (cp == ' ')
                    lastBreak = line.size();
            }
            while (!line.empty() && line.back() == ' ')
                line.pop_back();
            if (!line.empty() || lines.empty())
                lines.push_back(line);
        };
        std::vector<uint32_t> paragraph;
        for (std::size_t i = 0; i <= cps.size(); ++i) {
            if (i == cps.size() || cps[i] == '\n') {
                wrapParagraph(paragraph);
                paragraph.clear();
            } else {
                paragraph.push_back(cps[i]);
            }
        }
        if (static_cast<int>(lines.size()) > maxLines) {
            lines.resize(static_cast<std::size_t>(maxLines));
            truncated = true;
        }
    } else {
        std::vector<uint32_t> line;
        line.reserve(cps.size());
        for (uint32_t cp : cps)
            line.push_back(cp == '\n' ? ' ' : cp);
        if (trimming == StringTrimmingEllipsisCharacter || trimming == StringTrimmingEllipsisWord
            || trimming == StringTrimmingCharacter) {
            if (measureCps(style, px, line) > maxWidth) {
                const float ellipsisWidth = measureCps(style, px, ellipsis);
                while (!line.empty() && measureCps(style, px, line) + ellipsisWidth > maxWidth)
                    line.pop_back();
                if (measureCps(style, px, line) + ellipsisWidth <= maxWidth)
                    line.insert(line.end(), ellipsis.begin(), ellipsis.end());
                else if (ellipsisWidth <= maxWidth)
                    line = ellipsis;
                else
                    line.clear();
                truncated = true;
            }
        }
        lines.push_back(line);
    }
    if (truncated && !lines.empty()) {
        std::vector<uint32_t>& last = lines.back();
        const float ellipsisWidth = measureCps(style, px, ellipsis);
        while (!last.empty() && measureCps(style, px, last) + ellipsisWidth > maxWidth)
            last.pop_back();
        if (measureCps(style, px, last) + ellipsisWidth <= maxWidth)
            last.insert(last.end(), ellipsis.begin(), ellipsis.end());
    }

    const float blockHeight = static_cast<float>(lines.size()) * lineHeight;
    float top = layout.y;
    if (format && format->lineAlignment == StringAlignmentCenter)
        top = layout.y + (layout.Height - blockHeight) * 0.5f;
    else if (format && format->lineAlignment == StringAlignmentFar)
        top = layout.y + layout.Height - blockHeight;
    for (std::size_t li = 0; li < lines.size(); ++li) {
        const std::vector<uint32_t>& line = lines[li];
        const float width = measureCps(style, px, line);
        float x = layout.x;
        if (format && format->alignment == StringAlignmentCenter)
            x = layout.x + (layout.Width - width) * 0.5f;
        else if (format && format->alignment == StringAlignmentFar)
            x = layout.x + layout.Width - width;
        const float baseline = top + static_cast<float>(li) * lineHeight + ascent;
        float penX = x;
        uint32_t previous = 0;
        bool hasPrevious = false;
        for (uint32_t cp : line) {
            const float adv = advanceFor(style, px, cp, previous, hasPrevious);
            const Glyph& glyph = glyphFor(renderer_, style, px, cp);
            if (glyph.texture) {
                const SDL_FRect dst { penX + static_cast<float>(glyph.xoff), baseline + static_cast<float>(glyph.yoff),
                    static_cast<float>(glyph.w), static_cast<float>(glyph.h) };
                SDL_SetTextureColorMod(glyph.texture, brush->color.r, brush->color.g, brush->color.b);
                SDL_SetTextureAlphaMod(glyph.texture, brush->color.a);
                SDL_RenderTexture(renderer_, glyph.texture, nullptr, &dst);
            }
            penX += adv;
            previous = cp;
            hasPrevious = true;
        }
    }
}

void Graphics::DrawString(const wchar_t* text, int length, const Font* font, const RectF& layout,
    const StringFormat* format, const SolidBrush* brush)
{
    if (bitmap_)
        return;
    drawTextSdl(text, length, font, layout, format, brush);
}

} // namespace Gdiplus
