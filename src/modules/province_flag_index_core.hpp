// province_flag_index, the part without the game: per flag id a bitset over the positions of the game's province
// list, a superset of the provinces whose flag vectors hold the id, and the walk that visits only set positions.
//
// The game's every_province effect (0x6367A0), any_province trigger (0xC1F860) and random_province's list builder
// (0x63FBC0) go through the whole province list (game state + 0x1CD8) in order; for each province they set the
// scope and evaluate the limit's children in order until one is false. When the first child is a static flag test, a province without the flag stops there,
// and the game does nothing else for it: no other child runs, no effect, no lasting state. So a walk may skip such
// provinces, provided it visits every province that holds the flag at the moment the game would test it.
//
// The bitsets keep that: a bit is set for every province that holds the flag (built from the flag vectors, then
// set by the game's two writers that add a flag, see province_flag_index.cpp), and cleared only after a look at the
// province's vectors shows the flag absent ("healing" a false positive), with a second look after the clear in case
// a writer on another thread added it meanwhile. A bit that is set without the flag only costs a visit: the game's
// own children run and the first one answers false.
//
// The walk takes the next set position after each visit from the live bitset, so a body that adds the flag to a
// later province visits it as the game does, and one that removes it skips it as the game's test would.
#pragma once

#include <intrin.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sb::pfi {

constexpr std::size_t kFlagSlots = 65536;  // every int16 flag id

class Bits {
public:
    explicit Bits(std::size_t positions)
        : positions_(positions), words_((positions + 63) / 64), data_(new std::atomic<std::uint64_t>[words_]) {
        for (std::size_t i = 0; i < words_; ++i) data_[i].store(0, std::memory_order_relaxed);
    }
    std::size_t positions() const noexcept { return positions_; }
    void Set(std::size_t pos) noexcept {
        if (pos < positions_) data_[pos / 64].fetch_or(std::uint64_t{1} << (pos % 64), std::memory_order_seq_cst);
    }
    void Reset(std::size_t pos) noexcept {
        if (pos < positions_) data_[pos / 64].fetch_and(~(std::uint64_t{1} << (pos % 64)), std::memory_order_seq_cst);
    }
    bool Test(std::size_t pos) const noexcept {
        return pos < positions_ && (data_[pos / 64].load(std::memory_order_seq_cst) >> (pos % 64) & 1) != 0;
    }
    // The first set position >= pos, or positions() when none.
    std::size_t Next(std::size_t pos) const noexcept {
        if (pos >= positions_) return positions_;
        std::size_t w = pos / 64;
        std::uint64_t word = data_[w].load(std::memory_order_seq_cst) & (~std::uint64_t{0} << (pos % 64));
        for (;;) {
            if (word != 0) {
                unsigned long bit = 0;
                _BitScanForward64(&bit, word);
                const std::size_t at = w * 64 + bit;
                return at < positions_ ? at : positions_;
            }
            if (++w >= words_) return positions_;
            word = data_[w].load(std::memory_order_seq_cst);
        }
    }
    std::size_t Count() const noexcept {
        std::size_t n = 0;
        for (std::size_t i = 0; i < words_; ++i) n += static_cast<std::size_t>(__popcnt64(data_[i].load(std::memory_order_relaxed)));
        return n;
    }

private:
    std::size_t positions_;
    std::size_t words_;
    std::unique_ptr<std::atomic<std::uint64_t>[]> data_;
};

// The province list as the index saw it: position -> province id, province id -> position (-1 when absent), and
// one bitset slot per flag id. A new layout (another list, a load) replaces the whole object; the old one is kept
// alive, never freed, because a writer on another thread may still hold it (a few hundred KB per load).
struct Layout {
    const void* list = nullptr;      // the list's address, count and the province array it was read with
    std::int32_t count = 0;
    const void* provinces = nullptr;
    std::vector<std::int32_t> pidAt;
    std::vector<std::int32_t> posOf;
    std::unique_ptr<std::atomic<Bits*>[]> slots{new std::atomic<Bits*>[kFlagSlots]};
    Layout() {
        for (std::size_t i = 0; i < kFlagSlots; ++i) slots[i].store(nullptr, std::memory_order_relaxed);
    }
    Layout(const Layout&) = delete;
    Layout& operator=(const Layout&) = delete;
    std::atomic<Bits*>& Slot(std::int16_t flag) noexcept { return slots[static_cast<std::uint16_t>(flag)]; }
};

class Index {
public:
    Index() = default;
    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;

    Layout* Current() const noexcept { return current_.load(std::memory_order_acquire); }

    // A new layout from the list's province ids in list order (main thread). Ids <= 0 or above maxPid are kept
    // as positions but have no reverse entry. Every bitset of the old layout is dropped with it.
    Layout* Rebuild(const void* list, std::int32_t count, const void* provinces, std::vector<std::int32_t> pids,
                    std::int32_t maxPid) {
        auto* layout = new Layout();
        layout->list = list;
        layout->count = count;
        layout->provinces = provinces;
        layout->posOf.assign(static_cast<std::size_t>(maxPid) + 1, -1);
        for (std::size_t pos = 0; pos < pids.size(); ++pos) {
            const std::int32_t pid = pids[pos];
            if (pid > 0 && pid <= maxPid && layout->posOf[static_cast<std::size_t>(pid)] < 0)
                layout->posOf[static_cast<std::size_t>(pid)] = static_cast<std::int32_t>(pos);
        }
        layout->pidAt = std::move(pids);
        retired_.emplace_back(layout);
        current_.store(layout, std::memory_order_seq_cst);
        ++rebuilds_;
        return layout;
    }

    // Forget every layout and bitset (a load): the next walk builds them again.
    void Drop() noexcept {
        current_.store(nullptr, std::memory_order_seq_cst);
        ++drops_;
    }

    // The list was refilled in place, or a save was loaded or left (any thread): the next Matching drops the layout.
    // A refill may keep the list's address and count with other provinces at its positions, so the layout cannot
    // tell it by comparing them.
    void Invalidate() noexcept { invalidations_.fetch_add(1, std::memory_order_seq_cst); }

    // The current layout when it still describes this list, else null (main thread): after an Invalidate the
    // layout is dropped first, and a layout read from another list address, count or province array never matches.
    Layout* Matching(const void* list, std::int32_t count, const void* provinces) noexcept {
        const std::uint64_t invalidations = invalidations_.load(std::memory_order_seq_cst);
        if (invalidations != invalidationsSeen_) {
            invalidationsSeen_ = invalidations;
            Drop();
            return nullptr;
        }
        Layout* layout = Current();
        if (layout == nullptr || layout->list != list || layout->count != count || layout->provinces != provinces)
            return nullptr;
        return layout;
    }

    // The bitset of a flag, built when missing: published first, then filled from has(pos), so a writer that adds
    // the flag after the publication sets its bit and one before it is seen by the scan. Positions whose province
    // id is <= 0 are always set (the game's flag test answers through its error path there; the walk leaves them
    // to the game's children).
    template <class Has>
    Bits* Ensure(Layout& layout, std::int16_t flag, Has&& has) {
        std::atomic<Bits*>& slot = layout.Slot(flag);
        if (Bits* bits = slot.load(std::memory_order_seq_cst)) return bits;
        auto* bits = new Bits(layout.pidAt.size());
        slot.store(bits, std::memory_order_seq_cst);
        for (std::size_t pos = 0; pos < layout.pidAt.size(); ++pos)
            if (layout.pidAt[pos] <= 0 || has(pos)) bits->Set(pos);
        ++builds_;
        return bits;
    }

    // A writer added `flag` to province `pid` (any thread).
    void Note(std::int32_t pid, std::int16_t flag) noexcept {
        Layout* layout = Current();
        if (layout == nullptr || pid <= 0 || static_cast<std::size_t>(pid) >= layout->posOf.size()) return;
        Bits* bits = layout->Slot(flag).load(std::memory_order_seq_cst);
        if (bits == nullptr) return;
        const std::int32_t pos = layout->posOf[static_cast<std::size_t>(pid)];
        if (pos >= 0) bits->Set(static_cast<std::size_t>(pos));
    }

    // Whether the province at pos holds the flag now; a set bit without the flag is cleared, then looked at again.
    template <class Has>
    static bool Heal(Bits& bits, std::size_t pos, Has&& has, std::uint64_t* healed) {
        if (has(pos)) return true;
        bits.Reset(pos);
        if (has(pos)) {  // added on another thread between the two looks: keep the bit
            bits.Set(pos);
            return true;
        }
        if (healed != nullptr) ++*healed;
        return false;
    }

    std::uint64_t builds_ = 0, rebuilds_ = 0, drops_ = 0;  // main thread

private:
    std::atomic<Layout*> current_{nullptr};
    std::atomic<std::uint64_t> invalidations_{0};
    std::uint64_t invalidationsSeen_ = 0;  // main thread
    std::vector<std::unique_ptr<Layout>> retired_;  // every layout ever made; see Layout
};

// The province flag test (0xC4DB60, has_province_flag) through a bitset: a clear bit means the province holds no
// such flag (the bits are a superset), so the test is false without a look at its vectors; a set bit leaves the
// answer to the game. When the game then answers false, Settle clears the bit, with a second look in case a writer on
// another thread added the flag meanwhile, so a flag that was cleared costs one more scan, not one per test.
enum class TestAnswer { kAbsent, kAsk };

inline TestAnswer Answer(const Bits& bits, std::size_t pos) noexcept {
    return bits.Test(pos) ? TestAnswer::kAsk : TestAnswer::kAbsent;
}

template <class Has>
void Settle(Bits& bits, std::size_t pos, Has&& has) {
    bits.Reset(pos);
    if (has(pos)) bits.Set(pos);
}

// What one walk did.
struct WalkCount {
    std::uint64_t positions = 0;  // positions of the list
    std::uint64_t visited = 0;    // positions handed to the game's per-province code
    std::uint64_t healed = 0;     // set bits found without the flag
    std::uint64_t missed = 0;     // (checked walks) positions with the flag but without a bit: a lost writer
};

// The walk through the index: visit(pos) for every set position in list order, the bitset read again after each
// visit; a position whose province id is > 0 and that lacks the flag is healed and not visited. visit returns false
// to stop (any_province found one).
template <class Has, class Visit>
void WalkIndexed(const Layout& layout, Bits& bits, Has&& has, Visit&& visit, WalkCount& count) {
    count.positions += layout.pidAt.size();
    for (std::size_t pos = bits.Next(0); pos < bits.positions(); pos = bits.Next(pos + 1)) {
        if (layout.pidAt[pos] > 0 && !Index::Heal(bits, pos, has, &count.healed)) continue;
        ++count.visited;
        if (!visit(pos)) return;
    }
}

// The checked walk ("verify", and the sampled check in "on"): every position, as the game goes, after asking
// whether the indexed walk would have skipped a province that holds the flag now.
template <class Has, class Visit>
void WalkChecked(const Layout& layout, Bits& bits, Has&& has, Visit&& visit, WalkCount& count) {
    count.positions += layout.pidAt.size();
    for (std::size_t pos = 0; pos < layout.pidAt.size(); ++pos) {
        if (layout.pidAt[pos] > 0 && !bits.Test(pos) && has(pos)) ++count.missed;
        ++count.visited;
        if (!visit(pos)) return;
    }
}

// The game's per-province code of the walks, written after 0x6367A0, 0xC1F860 and 0x63FBC0 over a game adapter G:
//   G::Element(pos) the list's entry, G::Visible(elem, any) the template test (+0x228 bit 3; any_province also
//   needs +0x229 bit 3 clear), G::Enter(elem) the scope's province and tag, G::Children() / G::Evaluate(i) the
//   limit (every) or the trigger's children (any) in order, G::Effects() / G::Execute(i) the body.
// Returns false when the walk stops (any_province: every child true).
template <class G>
bool VisitEvery(G& g, std::size_t pos) {
    auto elem = g.Element(pos);
    if (!g.Visible(elem, false)) return true;
    g.Enter(elem);
    const std::int32_t children = g.Children();
    for (std::int32_t i = 0; i < children; ++i)
        if (!g.Evaluate(i)) return true;
    const std::int32_t effects = g.Effects();  // counted once per province, as the game does
    for (std::int32_t i = 0; i < effects; ++i) g.Execute(i);
    return true;
}

template <class G>
bool VisitAny(G& g, std::size_t pos) {
    auto elem = g.Element(pos);
    if (!g.Visible(elem, true)) return true;
    g.Enter(elem);
    const std::int32_t children = g.Children();
    for (std::int32_t i = 0; i < children; ++i)
        if (!g.Evaluate(i)) return true;
    return false;
}

// random_province's list (0x63FBC0): the template test and the scope as every_province, the limit's children in
// order, and for a province where all are true G::Append(elem), the province id at the end of the game's list.
// The effect then picks from that list, so the list (its ids and their order) is all the walk leaves.
template <class G>
bool VisitList(G& g, std::size_t pos) {
    auto elem = g.Element(pos);
    if (!g.Visible(elem, false)) return true;
    g.Enter(elem);
    const std::int32_t children = g.Children();
    for (std::int32_t i = 0; i < children; ++i)
        if (!g.Evaluate(i)) return true;
    g.Append(elem);
    return true;
}

}  // namespace sb::pfi
