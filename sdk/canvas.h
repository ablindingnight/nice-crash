// The port's own picture drawing (button prompts, lesson pictures, the menu's button guide): a premultiplied float
// canvas, shapes by signed distance (pixels, negative inside), and GDI text. Everything drawn from circles, rounded
// boxes, lines, polygons and text: no maker's art.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "sdk.h"

namespace canvas {

// A picture S pixels high, premultiplied RGBA floats; shapes by signed distance (pixels, negative inside).
constexpr int S = 128;
struct Col {
    float r, g, b;
};
const Col kLight{0.93f, 0.93f, 0.93f}, kDark{0.19f, 0.19f, 0.19f};
inline Col Hex(u32 v) { return {((v >> 16) & 255) / 255.0f, ((v >> 8) & 255) / 255.0f, (v & 255) / 255.0f}; }

struct Canvas {
    int w, h;
    std::vector<float> px;  // r g b a, premultiplied
    Canvas(int W, int H) : w(W), h(H), px((size_t)W * H * 4, 0.0f) {}
    void Put(int x, int y, Col c, float a) {
        if (a <= 0) return;
        if (a > 1) a = 1;
        float* p = &px[((size_t)y * w + x) * 4];
        p[0] = c.r * a + p[0] * (1 - a);
        p[1] = c.g * a + p[1] * (1 - a);
        p[2] = c.b * a + p[2] * (1 - a);
        p[3] = a + p[3] * (1 - a);
    }
    template <class D>
    void Fill(D dist, Col c) {  // dist(x, y): signed distance at a pixel's centre
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) Put(x, y, c, 0.5f - dist(x + 0.5f, y + 0.5f));
    }
    template <class D>
    void FillIn(float x0, float y0, float x1, float y1, D dist, Col c, float alpha = 1) {  // only within this box
        const int X0 = (int)fmaxf(0, floorf(x0 - 1)), Y0 = (int)fmaxf(0, floorf(y0 - 1));
        const int X1 = (int)fminf((float)w, ceilf(x1 + 1)), Y1 = (int)fminf((float)h, ceilf(y1 + 1));
        for (int y = Y0; y < Y1; y++)
            for (int x = X0; x < X1; x++) Put(x, y, c, (0.5f - dist(x + 0.5f, y + 0.5f)) * alpha);
    }
};
inline float Len(float x, float y) { return sqrtf(x * x + y * y); }
inline float Circle(float x, float y, float cx, float cy, float r) { return Len(x - cx, y - cy) - r; }
inline float RoundBox(float x, float y, float cx, float cy, float hw, float hh, float r) {
    float qx = fabsf(x - cx) - hw + r, qy = fabsf(y - cy) - hh + r;
    return Len(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - r;
}
inline float Segment(float x, float y, float ax, float ay, float bx, float by) {
    float px = x - ax, py = y - ay, dx = bx - ax, dy = by - ay;
    float t = fmaxf(0, fminf(1, (px * dx + py * dy) / (dx * dx + dy * dy)));
    return Len(px - dx * t, py - dy * t);
}
// A filled convex triangle (corners clockwise on screen); distance outside is approximate (fine for edges).
inline float Triangle(float x, float y, const float* p) {
    float d = -1e9f;
    for (int i = 0; i < 3; i++) {
        float ax = p[i * 2], ay = p[i * 2 + 1], bx = p[(i + 1) % 3 * 2], by = p[(i + 1) % 3 * 2 + 1];
        float ex = bx - ax, ey = by - ay, l = Len(ex, ey);
        d = fmaxf(d, ((x - ax) * ey - (y - ay) * ex) / l);  // outward normal for clockwise corners (y down)
    }
    return d;
}

// A closed polygon (any winding): signed distance, negative inside (even-odd).
inline float Polygon(float x, float y, const std::vector<float>& p) {
    const size_t n = p.size() / 2;
    float d = 1e9f;
    bool in = false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const float ax = p[j * 2], ay = p[j * 2 + 1], bx = p[i * 2], by = p[i * 2 + 1];
        d = fminf(d, Segment(x, y, ax, ay, bx, by));
        if ((by > y) != (ay > y) && x < (ax - bx) * (y - by) / (ay - by) + bx) in = !in;
    }
    return in ? -d : d;
}
// Cubic Bezier segments (p0, then three points per segment) flattened into a polygon's corners.
inline std::vector<float> Beziers(const float* pts, int count, float sx, float sy, float ox, float oy, int steps = 12) {
    std::vector<float> out;
    for (int i = 0; i + 3 < count; i += 3) {
        const float* a = pts + i * 2;
        for (int k = 0; k < steps; k++) {
            const float t = k / (float)steps, u = 1 - t;
            const float b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
            out.push_back(ox + sx * (b0 * a[0] + b1 * a[2] + b2 * a[4] + b3 * a[6]));
            out.push_back(oy + sy * (b0 * a[1] + b1 * a[3] + b2 * a[5] + b3 * a[7]));
        }
    }
    return out;
}

// Text: GDI draws it white on black (antialiased); its ink is cut out and centred. Bold sans-serif.
struct Mask {
    int w = 0, h = 0;
    std::vector<u8> a;
};
inline Mask TextMask(const std::wstring& s, int px) {
    Mask m;
    const int W = px * (int)(s.size() + 2), H = px * 2;
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ of = SelectObject(dc, f);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ ob = SelectObject(dc, bmp);
    if (bits) {
        memset(bits, 0, (size_t)W * H * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutW(dc, px / 2, px / 3, s.c_str(), (int)s.size());
        GdiFlush();
        const u32* p = (const u32*)bits;
        int x0 = W, y0 = H, x1 = -1, y1 = -1;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if ((p[(size_t)y * W + x] >> 8) & 255) x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1, y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
        if (x1 >= 0) {
            m.w = x1 - x0 + 1;
            m.h = y1 - y0 + 1;
            m.a.resize((size_t)m.w * m.h);
            for (int y = 0; y < m.h; y++)
                for (int x = 0; x < m.w; x++) m.a[(size_t)y * m.w + x] = (u8)((p[(size_t)(y + y0) * W + x + x0] >> 8) & 255);
        }
    }
    SelectObject(dc, ob);
    SelectObject(dc, of);
    if (bmp) DeleteObject(bmp);
    DeleteObject(f);
    DeleteDC(dc);
    return m;
}
// The text as big as fits in maxW x maxH (ink), at most `px`; centred on (cx, cy).
inline void Text(Canvas& c, const std::wstring& s, float cx, float cy, float maxW, float maxH, int px, Col col) {
    Mask m = TextMask(s, px);
    for (int i = 0; i < 3 && m.w > 0 && (m.w > maxW || m.h > maxH); i++) {
        const float k = fminf(maxW / m.w, maxH / m.h);
        px = (int)(px * k);
        if (px < 6) break;
        m = TextMask(s, px);
    }
    const int ox = (int)lroundf(cx - m.w / 2.0f), oy = (int)lroundf(cy - m.h / 2.0f);
    for (int y = 0; y < m.h; y++)
        for (int x = 0; x < m.w; x++) {
            int X = ox + x, Y = oy + y;
            if (X >= 0 && Y >= 0 && X < c.w && Y < c.h) c.Put(X, Y, col, m.a[(size_t)y * m.w + x] / 255.0f);
        }
}
inline int TextWidth(const std::wstring& s, int px) { return TextMask(s, px).w; }

// The prompts' button pictures (sdk/prompts.cpp): a key (KEY | virtual key) or pad button (XBOX or PS | the
// bindings' pad bit) drawn in the box (x0, y0, W x H); `lit`: its face in the highlight colour.
enum : u32 { KEY = 1u << 28, XBOX = 2u << 28, PS = 3u << 28, KIND = 0xFu << 28 };
const Col kLit{0.55f, 0.85f, 0.45f};
void DrawButton(Canvas& c, u32 code, float x0, float y0, float W, float H, bool lit = false);
float ButtonAspect(u32 code);  // width / height

}  // namespace canvas
