#pragma once

// threat_table: the AI's unit threat queries 0x1998F0 (a unit asks) and 0x199500 (a country asks) answered from a
// copy of their inputs taken once per AI stage (0x77D8A0), instead of looking every entry up again on every call.
//
// Both functions walk one province's bucket of the threat map (0x242BA00, refreshed by 0x1950E0 before the stage):
// 16-byte entries {date stamp (int16), distance (uint8), stamp byte, unit id (2 x uint32), flag (uint8)}. For each
// entry the game looks the id up in the map's stamp table (map + 0x30, an MSVC unordered_map walked backwards from
// the bucket's last node), skips the entry when the stamp is missing or another, looks the unit up (0x14CF730),
// reads the unit's owner (+0xD4) and calls its allegiance (vtable +0x138) twice, and the asking unit's allegiance
// twice; it raises a factor to the distance in a loop. None of that depends on the caller except the date and the
// asking unit, and nothing the AI stage runs writes the map, the unit tables or a unit's +0xD0..+0xD7 or +0x227
// (lab census, docs/design.md#threat_table-simulation-prototype). So the module keeps, per bucket and stage, the
// entries that pass the stamp check and have a unit, with the unit, its allegiance and both powers the game can
// reach, and runs the rest of the loop as the game does: the same strength calls (the caller's evaluator, vtable
// +8), the same relation reads and trust calls (0x197540), in the same order, with the same float operations.
//
// On top of that, a thread keeps the answers of the side that asks (UnitSums, Memo): within a stage the game's
// per-thread strength cache (0x177DF0) gives one value per unit, so a bucket's sums for one asking side, date delta
// and trust byte repeat. 0x1998F0 keeps the two sums before the asking unit's own strength, and reuses them for any
// unit of the side that was not in the window; 0x199500 keeps its answer.
//
// Everything that touches the game goes through a World (the module's reads game memory; the tests' is a fake).

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::threat_table {

// One entry of a bucket, as the game stores it.
struct Entry {
    std::int16_t date;    // +0: the entry counts when date <= the query's date delta
    std::uint8_t dist;    // +2: the power the unit's factor is raised to
    std::uint8_t stamp;   // +3: must equal the stamp table's byte for the id
    std::uint32_t id[2];  // +4: the unit's id (0x14CF730 takes &id)
    std::uint8_t flag;    // +0xC: one more factor (kFlag)
    std::uint8_t pad[3];
};
static_assert(sizeof(Entry) == 16, "threat entry layout");

// The game's constants, read from the instructions that load them (plugin/symbols.toml).
struct Consts {
    float half;     // 0x1D99D94: the rounding addend and a factor
    float start;    // 0x1DC1604: the power's base value
    float base;     // 0x1DC15B4: the factor of an ordinary owner
    float flag;     // 0x1DC1548: entry flag, and a distrusted country's share
    float strength; // 0x1DC14CC: the strength scale
    float country;  // 0x1DC14EC: the extra scale of the country query
    float result;   // 0x1DC1938: the result scale
    int rebels, pirates, natives;  // the special country indexes
};

inline bool Special(const Consts& c, int tag) noexcept { return tag == c.rebels || tag == c.pirates || tag == c.natives; }

// A unit's allegiance as the game returns it (vtable +0x138): 8 bytes, the country index at +4.
struct Allegiance {
    std::uint64_t raw;
    std::int16_t tag() const noexcept { return static_cast<std::int16_t>(raw >> 32); }
    std::uint8_t b6() const noexcept { return static_cast<std::uint8_t>(raw >> 48); }
    std::uint8_t b7() const noexcept { return static_cast<std::uint8_t>(raw >> 56); }
};

// The game's power loop: base multiplied by factor n times (0x199BE1..0x199C3C, 0x1996B5..0x19970C; the eight-way
// unrolled form multiplies in the same order).
inline float Power(float base, float factor, int n) noexcept {
    float acc = base;
    for (int i = 0; i < n; ++i) acc = acc * factor;
    return acc;
}

// One kept entry.
struct Rec {
    void* unit;
    float p0;               // start * f^dist (* flag): every case of 0x199500, and 0x1998F0 without the reduction
    float p1;               // (f * half + half) * f^(dist-1) (* flag): 0x1998F0's reduced case (p0 when dist == 0)
    std::uint64_t alleg;    // the unit's allegiance, when `live` is 0
    std::int16_t date;
    std::uint8_t live;      // 1: call the unit's allegiance at query time (an army that may be a condottiero, an
                            // unknown class)
    std::uint8_t pad[5];
};

// The bucket's entries that the game would not skip for a stamp or a missing unit, in the bucket's order.
template <class World>
void Build(World& w, const Consts& c, const Entry* entries, std::int64_t count, std::vector<Rec>& out) {
    out.clear();
    for (std::int64_t i = 0; i < count; ++i) {
        const Entry& e = entries[i];
        if (!w.StampValid(e)) continue;
        void* unit = w.Unit(e);
        if (unit == nullptr) continue;
        Rec r{};
        r.unit = unit;
        r.date = e.date;
        const float f = Special(c, w.OwnerTag(unit)) ? c.half : c.base;
        r.p0 = Power(c.start, f, e.dist);
        r.p1 = e.dist >= 1 ? Power(f * c.half + c.half, f, e.dist - 1) : c.start;
        if (e.flag != 0) {
            r.p0 = r.p0 * c.flag;
            r.p1 = r.p1 * c.flag;
        }
        std::uint64_t a = 0;
        r.live = w.KnownAllegiance(unit, a) ? 0 : 1;
        r.alleg = a;
        out.push_back(r);
    }
}

// The end of both queries: the sum (over the asking side's own strength and the friends' for 0x1998F0) scaled and
// rounded half up, with floor below zero (0x1A79220 is floorf), truncated as cvttss2si does.
inline int Round(const Consts& c, float x) noexcept {
    float r = x * c.result + c.half;
    if (x < 0.0f) r = std::floor(r);
    return static_cast<int>(r);
}

// The evaluator of 0x1998F0 (param 5): the asking unit, whether trust is checked, the strength evaluator, the
// asking side's own strength.
struct UnitEval {
    void* unit;
    std::uint8_t trust;
    std::uint8_t pad[7];
    void* strength;
    float own;
};
static_assert(sizeof(UnitEval) == 0x20, "unit evaluator layout");

// The two sums of 0x1998F0 over a bucket, before the asking side's own strength is added. They depend on the asking
// unit only through its allegiance and through the one entry that is the asking unit itself, which the game leaves
// out. So they can be kept per asking side: `skipped` says the asking unit was in the window (the sums are then
// that unit's only), and `owners` the units of the asking side in the window, any of which could ask later.
constexpr int kOwners = 4;
struct UnitSums {
    float hostile = 0.0f;
    float friendly = 0.0f;
    bool skipped = false;
    std::uint8_t own = 0;  // units of the asking side in the window; kOwners + 1 means more than kOwners
    void* owners[kOwners] = {};
    // Whether these sums can answer another unit of the same side.
    bool Storable() const noexcept { return !skipped && own <= kOwners; }
    bool Has(const void* unit) const noexcept {
        for (int i = 0; i < own && i < kOwners; ++i)
            if (owners[i] == unit) return true;
        return false;
    }
};

// 0x1998F0's walk over the kept entries, for an asking unit whose allegiance is `qa`.
template <class World>
void WalkUnit(World& w, const Consts& c, const Rec* recs, std::size_t count, int delta, const UnitEval& ev,
              Allegiance qa, UnitSums& s) {
    float hostile = 0.0f, friendly = 0.0f;
    void* const q = ev.unit;
    bool asked = false;
    void* qc = nullptr;
    int qcTag = 0;
    bool qcSpecial = false;
    for (std::size_t i = 0; i < count; ++i) {
        const Rec& r = recs[i];
        if (r.date > delta) continue;
        if (!asked) {  // the game reads the country before each entry; it cannot change within the call
            qc = w.Country(qa.tag());
            qcTag = w.CountryTag(qc);
            qcSpecial = Special(c, qcTag);
            asked = true;
        }
        void* u = r.unit;
        const Allegiance ua{r.live ? w.Allegiance(u) : r.alleg};
        const int uTag = ua.tag();
        int enemy = -1;  // the enemy list scan, once
        bool reduce = false;
        if (ua.b7() != 0 && ua.b6() != 7 && !Special(c, uTag) && static_cast<std::int16_t>(uTag) != qcTag) {
            enemy = w.Enemy(qc, uTag) ? 1 : 0;
            reduce = enemy == 1 || qcSpecial;
        }
        const float acc = reduce ? r.p1 : r.p0;
        if (ua.tag() == qa.tag()) {
            if (s.own < kOwners) s.owners[s.own] = u;
            if (s.own <= kOwners) ++s.own;
        }
        if (u == q) {
            s.skipped = true;
            continue;
        }
        float x = static_cast<float>(w.Strength(ev.strength, u));
        x = x * c.strength;
        x = x * acc;
        if (static_cast<std::int16_t>(uTag) != qcTag) {
            if (enemy < 0) enemy = w.Enemy(qc, uTag) ? 1 : 0;
            if (enemy == 1 || Special(c, uTag) || qcSpecial) {
                hostile = hostile + x;
                continue;
            }
        }
        if (qa.tag() == ua.tag() || w.Relation(qc, uTag) != 0) {
            friendly = friendly + x;
            continue;
        }
        if (ev.trust == 0) continue;
        if (!w.Trust(qc, w.Country(uTag))) hostile = hostile + x * c.flag;
    }
    s.hostile = hostile;
    s.friendly = friendly;
}

// The end of 0x1998F0: the asking side's own strength added to the friends', then the ratio.
inline int FinishUnit(const Consts& c, const UnitSums& s, float own) noexcept {
    if (!(own > 0.0f)) return 1000000000;
    const float friendly = s.friendly + own;
    return Round(c, s.hostile / friendly);
}

// 0x1998F0 over the kept entries.
template <class World>
int QueryUnit(World& w, const Consts& c, const Rec* recs, std::size_t count, int delta, const UnitEval& ev) {
    UnitSums s;
    WalkUnit(w, c, recs, count, delta, ev, Allegiance{w.Allegiance(ev.unit)}, s);
    return FinishUnit(c, s, ev.own);
}

// The evaluator of 0x199500 (param 5): the asking country's tag (at +4), whether trust is checked, the strength
// evaluator.
struct CountryEval {
    std::uint64_t tag;
    std::uint8_t trust;
    std::uint8_t pad[7];
    void* strength;
};

// 0x199500 over the kept entries.
template <class World>
int QueryCountry(World& w, const Consts& c, const Rec* recs, std::size_t count, int delta, const CountryEval& ev) {
    float hostile = 0.0f;
    const Allegiance self{ev.tag};
    void* qc = nullptr;
    int qcTag = 0;
    bool asked = false;
    for (std::size_t i = 0; i < count; ++i) {
        const Rec& r = recs[i];
        if (r.date > delta) continue;
        void* u = r.unit;
        float x = static_cast<float>(w.Strength(ev.strength, u));
        x = x * c.strength;
        x = x * c.country;
        x = x * r.p0;
        const Allegiance ua{r.live ? w.Allegiance(u) : r.alleg};
        if (!asked) {
            qc = w.Country(self.tag());
            qcTag = w.CountryTag(qc);
            asked = true;
        }
        const int uTag = ua.tag();
        if (static_cast<std::int16_t>(uTag) != qcTag) {
            if (w.Enemy(qc, uTag) || Special(c, uTag) || Special(c, qcTag)) {
                hostile = hostile + x;
                continue;
            }
        }
        if (ev.trust == 0) continue;
        if (w.Trust(qc, w.Country(uTag))) continue;
        x = x * c.flag;
        hostile = hostile + x;
    }
    return Round(c, hostile);
}

// A per-thread memo of answers for one asking side: open addressing on (bucket, date delta, trust byte), every entry
// stamped with the epoch it was written in, so Reset empties it at once. A full probe overwrites its first slot.
template <class Value, int Bits>
class Memo {
public:
    static std::uint64_t Key(std::size_t bucket, int delta, std::uint8_t trust) noexcept {
        return (static_cast<std::uint64_t>(bucket) << 33) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(delta)) << 1) ^
               (trust != 0 ? 1u : 0u);
    }
    void Reset() noexcept { ++epoch_; }
    const Value* Find(std::uint64_t key) const noexcept {
        if (slots_.empty()) return nullptr;
        for (std::size_t i = 0, at = Home(key); i < kProbe; ++i, at = (at + 1) & kMask) {
            const Slot& s = slots_[at];
            if (s.epoch != epoch_) return nullptr;
            if (s.key == key) return &s.value;
        }
        return nullptr;
    }
    void Put(std::uint64_t key, const Value& v) {
        if (slots_.empty()) slots_.resize(std::size_t{1} << Bits);
        std::size_t at = Home(key);
        for (std::size_t i = 0, p = at; i < kProbe; ++i, p = (p + 1) & kMask) {
            if (slots_[p].epoch != epoch_ || slots_[p].key == key) {
                at = p;
                break;
            }
        }
        slots_[at] = Slot{key, epoch_, v};
    }

private:
    static constexpr std::size_t kMask = (std::size_t{1} << Bits) - 1;
    static constexpr std::size_t kProbe = 8;
    struct Slot {
        std::uint64_t key = 0;
        std::uint64_t epoch = 0;
        Value value{};
    };
    static std::size_t Home(std::uint64_t key) noexcept {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> (64 - Bits));
    }
    std::vector<Slot> slots_;
    std::uint64_t epoch_ = 1;
};

// 0x1998F0 through the asking side's memo (the caller resets it when the side, the evaluator or the stage changes).
template <class World, int Bits>
int MemoUnit(World& w, const Consts& c, Memo<UnitSums, Bits>& m, std::size_t bucket, const Rec* recs,
             std::size_t count, int delta, const UnitEval& ev, Allegiance qa, bool& hit, bool* stored = nullptr) {
    const std::uint64_t key = Memo<UnitSums, Bits>::Key(bucket, delta, ev.trust);
    const UnitSums* kept = m.Find(key);
    hit = kept != nullptr && !kept->Has(ev.unit);
    if (stored != nullptr) *stored = false;
    if (hit) return FinishUnit(c, *kept, ev.own);
    UnitSums s;
    WalkUnit(w, c, recs, count, delta, ev, qa, s);
    if (s.Storable()) {
        m.Put(key, s);
        if (stored != nullptr) *stored = true;
    }
    return FinishUnit(c, s, ev.own);
}

// 0x199500 through the asking country's memo.
template <class World, int Bits>
int MemoCountry(World& w, const Consts& c, Memo<int, Bits>& m, std::size_t bucket, const Rec* recs, std::size_t count,
                int delta, const CountryEval& ev, bool& hit) {
    const std::uint64_t key = Memo<int, Bits>::Key(bucket, delta, ev.trust);
    const int* kept = m.Find(key);
    hit = kept != nullptr;
    if (hit) return *kept;
    const int value = QueryCountry(w, c, recs, count, delta, ev);
    m.Put(key, value);
    return value;
}

// verify's diagnosis of a difference: a World that logs, in call order, every answer of the game a walk reads, so
// two walks of the same key can be compared read by read (FirstDiff).
enum ReadKind : std::uint8_t { kReadCountry = 1, kReadAllegiance, kReadEnemy, kReadRelation, kReadTrust, kReadStrength };
struct Read {
    std::uint8_t kind;
    std::int64_t arg;    // the tag, or the unit or country pointer
    std::int64_t value;
    bool operator==(const Read& o) const noexcept { return kind == o.kind && arg == o.arg && value == o.value; }
};

template <class World>
class Recording {
public:
    Recording(World& w, std::vector<Read>& log) : w_(w), log_(log) {}
    bool StampValid(const Entry& e) const { return w_.StampValid(e); }
    void* Unit(const Entry& e) const { return w_.Unit(e); }
    int OwnerTag(const void* unit) const { return w_.OwnerTag(unit); }
    bool KnownAllegiance(const void* unit, std::uint64_t& out) const { return w_.KnownAllegiance(unit, out); }
    int CountryTag(const void* country) const { return w_.CountryTag(country); }
    void* Country(int tag) {
        void* c = w_.Country(tag);
        Log(kReadCountry, tag, reinterpret_cast<std::int64_t>(c));
        return c;
    }
    std::uint64_t Allegiance(void* unit) {
        const std::uint64_t a = w_.Allegiance(unit);
        Log(kReadAllegiance, reinterpret_cast<std::int64_t>(unit), static_cast<std::int64_t>(a));
        return a;
    }
    bool Enemy(const void* country, int tag) {
        const bool e = w_.Enemy(country, tag);
        Log(kReadEnemy, tag, e ? 1 : 0);
        return e;
    }
    int Relation(const void* country, int tag) {
        const int r = w_.Relation(country, tag);
        Log(kReadRelation, tag, r);
        return r;
    }
    bool Trust(void* country, void* other) {
        const bool t = w_.Trust(country, other);
        Log(kReadTrust, reinterpret_cast<std::int64_t>(other), t ? 1 : 0);
        return t;
    }
    std::int64_t Strength(void* evaluator, void* unit) {
        const std::int64_t s = w_.Strength(evaluator, unit);
        Log(kReadStrength, reinterpret_cast<std::int64_t>(unit), s);
        return s;
    }

private:
    void Log(ReadKind k, std::int64_t arg, std::int64_t value) { log_.push_back(Read{k, arg, value}); }
    World& w_;
    std::vector<Read>& log_;
};

// The first read at which two logs differ (a shorter log differs at its end), or -1 when they are equal.
inline std::ptrdiff_t FirstDiff(const std::vector<Read>& a, const std::vector<Read>& b) noexcept {
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i)
        if (!(a[i] == b[i])) return static_cast<std::ptrdiff_t>(i);
    return a.size() == b.size() ? -1 : static_cast<std::ptrdiff_t>(n);
}

// The first kept entry that differs between two copies of a bucket (a shorter copy differs at its end), or -1.
// `field` names what differs: 1 unit, 2 date, 3 powers, 4 allegiance, 5 count.
inline std::ptrdiff_t FirstRecDiff(const std::vector<Rec>& a, const std::vector<Rec>& b, int& field) noexcept {
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        field = a[i].unit != b[i].unit ? 1 : a[i].date != b[i].date ? 2
                : (std::memcmp(&a[i].p0, &b[i].p0, sizeof(float)) != 0 || std::memcmp(&a[i].p1, &b[i].p1, sizeof(float)) != 0) ? 3
                : (a[i].live != b[i].live || a[i].alleg != b[i].alleg) ? 4 : 0;
        if (field != 0) return static_cast<std::ptrdiff_t>(i);
    }
    field = a.size() == b.size() ? 0 : 5;
    return field == 0 ? -1 : static_cast<std::ptrdiff_t>(n);
}

// The game's loops as the disassembly reads, entry by entry with every lookup, for the tests' comparisons.
template <class World>
int ReferenceUnit(World& w, const Consts& c, const Entry* entries, std::int64_t count, int delta, const UnitEval& ev) {
    float hostile = 0.0f, friendly = 0.0f;
    for (std::int64_t i = 0; i < count; ++i) {
        const Entry& e = entries[i];
        const bool skip = !w.StampValid(e);
        if (delta < e.date || skip) continue;
        void* u = w.Unit(e);
        if (u == nullptr) continue;
        float f = c.base;
        if (Special(c, w.OwnerTag(u))) f = c.half;
        int n = e.dist;
        float acc = c.start;
        void* q = ev.unit;
        const Allegiance qa{w.Allegiance(q)};
        void* qc = w.Country(qa.tag());
        const Allegiance ua{w.Allegiance(u)};
        if (ua.b7() != 0 && ua.b6() != 7 && !Special(c, ua.tag()) && ua.tag() != w.CountryTag(qc)) {
            if (w.Enemy(qc, ua.tag()) || Special(c, w.CountryTag(qc))) {
                n = n - 1;
                if (n >= 0) acc = f * c.half + c.half;
            }
        }
        for (int k = 0; k < n; ++k) acc = acc * f;
        if (e.flag != 0) acc = acc * c.flag;
        if (u == q) continue;
        float x = static_cast<float>(w.Strength(ev.strength, u)) * c.strength * acc;
        const Allegiance qa2{w.Allegiance(q)};
        void* qc2 = w.Country(qa2.tag());
        const Allegiance ua2{w.Allegiance(u)};
        if (ua2.tag() != w.CountryTag(qc2)) {
            if (w.Enemy(qc2, ua2.tag()) || Special(c, ua2.tag()) || Special(c, w.CountryTag(qc2))) {
                hostile += x;
                continue;
            }
        }
        if (qa2.tag() == ua2.tag() || w.Relation(qc2, ua2.tag()) != 0) {
            friendly += x;
            continue;
        }
        if (ev.trust == 0) continue;
        if (!w.Trust(qc2, w.Country(ua2.tag()))) hostile += x * c.flag;
    }
    if (!(ev.own > 0.0f)) return 1000000000;
    friendly += ev.own;
    hostile = hostile / friendly;
    return Round(c, hostile);
}

template <class World>
int ReferenceCountry(World& w, const Consts& c, const Entry* entries, std::int64_t count, int delta,
                     const CountryEval& ev) {
    float hostile = 0.0f;
    for (std::int64_t i = 0; i < count; ++i) {
        const Entry& e = entries[i];
        const bool skip = !w.StampValid(e);
        if (delta < e.date || skip) continue;
        void* u = w.Unit(e);
        if (u == nullptr) continue;
        float f = c.base;
        if (Special(c, w.OwnerTag(u))) f = c.half;
        float acc = c.start;
        for (int k = 0; k < e.dist; ++k) acc = acc * f;
        if (e.flag != 0) acc = acc * c.flag;
        float x = static_cast<float>(w.Strength(ev.strength, u)) * c.strength * c.country * acc;
        const Allegiance ua{w.Allegiance(u)};
        void* qc = w.Country(Allegiance{ev.tag}.tag());
        if (ua.tag() != w.CountryTag(qc)) {
            if (w.Enemy(qc, ua.tag()) || Special(c, ua.tag()) || Special(c, w.CountryTag(qc))) {
                hostile += x;
                continue;
            }
        }
        if (ev.trust == 0) continue;
        if (w.Trust(qc, w.Country(ua.tag()))) continue;
        x *= c.flag;
        hostile += x;
    }
    return Round(c, hostile);
}

}  // namespace sb::threat_table
