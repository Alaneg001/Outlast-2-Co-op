#include "MenuCanvas.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace o2coop::ui {

namespace {

inline void Blend(uint8_t* d, Color c, uint32_t alpha) {
    if (alpha == 0) return;
    if (alpha >= 255 || d[3] == 0) {
        d[0] = c.r; d[1] = c.g; d[2] = c.b;
        d[3] = static_cast<uint8_t>(std::min(alpha, 255u));
        return;
    }
    // Alfa docelowa jest nieprzemnozona, tak jak oczekuje jej shader nakladki
    const uint32_t keep = d[3] * (255 - alpha) / 255;
    const uint32_t out  = alpha + keep;
    d[0] = static_cast<uint8_t>((c.r * alpha + d[0] * keep) / out);
    d[1] = static_cast<uint8_t>((c.g * alpha + d[1] * keep) / out);
    d[2] = static_cast<uint8_t>((c.b * alpha + d[2] * keep) / out);
    d[3] = static_cast<uint8_t>(out);
}

void FillPixels(std::vector<uint8_t>& rgba, int dw, int dh, int x0, int y0, int x1, int y1, Color c) {
    x0 = std::max(x0, 0); y0 = std::max(y0, 0);
    x1 = std::min(x1, dw); y1 = std::min(y1, dh);
    for (int y = y0; y < y1; ++y) {
        uint8_t* p = rgba.data() + (static_cast<size_t>(y) * dw + x0) * 4;
        for (int x = x0; x < x1; ++x, p += 4) Blend(p, c, c.a);
    }
}

} // namespace

void Canvas::Corners(const Rect& r, Color c, float len, float t) {
    const float right = r.x + r.w, bottom = r.y + r.h;
    for (const float y : { r.y, bottom - t }) {
        Fill({ r.x, y, len, t }, c);
        Fill({ right - len, y, len, t }, c);
    }
    for (const float x : { r.x, right - t }) {
        Fill({ x, r.y + t, t, len - t }, c);
        Fill({ x, bottom - len, t, len - t }, c);
    }
}

float Canvas::TextWidth(std::string_view utf8, float size) {
    size_t n = 0;
    for (const char ch : utf8) n += (static_cast<uint8_t>(ch) & 0xC0) != 0x80;
    return static_cast<float>(n) * size * 0.6f;
}

Raster::~Raster() {
    if (!m_dc) return;
    const HDC dc = static_cast<HDC>(m_dc);
    if (m_oldFont)   SelectObject(dc, m_oldFont);
    if (m_oldBitmap) SelectObject(dc, m_oldBitmap);
    for (const auto& f : m_fonts) DeleteObject(f.handle);
    if (m_bitmap) DeleteObject(m_bitmap);
    DeleteDC(dc);
}

bool Raster::Prepare(int w, int h) {
    if (!m_dc) {
        m_dc = CreateCompatibleDC(nullptr);
        if (!m_dc) return false;
        SetBkMode(static_cast<HDC>(m_dc), TRANSPARENT);
        SetTextColor(static_cast<HDC>(m_dc), RGB(255, 255, 255));
    }
    if (m_bitmap && w <= m_w && h <= m_h) return true;
    w = std::max(w, m_w);
    h = std::max(h, m_h);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(static_cast<HDC>(m_dc), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        return false;
    }
    HGDIOBJ previous = SelectObject(static_cast<HDC>(m_dc), bmp);
    if (m_bitmap) DeleteObject(m_bitmap);
    else          m_oldBitmap = previous;
    m_bitmap = bmp;
    m_bits   = static_cast<uint8_t*>(bits);
    m_w = w;
    m_h = h;
    return true;
}

void Raster::DrawLine(const Shape& s, int x, int y, int w, int h, int fontPx,
                      std::vector<uint8_t>& rgba, uint32_t dw, uint32_t dh) {
    if (w <= 0 || h <= 0 || !Prepare(w, h)) return;
    const HDC dc = static_cast<HDC>(m_dc);

    auto font = std::find_if(m_fonts.begin(), m_fonts.end(), [&](const Font& f) { return f.px == fontPx; });
    if (font == m_fonts.end()) {
        HFONT made = CreateFontW(-fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Courier New");
        if (!made) return;
        m_fonts.push_back({ fontPx, made });
        font = m_fonts.end() - 1;
    }
    HGDIOBJ previous = SelectObject(dc, font->handle);
    if (!m_oldFont) m_oldFont = previous;

    const int n = MultiByteToWideChar(CP_UTF8, 0, s.text.data(), static_cast<int>(s.text.size()), nullptr, 0);
    if (n <= 0) return;
    std::wstring wide(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.text.data(), static_cast<int>(s.text.size()), wide.data(), n);

    for (int row = 0; row < h; ++row) std::memset(m_bits + static_cast<size_t>(row) * m_w * 4, 0, static_cast<size_t>(w) * 4);
    RECT rc{ 0, 0, w, h };
    const UINT align = s.align == Align::Center ? DT_CENTER : (s.align == Align::Right ? DT_RIGHT : DT_LEFT);
    DrawTextW(dc, wide.c_str(), n, &rc, DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER | DT_END_ELLIPSIS | align);
    GdiFlush();

    for (int row = std::max(0, -y); row < h && y + row < static_cast<int>(dh); ++row) {
        const uint8_t* src = m_bits + static_cast<size_t>(row) * m_w * 4;
        for (int col = std::max(0, -x); col < w && x + col < static_cast<int>(dw); ++col) {
            const uint32_t coverage = src[static_cast<size_t>(col) * 4 + 1];
            if (coverage) Blend(rgba.data() + (static_cast<size_t>(y + row) * dw + x + col) * 4, s.color, coverage * s.color.a / 255);
        }
    }
}

void Raster::Draw(const Canvas& canvas, float scale, std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    const auto px = [&](float v, float origin) { return static_cast<int>(std::lround((v - origin) * scale)); };
    for (const auto& s : canvas.shapes) {
        const int x0 = px(s.rect.x, canvas.area.x), y0 = px(s.rect.y, canvas.area.y);
        const int x1 = std::max(x0 + 1, px(s.rect.x + s.rect.w, canvas.area.x));
        const int y1 = std::max(y0 + 1, px(s.rect.y + s.rect.h, canvas.area.y));
        if (s.size > 0.0f) {
            DrawLine(s, x0, y0, x1 - x0, y1 - y0, std::max(8, static_cast<int>(std::lround(s.size * scale))), rgba, w, h);
            continue;
        }
        const int dw = static_cast<int>(w), dh = static_cast<int>(h);
        FillPixels(rgba, dw, dh, x0, y0, x1, y1, s.color);
        if (s.border.a) {
            const int t = std::max(1, static_cast<int>(std::lround(scale)));
            FillPixels(rgba, dw, dh, x0, y0, x1, y0 + t, s.border);
            FillPixels(rgba, dw, dh, x0, y1 - t, x1, y1, s.border);
            FillPixels(rgba, dw, dh, x0, y0 + t, x0 + t, y1 - t, s.border);
            FillPixels(rgba, dw, dh, x1 - t, y0 + t, x1, y1 - t, s.border);
        }
    }
}

// Strzalka kursora z ciemna obwodka. Ostrze jest w lewym gornym rogu.
void Raster::Cursor(std::vector<uint8_t>& rgba, uint32_t size) {
    static constexpr float kShape[][2] = { { 1, 1 }, { 1, 25 }, { 7, 19.5f }, { 11, 29 }, { 15, 27.2f }, { 11, 18 }, { 19, 18 } };
    constexpr int kPoints = static_cast<int>(std::size(kShape));
    rgba.assign(static_cast<size_t>(size) * size * 4, 0);
    const auto distance = [&](float x, float y) { // ujemna wewnatrz ksztaltu
        bool  inside = false;
        float best   = 1e9f;
        for (int i = 0, j = kPoints - 1; i < kPoints; j = i++) {
            const float ax = kShape[i][0], ay = kShape[i][1], bx = kShape[j][0], by = kShape[j][1];
            if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax) inside = !inside;
            const float ex = bx - ax, ey = by - ay;
            const float t  = std::clamp(((x - ax) * ex + (y - ay) * ey) / (ex * ex + ey * ey), 0.0f, 1.0f);
            best = std::min(best, std::hypot(x - ax - ex * t, y - ay - ey * t));
        }
        return inside ? -best : best;
    };
    const float unit = 32.0f / static_cast<float>(size);
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const float d = distance((x + 0.5f) * unit, (y + 0.5f) * unit);
            uint8_t* p = rgba.data() + (static_cast<size_t>(y) * size + x) * 4;
            Blend(p, { 8, 10, 9, 255 }, static_cast<uint32_t>(std::clamp((1.2f - d) / unit, 0.0f, 1.0f) * 235.0f));
            Blend(p, { 232, 240, 234, 255 }, static_cast<uint32_t>(std::clamp((-0.4f - d) / unit, 0.0f, 1.0f) * 255.0f));
        }
    }
}

} // namespace o2coop::ui
