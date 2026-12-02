#pragma once
// variable_write's pure parts (header-only so the tests can use them): the order the game writes a block of script
// variables in, the game's text of a fixed-point value and the block's bytes.
//
// 0xD7C500 writes a scope's script variables (an std::unordered_map of name -> fixed-point) as one line each,
// `<indent><name><equals><value><newline>`, sorted by name: it copies every entry into an array of
// (std::string, value) pairs, sorts it with the pairs' operator< and writes each line in five calls to the file. The
// module sorts small entries that point at the game's own names and builds the block's text in one buffer.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace sb::vw {

// The layout of an MSVC std::string (32 bytes): 16 bytes of SSO buffer or a pointer, the size, the capacity.
inline constexpr std::size_t kStringSize = 0x10;
inline constexpr std::size_t kStringCapacity = 0x18;
inline constexpr std::size_t kStringSso = 16;  // a capacity of 16 or more means the text is on the heap

inline const char* StringText(const unsigned char* s) noexcept {
    std::size_t capacity = 0;
    std::memcpy(&capacity, s + kStringCapacity, sizeof capacity);
    if (capacity >= kStringSso) {
        const char* p = nullptr;
        std::memcpy(&p, s, sizeof p);
        return p;
    }
    return reinterpret_cast<const char*>(s);
}

// One variable: its name (the game's text, read up to its first NUL as the game's copy does), its value, and the
// first eight bytes of the name as a big-endian number, zero-padded, as the first sort key.
struct Entry {
    std::uint64_t prefix;
    const char* name;
    std::uint32_t length;
    std::int32_t value;
};

inline std::uint64_t Prefix(const char* name, std::uint32_t length) noexcept {
    unsigned char bytes[8] = {};
    std::memcpy(bytes, name, length < 8 ? length : 8);
    std::uint64_t p = 0;
    for (unsigned char b : bytes) p = (p << 8) | b;
    return p;
}

inline Entry MakeEntry(const char* name, std::int32_t value) noexcept {
    const auto length = static_cast<std::uint32_t>(std::strlen(name));
    return {Prefix(name, length), name, length, value};
}

// The game's order: the name's bytes (memcmp over the shorter length, unsigned), then the shorter name first, then
// the smaller value (pair<std::string, fixed>::operator<). A name has no NUL byte, so equal zero-padded prefixes mean
// equal first eight bytes of two names of eight or more bytes, or the same name.
inline bool Less(const Entry& a, const Entry& b) noexcept {
    if (a.prefix != b.prefix) return a.prefix < b.prefix;
    const std::uint32_t shorter = a.length < b.length ? a.length : b.length;
    if (shorter > 8) {
        const int c = std::memcmp(a.name + 8, b.name + 8, shorter - 8);
        if (c != 0) return c < 0;
    }
    if (a.length != b.length) return a.length < b.length;
    return a.value < b.value;
}

// The game sorts stably; entries that compare equal have the same name and value, so they write the same line and
// any order of them gives the same bytes. std::sort is enough.
inline void Sort(std::vector<Entry>& entries) { std::sort(entries.begin(), entries.end(), Less); }

// 0x246BC0's text: q = v / 1000 and r = v - 1000q (both truncated towards zero); for r < 0, r = -r and a '-' first
// when q >= 0 (only q == 0 there); then "%d.%03d" of q and r. At most 12 characters ("-2147483.648").
inline std::size_t FormatFixed(std::int32_t v, char* out) noexcept {
    const std::int32_t q = v / 1000;
    std::int32_t r = v - q * 1000;
    char* p = out;
    if (r < 0) {
        r = -r;
        if (q >= 0) *p++ = '-';
    }
    std::uint32_t u = static_cast<std::uint32_t>(q);
    if (q < 0) {
        *p++ = '-';
        u = 0u - u;
    }
    char digits[10];
    int n = 0;
    do {
        digits[n++] = static_cast<char>('0' + u % 10);
        u /= 10;
    } while (u != 0);
    while (n > 0) *p++ = digits[--n];
    *p++ = '.';
    *p++ = static_cast<char>('0' + r / 100);
    *p++ = static_cast<char>('0' + r / 10 % 10);
    *p++ = static_cast<char>('0' + r % 10);
    return static_cast<std::size_t>(p - out);
}

// What surrounds each name and value, as the game writes it: the indent (0x1708560: min(level, 0x1FF) copies of the
// tab string's first byte, nothing for a level <= 0), the "=" token's text and the newline token's text, each up to
// its first NUL (the file's string write takes strlen).
struct Pieces {
    std::string indent;
    std::string equals;
    std::string newline;
};

inline constexpr std::int32_t kMaxIndent = 0x1FF;

inline std::string Indent(std::int32_t level, char tab) {
    if (level <= 0 || tab == '\0') return {};
    return std::string(static_cast<std::size_t>(level < kMaxIndent ? level : kMaxIndent), tab);
}

inline std::string CText(const char* text) { return text == nullptr ? std::string() : std::string(text); }

// The block's bytes, the lines in the order of `entries` (sorted), appended to `out` (cleared first).
inline void Emit(const std::vector<Entry>& entries, const Pieces& pieces, std::string& out) {
    out.clear();
    const std::size_t fixed = pieces.indent.size() + pieces.equals.size() + pieces.newline.size() + 12;
    std::size_t bound = 0;
    for (const Entry& e : entries) bound += fixed + e.length;
    out.resize(bound);
    char* p = out.data();
    const auto put = [&p](const char* s, std::size_t n) {
        std::memcpy(p, s, n);
        p += n;
    };
    for (const Entry& e : entries) {
        put(pieces.indent.data(), pieces.indent.size());
        put(e.name, e.length);
        put(pieces.equals.data(), pieces.equals.size());
        p += FormatFixed(e.value, p);
        put(pieces.newline.data(), pieces.newline.size());
    }
    out.resize(static_cast<std::size_t>(p - out.data()));
}

}  // namespace sb::vw
