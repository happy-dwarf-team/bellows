#pragma once

// save_inflate's core: what 0x153BCE0 (a save archive's member extract) checks before it inflates a member, and the
// decode of a DEFLATE member with libdeflate, with the length and the CRC-32 the game checks.
//
// The game's function, for a member it finds by name: seeks to the member's local header (the central entry's
// offset at +0x2A), reads its 30 bytes and requires the signature 0x04034B50, reads the name and extra fields when
// their lengths are not 0, then compares the local header with the central entry: version needed, flags, method,
// time, date and name length always, and the CRC, compressed and uncompressed sizes unless flag bit 3 (a data
// descriptor) is set. Method 8 inflates (zlib 1.2.8, raw DEFLATE) through a work buffer in pieces, takes a CRC-32
// a byte at a time over what it writes and requires it to equal the central CRC. The module takes only method 8
// without flag bit 3 and leaves every other member, and every failure, to the game's function.
//
// A valid DEFLATE stream has one decoding (RFC 1951), so libdeflate's output is the game's when the stream ends
// exactly at the member's compressed size, the output has exactly the uncompressed size and its CRC-32 is the
// central one.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <libdeflate.h>

namespace sb::save_inflate {

inline constexpr std::uint32_t kLocalSignature = 0x04034B50;
inline constexpr std::size_t kLocalHeaderSize = 30;

// The central entry's fields as 0x153BCE0 reads them (offsets into the entry).
struct Central {
    std::uint16_t versionNeeded = 0;  // +0x06
    std::uint16_t flags = 0;          // +0x08
    std::uint16_t method = 0;         // +0x0A
    std::uint16_t time = 0;           // +0x0C
    std::uint16_t date = 0;           // +0x0E
    std::uint32_t crc = 0;            // +0x10
    std::uint32_t compressedSize = 0; // +0x14
    std::uint32_t size = 0;           // +0x18
    std::uint16_t nameLength = 0;     // +0x1C
    std::uint32_t localOffset = 0;    // +0x2A
};

inline Central ReadCentral(const void* entry) {
    auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, static_cast<const std::uint8_t*>(entry) + o, 2); return v; };
    auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, static_cast<const std::uint8_t*>(entry) + o, 4); return v; };
    return {u16(0x06), u16(0x08), u16(0x0A), u16(0x0C), u16(0x0E), u32(0x10), u32(0x14), u32(0x18), u16(0x1C), u32(0x2A)};
}

struct Local {
    std::uint32_t signature = 0;
    std::uint16_t versionNeeded = 0, flags = 0, method = 0, time = 0, date = 0;
    std::uint32_t crc = 0, compressedSize = 0, size = 0;
    std::uint16_t nameLength = 0, extraLength = 0;
};

inline Local ReadLocal(const std::uint8_t* h) {
    auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, h + o, 2); return v; };
    auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, h + o, 4); return v; };
    return {u32(0), u16(4), u16(6), u16(8), u16(10), u16(12), u32(14), u32(18), u32(22), u16(26), u16(28)};
}

// The game's comparison of the local header with the central entry (0x153BE75..0x153BEEE): true when it goes on to
// the method.
inline bool LocalMatches(const Central& c, const Local& l) {
    bool same = c.versionNeeded == l.versionNeeded && c.flags == l.flags && c.method == l.method && c.time == l.time &&
                c.date == l.date && c.nameLength == l.nameLength;
    if ((c.flags & 8) == 0) same = same && c.crc == l.crc && c.compressedSize == l.compressedSize && c.size == l.size;
    return same;
}

// The module takes a member only when the game would inflate it and no data descriptor follows it: method 8,
// flag bit 3 clear, and sizes the game's 32-bit arithmetic handles (both positive as signed ints).
inline bool Takes(const Central& c, std::uint32_t minSize) {
    return c.method == 8 && (c.flags & 8) == 0 && c.size >= minSize && c.compressedSize > 0 &&
           static_cast<std::int32_t>(c.size) > 0 && static_cast<std::int32_t>(c.compressedSize) > 0;
}

enum class Decoded { Ok, BadStream, ShortInput, WrongLength, WrongCrc, NoMemory };

// Decodes compressed[0..compressedSize) into out[0..size): Ok only when the stream ends exactly at its end, the
// output has exactly `size` bytes and its CRC-32 is `crc`.
inline Decoded Decode(const std::uint8_t* compressed, std::size_t compressedSize, std::uint8_t* out, std::size_t size,
                      std::uint32_t crc) {
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    if (d == nullptr) return Decoded::NoMemory;
    std::size_t inUsed = 0, outUsed = 0;
    const libdeflate_result r = libdeflate_deflate_decompress_ex(d, compressed, compressedSize, out, size, &inUsed, &outUsed);
    libdeflate_free_decompressor(d);
    if (r == LIBDEFLATE_INSUFFICIENT_SPACE) return Decoded::WrongLength;
    if (r != LIBDEFLATE_SUCCESS) return Decoded::BadStream;
    if (inUsed != compressedSize) return Decoded::ShortInput;
    if (outUsed != size) return Decoded::WrongLength;
    if (libdeflate_crc32(0, out, size) != crc) return Decoded::WrongCrc;
    return Decoded::Ok;
}

inline const char* Name(Decoded d) {
    switch (d) {
    case Decoded::Ok: return "ok";
    case Decoded::BadStream: return "bad_stream";
    case Decoded::ShortInput: return "short_input";
    case Decoded::WrongLength: return "wrong_length";
    case Decoded::WrongCrc: return "wrong_crc";
    default: return "no_memory";
    }
}

}  // namespace sb::save_inflate
