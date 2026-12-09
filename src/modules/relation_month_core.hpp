#pragma once
// relation_month: the module's copies of the two relation loops of the monthly country update (0x2F36C0) and
// the rules that let them leave out a call, without the game (tests/test_relation_month.cpp). Every offset,
// constant and helper inlined here is a byte of plugin/symbols.toml: the loops' code, each helper the loops
// call and the first tests of each callee are pinned with their SHA-256 for Steam 1.37.5 and both GOG builds.
//
// The loops are templates over `G`, the module's view of the game: the calls that can write (G::Truce, Spy,
// RemoveTimed, Cb, Expire), where the module decides to make the call or leave it out, and the Flow* hooks,
// which get every value the copy computes in place of a game helper and answer the value to go on with (the
// module's "verify" calls the game's helper there and counts a difference; otherwise they answer the value).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace sb::relation_month {

constexpr std::size_t kRowSize = 72;     // a relation row; the game's accessor 0xC9CC0 is *rows + 72 i
constexpr std::size_t kRowOwnerTag = 8;  // the tag of the row's country
constexpr std::size_t kRowTargetTag = 0x10;

template <class T> T At(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
    return value;
}

// The country index of a tag as the game reads it from its 8 bytes: the low 16 bits of the high half,
// sign-extended (0x985E0, and the same in 0x28CAE0, 0xA6BEE0 and 0xA70000).
inline int TagIndex(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

struct Layout {
    std::size_t truceFlags = 0x45;
    unsigned char truceMask = 1;
    std::size_t targetTag = 0x10;
    std::size_t lastWar = 0x34;
    std::size_t spyFlags = 0x46;
    unsigned char spyBuildMask = 8;
    std::size_t spy = 0x18;
    std::size_t reparations = 0x98;
    std::size_t reparationsCount = 0xA4;
    std::size_t cbMapHead = 0x338;
};

struct Dates {
    std::int32_t current = 0;
    std::int32_t start = 0;
    std::int32_t unset = 0;
};

// --- the game's helpers, inlined (each one's bytes are pinned) ------------------------------------------------

// 0xC9CC0(vec, i): *vec + 72 i, with i zero-extended from 32 bits as the game passes it.
inline unsigned char* Row(const unsigned char* vec, std::uint32_t i) noexcept {
    return reinterpret_cast<unsigned char*>(At<std::uint64_t>(vec, 0) + 72ull * i);
}

// 0x190C90(vec): ((end - begin) >> 3) * 0x8E38E38E38E38E39, the element count of a vector of 72-byte rows;
// the loop compares its low 32 bits.
inline std::uint64_t RowCount(const unsigned char* vec) noexcept {
    const auto diff = static_cast<std::int64_t>(At<std::uint64_t>(vec, 8) - At<std::uint64_t>(vec, 0));
    return static_cast<std::uint64_t>(diff >> 3) * 0x8E38E38E38E38E39ull;
}

// 0xA70000(row): the timed-opinion list of a row. The diplomacy (*row) keeps one 24-byte list per target
// (+0x308, count +0x314); the row's index is the int16 at +0x14. That list when the index is in range and its
// count (+0x14) is not 0, otherwise the diplomacy's own list at +0x318.
inline const unsigned char* TimedList(const unsigned char* row) noexcept {
    const auto* dip = At<const unsigned char*>(row, 0);
    const int index = static_cast<std::int16_t>(At<std::uint64_t>(row, 0x10) >> 32);
    if (index >= 0 && index < At<std::int32_t>(dip, 0x314)) {
        const auto* list = At<const unsigned char*>(dip, 0x308) + static_cast<std::size_t>(index) * 24;
        if (At<std::int32_t>(list, 0x14) != 0) return list;
    }
    return dip + 0x318;
}

// The rebel, pirate and natives indexes 0xCFFF0 compares with (its rip-relative globals).
struct Specials {
    const std::int32_t* rebel = nullptr;
    const std::int32_t* pirate = nullptr;
    const std::int32_t* natives = nullptr;
};

// 0xCFFF0(&tag): the tag names a real country: byte 7 set, byte 6 not 7, and the index none of the three.
inline bool TagExists(const unsigned char* tag, const Specials& s) noexcept {
    if (tag[7] == 0 || tag[6] == 7) return false;
    const int index = At<std::int16_t>(tag, 4);
    return index != *s.rebel && index != *s.pirate && index != *s.natives;
}

// 0x985B0(a, b): the same country index (the low 16 bits of the high halves).
inline bool SameCountry(std::uint64_t a, std::uint64_t b) noexcept {
    return static_cast<std::uint16_t>(a >> 32) == static_cast<std::uint16_t>(b >> 32);
}

// 0xC62E0(set, i): bit i of the bit set whose words +8 points to (i zero-extended, as the game passes it).
inline bool BitSet(const unsigned char* set, std::uint32_t i) noexcept {
    const auto* words = At<const unsigned char*>(set, 8);
    return ((At<std::uint32_t>(words, (static_cast<std::size_t>(i) >> 5) * 4) >> (i & 31)) & 1) != 0;
}

// The `alive` argument the loop passes to 0xA6BEE0: false only for a country with no provinces (0x9A160 on
// +0x1330: its count +0x14 is 0) whose tag byte 6 is not 7 (0x985D0 on +0x20).
inline bool Alive(const unsigned char* country) noexcept {
    return At<std::int32_t>(country, 0x1344) != 0 || country[0x26] == 7;
}

// --- the rules: a call left out writes nothing ------------------------------------------------------------------

// The truce update 0xA675B0 writes nothing but its own flags byte back: the truce bit is clear, and the last
// war is after today, today is the unset date, or the last war is not after the start date (the order of the
// function's tests; the comparisons are signed).
inline bool TruceIdle(const unsigned char* row, const Layout& l, const Dates& d) noexcept {
    if ((row[l.truceFlags] & l.truceMask) != 0) return false;
    const std::int32_t lastWar = At<std::int32_t>(row, l.lastWar);
    return lastWar > d.current || d.current == d.unset || lastWar <= d.start;
}

// The spy-network decay 0xA67550 writes nothing: the network is being built, or it is 0 or less.
inline bool SpyIdle(const unsigned char* row, const Layout& l) noexcept {
    return (row[l.spyFlags] & l.spyBuildMask) != 0 || At<std::int16_t>(row, l.spy) <= 0;
}

// The expirations 0xA6BEE0 with alive = 0 act only when the first entry of the diplomacy's 16-byte list (key
// int32, object) whose key is the target's index has an object (two virtual calls on it); otherwise they return.
// This is the search itself, for the check of the marks.
inline bool ReparationsAct(const unsigned char* diplomacy, int target, const Layout& l) noexcept {
    const auto* entries = At<const unsigned char*>(diplomacy, l.reparations);
    const std::int32_t count = At<std::int32_t>(diplomacy, l.reparationsCount);
    for (std::int32_t i = 0; i < count; ++i) {
        const unsigned char* e = entries + static_cast<std::size_t>(i) * 16;
        if (At<std::int32_t>(e, 0) == target) return At<const void*>(e, 8) != nullptr;
    }
    return false;
}

// The casus belli map is empty: its size follows its list head (an MSVC unordered map: head, size, buckets).
inline bool CbMapEmpty(const unsigned char* diplomacy, const Layout& l) noexcept {
    return At<std::uint64_t>(diplomacy, l.cbMapHead + 8) == 0;
}

// FNV-1a over a byte range: the check's fingerprint of a list the game might change.
inline std::uint64_t Fingerprint(const unsigned char* data, std::size_t size,
                                 std::uint64_t h = 0xCBF29CE484222325ull) noexcept {
    for (std::size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 0x100000001B3ull;
    return h;
}

// What the check compares of a diplomacy's lists: the reparations entries and their count, and every node of the
// casus belli map (its key and its list count, the two fields 0x28CAE0 reads) with the map's size.
inline std::uint64_t ListsFingerprint(const unsigned char* dip, const Layout& l) noexcept {
    const std::int32_t count = At<std::int32_t>(dip, l.reparationsCount);
    std::uint64_t h = Fingerprint(reinterpret_cast<const unsigned char*>(&count), 4);
    const auto* entries = At<const unsigned char*>(dip, l.reparations);
    if (count > 0 && entries != nullptr) h = Fingerprint(entries, static_cast<std::size_t>(count) * 16, h);
    const auto* head = At<const unsigned char*>(dip, l.cbMapHead);
    const std::uint64_t size = At<std::uint64_t>(dip, l.cbMapHead + 8);
    h = Fingerprint(reinterpret_cast<const unsigned char*>(&size), 8, h);
    if (head == nullptr) return h;
    const unsigned char* node = At<const unsigned char*>(head, 0);
    for (std::uint64_t i = 0; i < size && node != nullptr && node != head; ++i) {
        const std::int32_t fields[2] = {At<std::int32_t>(node, 0x10), At<std::int32_t>(node, 0x28)};
        h = Fingerprint(reinterpret_cast<const unsigned char*>(fields), 8, h);
        node = At<const unsigned char*>(node, 0);
    }
    return h;
}

// --- marks -----------------------------------------------------------------------------------------------------

// The answers of the two searches the first loop's callees begin with, for every country index at once: the
// casus belli lookup 0x28CAE0(diplomacy, tag) and the reparations search of 0xA6BEE0. One walk of the casus
// belli map's list (keys are int32; 0x28CAE0 hashes the int16 index sign-extended, so a key outside the int16
// range never matches) or of the reparations list stamps an index with the current epoch; the answers are
// those of the game's searches:
// - casus belli: a node with the key whose list count (+0x28) is above 0. The lookup walks the key's bucket from
//   its last node back and takes the first node with the key, so of equal keys the last one in list order counts;
//   the walk keeps the last one.
// - reparations: the first entry with the key, and whether its object is not null.
// The marks are of one diplomacy. Dirty() forgets them: the module calls it after every call of the game that it
// made in the loop (any of them can change either list, and their writers are not all known: 0xA6BEE0 makes
// virtual calls), so a mark is never older than the last call the game made.
class Marks {
public:
    Marks() : stamps_(new std::uint32_t[4 * kKeys]()) {}

    // 0x28CAE0's answer for this diplomacy and key, or -1 when its map cannot be walked (no head, a list longer
    // than its size): the module then leaves the call to the game.
    int HasCb(const unsigned char* dip, std::int32_t key, const Layout& l) noexcept {
        if (CbMapEmpty(dip, l)) return 0;
        if (key < -32768 || key > 32767) return 0;
        if (cbFor_ != dip && !BuildCb(dip, l)) return -1;
        const std::size_t k = static_cast<std::uint16_t>(key);
        return stamps_[k] == cbEpoch_ ? static_cast<int>(stamps_[kKeys + k] != 0) : 0;
    }

    // Whether 0xA6BEE0 with alive = 0 acts, or -1 when the list cannot be read (a negative count).
    int RepActs(const unsigned char* dip, std::int32_t key, const Layout& l) noexcept {
        if (At<std::int32_t>(dip, l.reparationsCount) == 0) return 0;
        if (key < -32768 || key > 32767) return 0;
        if (repFor_ != dip && !BuildRep(dip, l)) return -1;
        const std::size_t k = static_cast<std::uint16_t>(key);
        return stamps_[2 * kKeys + k] == repEpoch_ ? static_cast<int>(stamps_[3 * kKeys + k] != 0) : 0;
    }

    void Dirty() noexcept {
        cbFor_ = nullptr;
        repFor_ = nullptr;
    }

    std::uint64_t builds = 0;

private:
    static constexpr std::size_t kKeys = 65536;

    static std::uint32_t Next(std::uint32_t& epoch, std::uint32_t* stamps) noexcept {
        if (++epoch == 0) {
            std::memset(stamps, 0, kKeys * sizeof(std::uint32_t));
            epoch = 1;
        }
        return epoch;
    }

    // A build forgets the marks it replaces before it stamps anything: a build that fails part-way has stamped some
    // keys under the new epoch, which must not be read as the earlier diplomacy's marks.
    bool BuildCb(const unsigned char* dip, const Layout& l) noexcept {
        cbFor_ = nullptr;
        const auto* head = At<const unsigned char*>(dip, l.cbMapHead);
        const std::uint64_t size = At<std::uint64_t>(dip, l.cbMapHead + 8);
        if (head == nullptr) return false;
        const std::uint32_t epoch = Next(cbEpoch_, stamps_.get());
        const unsigned char* node = At<const unsigned char*>(head, 0);
        std::uint64_t n = 0;
        for (; node != head; ++n) {
            if (n == size || node == nullptr) return false;
            const std::int32_t key = At<std::int32_t>(node, 0x10);
            if (key >= -32768 && key <= 32767) {
                const std::size_t k = static_cast<std::uint16_t>(key);
                stamps_[k] = epoch;
                stamps_[kKeys + k] = At<std::int32_t>(node, 0x28) > 0 ? 1 : 0;
            }
            node = At<const unsigned char*>(node, 0);
        }
        if (n != size) return false;
        cbFor_ = dip;
        ++builds;
        return true;
    }

    bool BuildRep(const unsigned char* dip, const Layout& l) noexcept {
        repFor_ = nullptr;
        const std::int32_t count = At<std::int32_t>(dip, l.reparationsCount);
        const auto* entries = At<const unsigned char*>(dip, l.reparations);
        if (count < 0 || entries == nullptr) return false;
        std::uint32_t* stamps = stamps_.get() + 2 * kKeys;
        const std::uint32_t epoch = Next(repEpoch_, stamps);
        for (std::int32_t i = 0; i < count; ++i) {
            const unsigned char* e = entries + static_cast<std::size_t>(i) * 16;
            const std::int32_t key = At<std::int32_t>(e, 0);
            if (key < -32768 || key > 32767) continue;
            const std::size_t k = static_cast<std::uint16_t>(key);
            if (stamps[k] == epoch) continue;  // the search takes the first entry with the key
            stamps[k] = epoch;
            stamps[kKeys + k] = At<const void*>(e, 8) != nullptr ? 1 : 0;
        }
        repFor_ = dip;
        ++builds;
        return true;
    }

    std::unique_ptr<std::uint32_t[]> stamps_;  // cb stamps, cb answers, reparations stamps, reparations answers
    std::uint32_t cbEpoch_ = 0, repEpoch_ = 0;
    const unsigned char* cbFor_ = nullptr;
    const unsigned char* repFor_ = nullptr;
};

// --- loop 1: every country, 0x2F3F20 to 0x2F40A5 ----------------------------------------------------------------

// What the game's registers and frame hold at 0x2F3F20, and what the loop leaves in them at 0x2F40A5.
struct TargetsIn {
    unsigned char* country = nullptr;       // r12, the country of the update
    const unsigned char* ownTag = nullptr;  // r15, its tag (+0x20)
    unsigned char* countries = nullptr;     // r13 + 0x1CE8 (0x1295C0), the vector of every country
};
struct TargetsOut {
    std::uint64_t end = 0;                  // rbx, [rbp+0x18], [rbp+0x78]: the end the loop read at its start
    std::uint64_t slot278 = 0;              // [rbp+0x278]: the end, then each country's tag
    unsigned char* lastCountry = nullptr;   // rsi, when the loop ran
    std::uint64_t lastTag = 0;              // [rbp-0x10], when a country passed the first two tests
    unsigned char* lastRow = nullptr;       // r13, when one got as far as its row
    std::uint64_t ownTag = 0;               // [rsp+0x70], when a row was not null
    bool ran = false, tagged = false, rowed = false, owned = false;
};

// The loop over the country vector as 0x2F36C0 runs it: from its begin to the end read once at the start, the
// tag tests, the row of the target's index, then the casus belli expirations 0xA6BCF0(row) for a target whose
// discovery flag (+0x14B0 -> +0x959 bit 4) is set and that has not discovered this country (bit of its index in
// +0x5D8) and whose tag bytes allow it, or else the expirations 0xA6BEE0(row, alive).
template <class G> TargetsOut Targets(G& g, const TargetsIn& in, const Specials& specials) {
    TargetsOut out;
    const std::uint64_t begin = g.FlowBegin(in.countries, At<std::uint64_t>(in.countries, 0));
    out.end = g.FlowEnd(in.countries, At<std::uint64_t>(in.countries, 8));
    out.slot278 = out.end;
    for (std::uint64_t it = begin; !g.FlowAtEnd(it, out.end, it == out.end); it += 8) {
        auto* c = reinterpret_cast<unsigned char*>(At<std::uint64_t>(reinterpret_cast<const void*>(it), 0));
        out.lastCountry = c;
        out.ran = true;
        const std::uint64_t tag = At<std::uint64_t>(c, 0x20);
        out.slot278 = tag;
        unsigned char tagBytes[8];
        std::memcpy(tagBytes, &tag, 8);
        if (!g.FlowExists(tagBytes, TagExists(tagBytes, specials))) continue;
        const std::uint64_t own = At<std::uint64_t>(in.ownTag, 0);
        if (g.FlowSame(tag, own, SameCountry(tag, own))) continue;
        out.lastTag = tag;
        out.tagged = true;
        const int index = g.FlowIndex(tagBytes, TagIndex(tag));
        const unsigned char* rows = in.country + 0x1510;
        unsigned char* row = g.FlowRow(rows, static_cast<std::uint32_t>(index), Row(rows, static_cast<std::uint32_t>(index)));
        out.lastRow = row;
        out.rowed = true;
        if (row == nullptr) continue;
        const auto* disc = At<const unsigned char*>(c, 0x14B0);
        const std::uint64_t own2 = At<std::uint64_t>(in.ownTag, 0);
        out.ownTag = own2;
        out.owned = true;
        unsigned char ownBytes[8];
        std::memcpy(ownBytes, &own2, 8);
        bool cb = (disc[0x959] & 0x10) != 0 && g.FlowByte7(ownBytes, ownBytes[7] != 0) &&
                  !g.FlowIs7(ownBytes, ownBytes[6] == 7);
        if (cb) {
            const int ownIndex = g.FlowIndex(ownBytes, TagIndex(own2));
            cb = !g.FlowBit(disc + 0x5D8, static_cast<std::uint32_t>(ownIndex),
                            BitSet(disc + 0x5D8, static_cast<std::uint32_t>(ownIndex)));
        }
        if (cb) {
            g.Cb(row);
        } else {
            g.Expire(row, g.FlowAlive(c, Alive(c)));
        }
    }
    return out;
}

// --- loop 2: the country's relation rows, 0x2F40B4 to 0x2F4217 ---------------------------------------------------

struct RowsIn {
    const unsigned char* rows = nullptr;     // rdi + 0x18 (rdi = r12 + 0x14F8), the accessor's vector
    const unsigned char* sizeVec = nullptr;  // r12 + 0x1510, the vector the count and the inner loop read
    std::uint32_t r14 = 0;                   // r14d, 0 in this function
    const std::int32_t* expiry = nullptr;    // rbp + 0x98, the date the timed opinions compare with
};
struct RowsOut {
    bool any = false;          // the count was above 0: the game leaves at 0x2F4217, otherwise at 0x2F4220
    std::uint32_t esi = 0;     // esi and [rbp+0x278]
    std::uint32_t ebx = 0;     // ebx, when a row got as far as its timed list
    bool ebxSet = false;
    bool inner = false;        // the timed-opinion loop ran (it sets rdi = r12 + 0x14F8 and r14d = 0 after it)
};

// The loop over the rows as 0x2F36C0 runs it: for every row that is not null, the truce update 0xA675B0, the
// spy decay 0xA67550 and, while the timed-opinion list's count read at its start is above 0, its entries; an
// expired entry (date +0x18 before the expiry with byte +0x26 clear, or a value +0x20 under 1000 in size with
// byte +0x24 clear) is removed with 0xA6FFE0(row, entry, -1). The row is fetched again before every call and
// the count again after every row, as the game does.
template <class G> RowsOut Rows(G& g, const RowsIn& in) {
    RowsOut out;
    std::uint32_t esi = in.r14;
    out.esi = esi;
    if (static_cast<std::int32_t>(g.FlowCount(in.sizeVec, RowCount(in.sizeVec))) <= 0) return out;
    out.any = true;
    const unsigned char* rows = in.rows;
    for (;;) {
        const std::uint32_t r13 = esi;
        if (g.FlowRow(rows, r13, Row(rows, r13)) != nullptr) {
            g.Truce(g.FlowRow(rows, r13, Row(rows, r13)));
            g.Spy(g.FlowRow(rows, r13, Row(rows, r13)));
            std::uint32_t ebx = in.r14;
            out.ebx = ebx;
            out.ebxSet = true;
            const unsigned char* row = g.FlowRow(rows, r13, Row(rows, r13));
            std::int32_t count = At<std::int32_t>(g.FlowTimed(row, TimedList(row)), 0x14);
            if (count > 0) {
                std::uint64_t off = in.r14;
                do {
                    const unsigned char* r = g.FlowRow(in.sizeVec, r13, Row(in.sizeVec, r13));
                    const unsigned char* list = g.FlowTimed(r, TimedList(r));
                    auto* e = At<unsigned char*>(At<const unsigned char*>(list, 8), off);
                    bool remove;
                    if (g.FlowBefore(e, in.expiry, At<std::int32_t>(e, 0x18) < *in.expiry) &&
                        !g.FlowByte26(e, e[0x26] != 0)) {
                        remove = true;
                    } else {
                        remove = g.FlowPerMille(e, At<std::int32_t>(e, 0x20) / 1000) == 0 &&
                                 !g.FlowByte24(e, e[0x24] != 0);
                    }
                    if (remove) {
                        g.RemoveTimed(g.FlowRow(in.sizeVec, r13, Row(in.sizeVec, r13)), e);
                        --ebx;
                        off -= 8;
                        --count;
                    }
                    ++ebx;
                    off += 8;
                } while (static_cast<std::int32_t>(ebx) < count);
                out.ebx = ebx;
                out.inner = true;
                rows = in.sizeVec;  // after the inner loop the game sets rdi = r12 + 0x14F8 again: rdi + 0x18 is +0x1510
            }
        }
        ++esi;
        if (static_cast<std::int32_t>(esi) >= static_cast<std::int32_t>(g.FlowCount(in.sizeVec, RowCount(in.sizeVec)))) break;
    }
    out.esi = esi;
    return out;
}

// The module's sampled check: every `every`th call (every call with every = 1). One thread, the game's
// main thread, uses it.
class Sampler {
public:
    explicit Sampler(std::uint32_t every) noexcept : every_(every) {}
    bool Next() noexcept {
        if (++count_ < every_) return false;
        count_ = 0;
        return true;
    }

private:
    std::uint32_t every_;
    std::uint32_t count_ = 0;
};

// --- the relations' monthly progress, 0x28AB40(diplomacy) -------------------------------------------------------
//
// For every row of the diplomacy's rows (+0x18, +0x20) the game takes the list of relations of the row's diplomacy
// (+0, its +0x38, 24 bytes per country: the data +8, the count +0x14) for the row's target (+0x10) and calls the
// vtable slot +0x70 of each relation in it whose target (+0x18) is the row's. Row i belongs to its diplomacy and
// names country i (0x28A670, the only code that makes rows, writes both and nothing writes them later), so the list
// of row i is the diplomacy's own list i; nearly all of them are empty. Progress reads the lists in order and a
// row only when its list is not empty.

constexpr std::size_t kDipRows = 0x18, kDipRowsEnd = 0x20, kDipLists = 0x38, kDipListCount = 0x44;
constexpr std::size_t kListSize = 24, kListData = 8, kListItems = 0x14, kRelationTarget = 0x18;

inline std::int32_t DipRows(const unsigned char* dip) noexcept {
    return static_cast<std::int32_t>(RowCount(dip + kDipRows));
}

// Whether every row is its diplomacy's and names the country of its place: what Progress relies on.
inline bool RowsInPlace(const unsigned char* dip) noexcept {
    const std::int32_t n = DipRows(dip);
    for (std::int32_t i = 0; i < n; ++i) {
        const unsigned char* row = Row(dip + kDipRows, static_cast<std::uint32_t>(i));
        if (At<const unsigned char*>(row, 0) != dip || TagIndex(At<std::uint64_t>(row, kRowTargetTag)) != i) return false;
    }
    return true;
}

// The lists Progress would stop at; for the check's timer.
inline std::int32_t FilledLists(const unsigned char* dip) noexcept {
    const std::int32_t n = DipRows(dip);
    const auto* lists = At<const unsigned char*>(dip, kDipLists);
    std::int32_t filled = 0;
    for (std::int32_t i = 0; i < n; ++i) {
        if (At<std::int32_t>(lists, static_cast<std::size_t>(i) * kListSize + kListItems) != 0) ++filled;
    }
    return filled;
}

// False, with nothing done, when there is not a list for every row: left to the game.
template <class G> bool Progress(G& g, unsigned char* dip) {
    const std::int32_t n = DipRows(dip);
    if (n > At<std::int32_t>(dip, kDipListCount)) return false;
    for (std::int32_t i = 0; i < n; ++i) {
        // read again for each row, as the game does: a relation's call may change anything
        const auto* lists = At<const unsigned char*>(dip, kDipLists);
        if (At<std::int32_t>(lists, static_cast<std::size_t>(i) * kListSize + kListItems) == 0) continue;
        const auto* row = At<const unsigned char*>(dip, kDipRows) + kRowSize * static_cast<std::size_t>(i);
        const int target = TagIndex(At<std::uint64_t>(row, kRowTargetTag));
        const auto* list = At<const unsigned char*>(At<const unsigned char*>(row, 0), kDipLists) +
                           static_cast<std::ptrdiff_t>(target) * static_cast<std::ptrdiff_t>(kListSize);
        auto* const* item = At<unsigned char* const*>(list, kListData);
        auto* const* const end = item + At<std::int32_t>(list, kListItems);
        for (; item != end; ++item) {
            unsigned char* relation = *item;
            const std::uint64_t rowTarget = At<std::uint64_t>(row, kRowTargetTag);
            if (TagIndex(At<std::uint64_t>(relation, kRelationTarget)) == TagIndex(rowTarget)) g.Advance(relation);
        }
    }
    return true;
}

}  // namespace sb::relation_month
