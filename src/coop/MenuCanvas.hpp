#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace o2coop::ui {

struct Color {
    uint8_t r = 0, g = 0, b = 0, a = 0;
    bool operator==(const Color&) const = default;
};

struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool Contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    bool operator==(const Rect&) const = default;
};

enum class Align : uint8_t { Left, Center, Right };

// Prostokat (size == 0) albo jedna linia tekstu
struct Shape {
    Rect        rect{};
    Color       color{};
    Color       border{};
    std::string text;
    float       size  = 0.0f;
    Align       align = Align::Left;
    bool operator==(const Shape&) const = default;
};

// Ekran menu opisany w jednostkach, w ktorych obraz gry ma zawsze 1080 wysokosci. Watek gry go uklada,
// a watek renderowania zamienia na piksele, wiec oba licza te same miejsca klikniecia.
struct Canvas {
    static constexpr float kScreenH = 1080.0f;

    Rect               area{};
    std::vector<Shape> shapes;

    void Fill(const Rect& r, Color color, Color border = {}) { shapes.push_back({ r, color, border, {}, 0.0f, Align::Left }); }
    void Text(const Rect& r, std::string_view text, Color color, float size, Align align = Align::Left) {
        if (!text.empty()) shapes.push_back({ r, color, {}, std::string(text), size, align });
    }
    // Biale narozniki jak w kadrze kamery
    void Corners(const Rect& r, Color color, float length, float thick);

    // Czcionka ma stala szerokosc znaku, wiec tekst da sie zmierzyc bez systemu
    static float TextWidth(std::string_view utf8, float size);

    bool operator==(const Canvas&) const = default;
};

// Rysuje Canvas do bufora RGBA na procesorze (GDI). Jeden obiekt na jeden watek.
class Raster {
public:
    Raster() = default;
    ~Raster();
    Raster(const Raster&) = delete;
    Raster& operator=(const Raster&) = delete;

    void Draw(const Canvas& canvas, float scale, std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);

    static void Cursor(std::vector<uint8_t>& rgba, uint32_t size);

private:
    bool Prepare(int w, int h);
    void DrawLine(const Shape& shape, int x, int y, int w, int h, int fontPx,
                  std::vector<uint8_t>& rgba, uint32_t dw, uint32_t dh);

    struct Font { int px = 0; void* handle = nullptr; };
    void*             m_dc     = nullptr;
    void*             m_bitmap = nullptr;
    void*             m_oldBitmap = nullptr;
    void*             m_oldFont = nullptr;
    uint8_t*          m_bits   = nullptr;
    int               m_w = 0, m_h = 0;
    std::vector<Font> m_fonts;
};

} // namespace o2coop::ui
