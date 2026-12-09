#pragma once

// stage_units: what the AI's army code asks about units during one AI stage (0x77D8A0), answered from one look at
// the provinces' unit lists.
//
// Two things, both of which hold for the whole stage (docs/design.md, stage_units):
// - a unit's strength (0x177DF0). The game keeps it per worker thread; here one value serves every thread.
// - which provinces have no land unit but the asking army, standing there or on its way in. There 0xEDD00, 0xED7F0,
//   0x10D600 and 0x971B60 do nothing (0xED7F0 answers 10000).
//
// Everything that touches the game goes through a World (the module's reads game memory; the tests' is a fake).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sb::stage_units {

// The land units of one province: none (nullptr), one (the unit), or several (kMany).
inline const void* const kMany = reinterpret_cast<const void*>(std::uintptr_t{1});

struct Presence {
    const void* standing = nullptr;  // in the province's own unit list
    const void* incoming = nullptr;  // in any province's list, with a path that starts with this province
};

inline void Add(const void*& at, const void* unit) noexcept {
    if (at == nullptr) {
        at = unit;
    } else if (at != unit) {
        at = kMany;
    }
}

// No land unit, or only the asking army, which every one of the four functions leaves out.
inline bool NoneBut(const void* at, const void* asker) noexcept { return at == nullptr || at == asker; }

// 0xEDD00 writes its tag only for a land unit other than the asker that stands in the province or is on its way in.
inline bool NoEnemyAt(const Presence& p, const void* asker) noexcept {
    return NoneBut(p.standing, asker) && NoneBut(p.incoming, asker);
}
// 0xED7F0 answers 10000 unless a land unit other than the asker is on its way in.
inline bool NoArrival(const Presence& p, const void* asker) noexcept { return NoneBut(p.incoming, asker); }
constexpr int kNoArrival = 10000;
// 0x10D600 and 0x971B60 write nothing unless a land unit other than the asker stands in the province.
inline bool NoneStanding(const Presence& p, const void* asker) noexcept { return NoneBut(p.standing, asker); }

// A unit's strength this stage: worked out once, by the first thread that asks. Until it is ready the other
// threads ask the game.
struct Strength {
    enum : std::uint32_t { kEmpty, kBusy, kReady };
    const void* unit = nullptr;
    std::atomic<std::uint32_t> state{kEmpty};
    std::int32_t most = 0;  // the getter raises the caller's last argument to at least this
    std::int64_t value = 0;

    bool Claim() noexcept {
        std::uint32_t empty = kEmpty;
        return state.compare_exchange_strong(empty, kBusy, std::memory_order_acquire);
    }
    void Publish(std::int64_t strength, std::int32_t pips) noexcept {
        value = strength;
        most = pips;
        state.store(kReady, std::memory_order_release);
    }
    bool Ready() const noexcept { return state.load(std::memory_order_acquire) == kReady; }
};

// The stage's units by address: open addressing, filled by one thread before any other looks.
class UnitTable {
public:
    void Reset(std::size_t units) {
        std::size_t want = 64;
        while (want < units * 2) want *= 2;
        if (want > capacity_) {
            slots_.reset(new Strength[want]);
            capacity_ = want;
            return;
        }
        for (std::size_t i = 0; i < capacity_; ++i) {
            slots_[i].unit = nullptr;
            slots_[i].state.store(Strength::kEmpty, std::memory_order_relaxed);
        }
    }
    void Insert(const void* unit) noexcept {
        for (std::size_t i = Hash(unit);; ++i) {
            Strength& s = slots_[i & (capacity_ - 1)];
            if (s.unit == unit) return;
            if (s.unit == nullptr) {
                s.unit = unit;
                return;
            }
        }
    }
    Strength* Find(const void* unit) const noexcept {
        if (capacity_ == 0 || unit == nullptr) return nullptr;
        for (std::size_t i = Hash(unit);; ++i) {
            Strength& s = slots_[i & (capacity_ - 1)];
            if (s.unit == unit) return &s;
            if (s.unit == nullptr) return nullptr;
        }
    }

private:
    static std::size_t Hash(const void* unit) noexcept {
        return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(unit) >> 4) * 0x9E3779B97F4A7C15ull >> 40);
    }
    std::unique_ptr<Strength[]> slots_;
    std::size_t capacity_ = 0;  // a power of two, at least twice the units
};

// One AI stage's look at the units.
struct Stage {
    std::vector<Presence> provinces;
    UnitTable units;
    std::vector<const void*> found;  // Build's list of units

    const Presence* At(std::size_t province) const noexcept {
        return province < provinces.size() ? &provinces[province] : nullptr;
    }
};

// What a path's first province is when the unit has no path, and when its id is no province's.
constexpr std::int64_t kNoPath = -1;
constexpr std::int64_t kBadPath = -2;

// Reads every province's unit list into the stage. False when something is not as the module expects (then the
// stage is the game's): more units than kMaxUnits, or a path to no province.
constexpr std::size_t kMaxUnits = 1000000;
template <class World>
bool Build(World& w, Stage& stage) {
    const std::size_t count = w.Provinces();
    stage.provinces.assign(count, Presence{});
    stage.found.clear();
    for (std::size_t i = 0; i < count; ++i) {
        w.Ahead(i);
        for (auto node = w.First(i); node != nullptr; node = w.Next(node)) {
            const void* unit = w.Unit(node);
            if (stage.found.size() >= kMaxUnits) return false;
            stage.found.push_back(unit);
            if (w.Fleet(unit)) continue;
            Add(stage.provinces[i].standing, unit);
            const std::int64_t to = w.PathStart(unit);
            if (to == kNoPath) continue;
            if (to < 0 || static_cast<std::size_t>(to) >= count) return false;
            Add(stage.provinces[static_cast<std::size_t>(to)].incoming, unit);
        }
    }
    stage.units.Reset(stage.found.size());
    for (const void* unit : stage.found) stage.units.Insert(unit);
    return true;
}

}  // namespace sb::stage_units
