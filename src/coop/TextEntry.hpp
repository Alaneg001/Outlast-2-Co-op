#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace o2coop::text {

// Najdluzszy prefiks UTF-8 mieszczacy sie w maxBytes, bez przeciecia znaku wielobajtowego
inline size_t Utf8Fit(std::string_view s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s.size();
    size_t n = maxBytes;
    while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) --n;
    return n;
}

// Liczba bajtow pierwszego znaku
inline size_t Utf8First(std::string_view s) {
    size_t n = s.empty() ? 0 : 1;
    while (n < s.size() && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) ++n;
    return n;
}

inline void Utf8PopBack(std::string& s) {
    while (!s.empty() && (static_cast<uint8_t>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

// Dopisuje znak, o ile caly miesci sie w limicie. Znaki sterujace sa pomijane.
inline bool AppendCodepoint(std::string& s, uint32_t cp, size_t maxBytes) {
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0) || (cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF) return false;
    char b[4];
    size_t n = 0;
    if (cp < 0x80) {
        b[n++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
        b[n++] = static_cast<char>(0xC0 | (cp >> 6));
        b[n++] = static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        b[n++] = static_cast<char>(0xE0 | (cp >> 12));
        b[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        b[n++] = static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        b[n++] = static_cast<char>(0xF0 | (cp >> 18));
        b[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        b[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        b[n++] = static_cast<char>(0x80 | (cp & 0x3F));
    }
    if (s.size() + n > maxBytes) return false;
    s.append(b, n);
    return true;
}

template <size_t N>
void CopyUtf8(char (&dst)[N], std::string_view src) {
    const size_t n = Utf8Fit(src, N - 1);
    std::memset(dst, 0, N);
    std::memcpy(dst, src.data(), n);
}

} // namespace o2coop::text
