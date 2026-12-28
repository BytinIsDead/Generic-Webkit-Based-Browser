// Small GDI+ work-alike drawn with SDL3, used by the Windows frontend.
//
// The frontend paints its browser chrome with a subset of the GDI+ API (solid and gradient
// fills, rounded-rectangle paths, strokes, ellipses, polygon fills and text). This header
// provides that subset on top of an SDL3 renderer: shapes are drawn with SDL_RenderGeometry,
// images are SDL textures decoded with stb_image, and text is rasterized with stb_truetype
// from the Segoe UI font files. It needs no GDI+.
//
// A Graphics can also target a Bitmap (software canvas); that path only supports solid and
// gradient rectangles and thin lines, which is what the brushed-metal tile generator uses.
#pragma once

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Gdiplus {

using REAL = float;

struct Color {
    uint8_t a = 255;
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    Color() = default;
    Color(uint8_t a_, uint8_t r_, uint8_t g_, uint8_t b_)
        : a(a_)
        , r(r_)
        , g(g_)
        , b(b_)
    {
    }
};

struct Point {
    int x = 0;
    int y = 0;
    Point() = default;
    Point(int x_, int y_)
        : x(x_)
        , y(y_)
    {
    }
};

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
    PointF() = default;
    PointF(float x_, float y_)
        : x(x_)
        , y(y_)
    {
    }
};

struct Rect {
    int x = 0;
    int y = 0;
    int Width = 0;
    int Height = 0;
    Rect() = default;
    Rect(int x_, int y_, int w_, int h_)
        : x(x_)
        , y(y_)
        , Width(w_)
        , Height(h_)
    {
    }
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float Width = 0.0f;
    float Height = 0.0f;
    RectF() = default;
    RectF(float x_, float y_, float w_, float h_)
        : x(x_)
        , y(y_)
        , Width(w_)
        , Height(h_)
    {
    }
};

enum Status {
    Ok = 0,
    GenericError = 1,
};

enum SmoothingMode {
    SmoothingModeDefault = 0,
    SmoothingModeHighSpeed = 1,
    SmoothingModeHighQuality = 2,
    SmoothingModeNone = 3,
    SmoothingModeAntiAlias = 4,
};

enum TextRenderingHint {
    TextRenderingHintSystemDefault = 0,
    TextRenderingHintAntiAliasGridFit = 3,
};

enum InterpolationMode {
    InterpolationModeDefault = 0,
    InterpolationModeHighQualityBilinear = 7,
};

enum StringAlignment {
    StringAlignmentNear = 0,
    StringAlignmentCenter = 1,
    StringAlignmentFar = 2,
};

enum StringTrimming {
    StringTrimmingNone = 0,
    StringTrimmingCharacter = 1,
    StringTrimmingWord = 2,
    StringTrimmingEllipsisCharacter = 3,
    StringTrimmingEllipsisWord = 4,
};

enum StringFormatFlags {
    StringFormatFlagsDirectionRightToLeft = 0x00000001,
    StringFormatFlagsNoWrap = 0x00001000,
};

enum FontStyle {
    FontStyleRegular = 0,
    FontStyleBold = 1,
    FontStyleItalic = 2,
};

enum Unit {
    UnitWorld = 0,
    UnitDisplay = 1,
    UnitPixel = 2,
};

enum LineCap {
    LineCapFlat = 0,
    LineCapSquare = 1,
    LineCapRound = 2,
};

enum LineJoin {
    LineJoinMiter = 0,
    LineJoinBevel = 1,
    LineJoinRound = 2,
};

enum CombineMode {
    CombineModeReplace = 0,
    CombineModeIntersect = 1,
};

enum PixelFormat : int {
    PixelFormat32bppARGB = 0x0026200A,
    PixelFormat32bppPARGB = 0x000E200B,
};

struct GraphicsState {
    int depth = 0;
};

struct SolidBrush {
    Color color;
    explicit SolidBrush(const Color& c = Color())
        : color(c)
    {
    }
};

struct LinearGradientBrush {
    Point p1;
    Point p2;
    Color c1;
    Color c2;
    LinearGradientBrush(const Point& start, const Point& end, const Color& first, const Color& second)
        : p1(start)
        , p2(end)
        , c1(first)
        , c2(second)
    {
    }
};

struct Pen {
    Color color;
    float width = 1.0f;
    LineCap startCap = LineCapFlat;
    LineCap endCap = LineCapFlat;
    LineJoin join = LineJoinMiter;
    Pen(const Color& c, float w = 1.0f)
        : color(c)
        , width(w)
    {
    }
    void SetStartCap(LineCap cap) { startCap = cap; }
    void SetEndCap(LineCap cap) { endCap = cap; }
    void SetLineJoin(LineJoin value) { join = value; }
};

struct FontFamily {
    std::wstring name;
    explicit FontFamily(const wchar_t* n)
        : name(n ? n : L"")
    {
    }
};

struct Font {
    FontFamily* family = nullptr;
    float size = 12.0f;
    int style = FontStyleRegular;
    Font(FontFamily* f, float emSize, int fontStyle, Unit)
        : family(f)
        , size(emSize)
        , style(fontStyle)
    {
    }
};

struct StringFormat {
    StringAlignment alignment = StringAlignmentNear;
    StringAlignment lineAlignment = StringAlignmentNear;
    int flags = 0;
    StringTrimming trimming = StringTrimmingNone;
    void SetAlignment(StringAlignment value) { alignment = value; }
    void SetLineAlignment(StringAlignment value) { lineAlignment = value; }
    void SetFormatFlags(int value) { flags = value; }
    void SetTrimming(StringTrimming value) { trimming = value; }
};

struct GraphicsPath {
    struct Figure {
        std::vector<PointF> points;
        bool closed = false;
    };
    std::vector<Figure> figures;
    void AddArc(float x, float y, float width, float height, float startAngle, float sweepAngle);
    void AddRectangle(const RectF& rect);
    void AddLine(float x1, float y1, float x2, float y2);
    void CloseFigure();
};

struct Bitmap {
    Bitmap(int width, int height, int pixelFormat);
    explicit Bitmap(const wchar_t* filename);
    ~Bitmap();
    Bitmap(const Bitmap&) = delete;
    Bitmap& operator=(const Bitmap&) = delete;

    Status GetLastStatus() const { return status_; }
    int GetWidth() const { return width_; }
    int GetHeight() const { return height_; }
    Bitmap* Clone(int x, int y, int width, int height, int pixelFormat);

    // Internal: RGBA pixels, copied into an SDL texture on first use.
    int width_ = 0;
    int height_ = 0;
    Status status_ = GenericError;
    std::vector<uint8_t> pixels_;
    SDL_Texture* texture_ = nullptr;
    SDL_Renderer* textureRenderer_ = nullptr;

private:
    void blendPixel(int x, int y, const Color& color);
    friend class Graphics;
    friend void ReleaseRenderer(SDL_Renderer* renderer);
};

class Graphics {
public:
    explicit Graphics(SDL_Renderer* renderer);
    explicit Graphics(Bitmap* target);
    ~Graphics();
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;

    void SetSmoothingMode(SmoothingMode mode) { smoothing_ = mode; }
    void SetTextRenderingHint(TextRenderingHint hint) { textHint_ = hint; }
    void SetInterpolationMode(InterpolationMode mode) { interpolation_ = mode; }

    GraphicsState Save();
    void Restore(GraphicsState state);

    void SetClip(const Rect& rect);
    void SetClip(const GraphicsPath* path, CombineMode mode);

    void FillRectangle(const SolidBrush* brush, float x, float y, float w, float h);
    void FillRectangle(const LinearGradientBrush* brush, float x, float y, float w, float h);
    void FillPath(const SolidBrush* brush, const GraphicsPath* path);
    void FillPath(const LinearGradientBrush* brush, const GraphicsPath* path);
    void DrawPath(const Pen* pen, const GraphicsPath* path);
    void FillPolygon(const SolidBrush* brush, const PointF* points, int count);
    void DrawPolygon(const Pen* pen, const PointF* points, int count);
    void FillEllipse(const SolidBrush* brush, float x, float y, float w, float h);
    void DrawEllipse(const Pen* pen, float x, float y, float w, float h);
    void DrawLine(const Pen* pen, float x1, float y1, float x2, float y2);
    void DrawLines(const Pen* pen, const PointF* points, int count);
    void DrawRectangle(const Pen* pen, float x, float y, float w, float h);
    void DrawArc(const Pen* pen, float x, float y, float w, float h, float startAngle, float sweepAngle);
    void DrawString(const wchar_t* text, int length, const Font* font, const RectF& layout,
        const StringFormat* format, const SolidBrush* brush);
    void DrawImage(Bitmap* bitmap, const Rect& dest);
    void DrawImage(Bitmap* bitmap, const Rect& dest, float srcX, float srcY, float srcW, float srcH, Unit unit);

private:
    struct State {
        bool clipActive = false;
        float clipX = 0.0f;
        float clipY = 0.0f;
        float clipW = 0.0f;
        float clipH = 0.0f;
        std::vector<PointF> clipPolygon;
    };

    void applyClip();
    void fillPolygon(const std::vector<PointF>& polygon, const Color& color, const LinearGradientBrush* gradient);
    void strokePolyline(const std::vector<PointF>& points, bool closed, const Pen* pen);
    void strokeEllipse(float x, float y, float w, float h, float startAngle, float sweepAngle, bool closed, const Pen* pen);
    void emitQuad(const PointF& a, const PointF& b, const PointF& c, const PointF& d, const Color& color, const LinearGradientBrush* gradient);
    void emitTriangle(const PointF& a, const PointF& b, const PointF& c, const Color& color, const LinearGradientBrush* gradient);
    void emitPolygon(const std::vector<PointF>& polygon, const Color& color, const LinearGradientBrush* gradient);
    void emitDisc(const PointF& center, float radius, const Color& color);
    Color gradientColorAt(const LinearGradientBrush* brush, const PointF& point) const;
    void drawTextSdl(const wchar_t* text, int length, const Font* font, const RectF& layout,
        const StringFormat* format, const SolidBrush* brush);

    SDL_Renderer* renderer_ = nullptr;
    Bitmap* bitmap_ = nullptr;
    SmoothingMode smoothing_ = SmoothingModeDefault;
    TextRenderingHint textHint_ = TextRenderingHintSystemDefault;
    InterpolationMode interpolation_ = InterpolationModeDefault;
    State state_;
    std::vector<State> saved_;
};

// Frees text and bitmap textures owned by renderer before SDL_DestroyRenderer.
void ReleaseRenderer(SDL_Renderer* renderer);

} // namespace Gdiplus

using Gdiplus::PixelFormat32bppPARGB;
