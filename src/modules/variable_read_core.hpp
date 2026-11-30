#pragma once

// variable_read: the parts of a script variable read that need no game code (see variable_read.cpp).
//
// A province's and a country's script variables live in an MSVC std::unordered_map of string -> fixed-point
// (int32, x1000) inside a 0x50-byte object: the object's vtable at +0, the map at +0x10. The map keeps its nodes in
// a std::list: next +0, prev +8, the key (an MSVC std::string) at +0x10, the value at +0x30. The game looks a name up
// by a byte-wise hash of the name and a walk of the hash's bucket, which compares sizes and bytes.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::vr {

inline constexpr std::size_t kNodeKey = 0x10;
inline constexpr std::size_t kNodeValue = 0x30;
inline constexpr std::size_t kStringSize = 0x10;      // MSVC std::string: size
inline constexpr std::size_t kStringCapacity = 0x18;  // capacity; >= 16 means the bytes are on the heap

struct Name {
    const char* data = nullptr;
    std::size_t size = 0;
};

// The bytes of an MSVC std::string (SSO below 16 bytes of capacity), as the game's lookup reads them.
inline Name ReadName(const void* string) noexcept {
    const auto* s = static_cast<const unsigned char*>(string);
    std::size_t size, capacity;
    std::memcpy(&size, s + kStringSize, sizeof size);
    std::memcpy(&capacity, s + kStringCapacity, sizeof capacity);
    const char* data;
    if (capacity >= 16)
        std::memcpy(&data, s, sizeof data);
    else
        data = reinterpret_cast<const char*>(s);
    return {data, size};
}

// The game's hash of a name (every caller computes it inline before the bucket walk): from 0x811C9DC5, for each
// byte up to the first NUL, multiply by 0x1000193 and then xor the sign-extended byte. The lookup itself compares
// the whole name, so a NUL inside a name only shortens the hash.
inline std::uint32_t GameHash(const char* bytes) noexcept {
    std::uint32_t h = 0x811C9DC5u;
    for (const char* p = bytes; *p != 0; ++p) h = (h * 0x1000193u) ^ static_cast<std::uint32_t>(static_cast<std::int32_t>(*p));
    return h;
}

inline std::int32_t NodeValue(const void* node) noexcept {
    std::int32_t v;
    std::memcpy(&v, static_cast<const unsigned char*>(node) + kNodeValue, sizeof v);
    return v;
}

// Where 0xD7CE90 finds the variables of a scope (offsets from plugin/symbols.toml).
struct OwnerLayout {
    std::size_t scopeProvince = 0, provinceSize = 0, provinces = 0, provinceVars = 0, overrideTag = 0, tag = 0,
                overrideFlag = 0, countryList = 0, countryVars = 0;
};

// The variables object the game reads for a scope outside a trigger's local variables: the province of the scope
// when its id is > 0, else the country of its tag (the override tag when the override flag is set) when the tag's
// top byte is set; null without either. A tag whose country slot is null sets `*game` and answers null, so the
// game's function runs and a fault on it stays the game's.
inline void* ReadOwner(const unsigned char* scope, const unsigned char* gameState, const unsigned char* countryRoot,
                       const OwnerLayout& l, bool* game) noexcept {
    std::int32_t province;
    std::memcpy(&province, scope + l.scopeProvince, sizeof province);
    if (province > 0) {
        const unsigned char* provinces;
        std::memcpy(&provinces, gameState + l.provinces, sizeof provinces);
        return const_cast<unsigned char*>(provinces) + l.provinceVars + static_cast<std::size_t>(province) * l.provinceSize;
    }
    const std::size_t at = scope[l.overrideFlag] != 0 ? l.overrideTag : l.tag;
    std::uint64_t tag;
    std::memcpy(&tag, scope + at, sizeof tag);
    if ((tag >> 56) == 0) return nullptr;
    const auto index = static_cast<std::int16_t>(static_cast<std::uint16_t>(tag >> 32));
    unsigned char* const* countries;
    std::memcpy(&countries, countryRoot + l.countryList, sizeof countries);
    unsigned char* country = countries[index];
    if (country == nullptr) {
        *game = true;
        return nullptr;
    }
    return country + l.countryVars;
}

}  // namespace sb::vr
