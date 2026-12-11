// modifier_add_calc_once: when the third call of the add-province-modifier effect's tail repeats the recalculation
// its first call just made, and the digest the check compares. No game code here; modifier_add_calc_once.cpp wires
// it to the two call sites and the two recalculation entries (tests/test_modifier_add_calc_once.cpp).
//
// 0x60C230 (the add-province-modifier effect) ends with three calls on one province:
//   1. 0x9F9DE0 adds the timed modifier and ends with the province's modifier recalculation 0x9F9500 (0x9F9F56). Its
//      two early exits add nothing and recalculate nothing.
//   2. 0xA255D0 sets the province's rebel faction. It writes province + 0x81C, faction lists, the id counter and the
//      random generator; 0x9F9500 reads none of them.
//   3. 0x9F9500 again: it rebuilds the block at province + 0x988 from the inputs step 1 used.
//
// The tracker counts, per thread, the province recalculations (0x9F9500) and the country recalculations (0x327DC0)
// that start, and the province of the last one. After step 1 it keeps a record when exactly one recalculation ran
// inside step 1, on this province, and no country recalculation. Step 3 may be left out only when the record names
// the same province and no recalculation of either kind has started since; it consumes the record either way.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::add_calc_once {

struct Record {
    const void* province = nullptr;
    std::uint64_t calcs = 0;
    std::uint64_t countries = 0;
};

struct Tracker {
    std::uint64_t calcs = 0;              // province recalculations started on this thread
    std::uint64_t countries = 0;          // country recalculations started on this thread
    const void* lastProvince = nullptr;   // the province of the last province recalculation
    Record record;                        // set after step 1, consumed at step 3
};

// The counts before step 1.
struct Mark {
    std::uint64_t calcs = 0;
    std::uint64_t countries = 0;
};

// At the entry of a province recalculation.
inline void ProvinceCalc(Tracker& t, const void* province) noexcept {
    ++t.calcs;
    t.lastProvince = province;
}

// At the entry of a country recalculation.
inline void CountryCalc(Tracker& t) noexcept { ++t.countries; }

inline Mark BeforeAdd(const Tracker& t) noexcept { return {t.calcs, t.countries}; }

// After step 1 returned: keep a record only when step 1 recalculated this province once and nothing else.
inline void AfterAdd(Tracker& t, const void* province, Mark before) noexcept {
    if (province != nullptr && t.calcs == before.calcs + 1 && t.countries == before.countries &&
        t.lastProvince == province) {
        t.record = {province, t.calcs, t.countries};
    } else {
        t.record = {};
    }
}

// At step 3: true when its recalculation repeats step 1's. The record is consumed.
inline bool Claim(Tracker& t, const void* province) noexcept {
    const Record r = t.record;
    t.record = {};
    return r.province != nullptr && r.province == province && r.calcs == t.calcs && r.countries == t.countries;
}

// --- The check's digest -------------------------------------------------------------------------------------------
//
// The block at province + 0x988 (0x2468 bytes) holds modifier objects whose arrays live on the heap, so two equal
// blocks differ in their pointers. The digest reads what the values are:
//   - for each modifier object in the block: its flag byte +0x10; the number of copies it owns (+0xA8/+0xB0, begin
//     and end of 16-byte entries whose first 8 bytes are the copy's address); its list of added modifiers
//     +0x38/+0x40 (begin, end), where a database modifier is the same address in every recalculation and a copy
//     the object owns (0x95DCC0 makes one per building, every time) is digested as its place in the owned list; and
//     its element array (data +0x58, count +0x64) as (id, value) pairs of 4 bytes each, in order;
//   - the state +0x0 and the fields +0x2440 (pointer), +0x2448 (pointer), +0x2450 (byte), +0x2454, +0x2458, +0x245C
//     and +0x2460 (4 bytes each). Padding is not read.

constexpr std::size_t kBlockBytes = 0x2468;

// The modifier objects of the block: one at +0x10, one at +0xD8, 21 of 0x178 bytes from +0x1B8, one at +0x2090 and
// two of 0x178 bytes from +0x2150.
constexpr std::size_t kModifierObjects[] = {
    0x10,   0xD8,   0x1B8,  0x330,  0x4A8,  0x620,  0x798,  0x910,  0xA88,  0xC00,  0xD78,  0xEF0,  0x1068,
    0x11E0, 0x1358, 0x14D0, 0x1648, 0x17C0, 0x1938, 0x1AB0, 0x1C28, 0x1DA0, 0x1F18, 0x2090, 0x2150, 0x22C8};

constexpr std::size_t kFlag = 0x10;
constexpr std::size_t kListBegin = 0x38;
constexpr std::size_t kListEnd = 0x40;
constexpr std::size_t kElementData = 0x58;
constexpr std::size_t kElementCount = 0x64;

struct Field {
    std::size_t offset;
    std::size_t size;
};
constexpr Field kFields[] = {{0x0, 4},    {0x2440, 8}, {0x2448, 8}, {0x2450, 1},
                             {0x2454, 4}, {0x2458, 4}, {0x245C, 4}, {0x2460, 4}};

constexpr std::size_t kOwnedBegin = 0xA8;  // the object's owned copies: 16-byte entries, the copy's address first
constexpr std::size_t kOwnedEnd = 0xB0;
constexpr std::size_t kOwnedEntry = 16;

// Larger counts are not read (a damaged object): the digest keeps the count and a marker instead.
constexpr std::int64_t kMaxEntries = 1 << 16;
constexpr std::uint64_t kUnread = 0xFFFFFFFFFFFFFFFFull;
constexpr std::uint64_t kOwnedTag = 0x8000000000000000ull;  // a pointer-list entry that is an owned copy

template <class T>
inline T Read(const unsigned char* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

// The entries of a [begin, end) array, or -1 when they cannot be read.
inline std::int64_t Count(const unsigned char* begin, const unsigned char* end, std::size_t entry) noexcept {
    const std::int64_t bytes = end - begin;
    if (bytes < 0 || bytes % static_cast<std::int64_t>(entry) != 0) return -1;
    const std::int64_t count = bytes / static_cast<std::int64_t>(entry);
    if (count > kMaxEntries || (count > 0 && begin == nullptr)) return -1;
    return count;
}

struct Digest {
    std::vector<std::uint64_t> words;
    std::vector<std::size_t> starts;   // index into words where each part begins
    std::vector<std::size_t> offsets;  // the block offset each part describes

    void Take(const void* blockAddress) {
        const auto* block = static_cast<const unsigned char*>(blockAddress);
        words.clear();
        starts.clear();
        offsets.clear();
        for (const std::size_t m : kModifierObjects) {
            Begin(m);
            const unsigned char* o = block + m;
            words.push_back(Read<std::uint8_t>(o + kFlag));
            const auto* ownedBegin = Read<const unsigned char*>(o + kOwnedBegin);
            const auto* ownedEnd = Read<const unsigned char*>(o + kOwnedEnd);
            const std::int64_t ownedCount = Count(ownedBegin, ownedEnd, kOwnedEntry);
            words.push_back(static_cast<std::uint64_t>(ownedCount));
            if (ownedCount < 0) words.push_back(kUnread);
            const auto* begin = Read<const unsigned char*>(o + kListBegin);
            const auto* end = Read<const unsigned char*>(o + kListEnd);
            const std::int64_t listCount = Count(begin, end, 8);
            words.push_back(static_cast<std::uint64_t>(listCount));
            if (listCount < 0) {
                words.push_back(kUnread);
            } else {
                for (std::int64_t i = 0; i < listCount; ++i) {
                    const std::uint64_t entry = Read<std::uint64_t>(begin + i * 8);
                    // An entry the object owns (a copy made for this recalculation) by its place in the owned list.
                    std::uint64_t word = entry;
                    for (std::int64_t j = 0; j < ownedCount; ++j) {
                        if (Read<std::uint64_t>(ownedBegin + j * kOwnedEntry) == entry) {
                            word = kOwnedTag | static_cast<std::uint64_t>(j);
                            break;
                        }
                    }
                    words.push_back(word);
                }
            }
            const auto* data = Read<const unsigned char*>(o + kElementData);
            const std::int32_t count = Read<std::int32_t>(o + kElementCount);
            words.push_back(static_cast<std::uint64_t>(static_cast<std::int64_t>(count)));
            if (count < 0 || count > kMaxEntries || (count > 0 && data == nullptr)) {
                words.push_back(kUnread);
            } else {
                for (std::int32_t i = 0; i < count; ++i) words.push_back(Read<std::uint64_t>(data + i * 8));
            }
        }
        for (const Field& f : kFields) {
            Begin(f.offset);
            std::uint64_t v = 0;
            std::memcpy(&v, block + f.offset, f.size);
            words.push_back(v);
        }
    }

    // The block offset of the first part that differs, or SIZE_MAX when the two digests are equal.
    std::size_t FirstDifference(const Digest& other) const {
        if (words == other.words) return SIZE_MAX;
        const std::size_t parts = starts.size() < other.starts.size() ? starts.size() : other.starts.size();
        for (std::size_t p = 0; p < parts; ++p) {
            const std::size_t a0 = starts[p], b0 = other.starts[p];
            const std::size_t a1 = p + 1 < starts.size() ? starts[p + 1] : words.size();
            const std::size_t b1 = p + 1 < other.starts.size() ? other.starts[p + 1] : other.words.size();
            if (a1 - a0 != b1 - b0 || std::memcmp(&words[a0], &other.words[b0], (a1 - a0) * 8) != 0) return offsets[p];
        }
        return 0;
    }

  private:
    void Begin(std::size_t offset) {
        starts.push_back(words.size());
        offsets.push_back(offset);
    }
};

}  // namespace sb::add_calc_once
