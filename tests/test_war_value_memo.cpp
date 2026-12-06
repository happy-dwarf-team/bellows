// war_value_memo: the memo's rules (war_value_memo_core.hpp). A memo answers only for a key equal to the one it was
// kept for, never while a writer runs (an odd counter), and a seqlock reader never sees a torn record. That the
// game's own function answers the same is the module's "verify" in the game.
#include "modules/war_value_memo_core.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

using sb::wvm::Key;
using sb::wvm::Record;
using sb::wvm::Slot;

Key Sample(std::int32_t salt) {
    Key k;
    k.owner = 0x0100'0005'0000'0000ull | static_cast<std::uint32_t>(salt);
    k.country = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(0x10000 + 16 * (salt & 0xFFFF)));
    k.date = 2'000'000 + salt;
    k.province = 4;
    k.generation = 2;
    k.tax = 3000 + salt;
    k.production = 2000;
    k.manpower = 1000;
    k.capital = 295;
    k.buildings = 2;
    k.greatProjects = 1;
    k.autonomy = 25000;
    k.autonomyLow = 0;
    k.autonomyHigh = 100000;
    k.colony = 0;
    k.fortLevel = 1000;
    k.full = 1;
    k.forts = 12;
    k.fortDivisor = 7;
    k.colonyFlag = 0x10;
    k.subject = 1;
    for (int i = 0; i < 5; ++i) k.defines[i] = 100 * (i + 1);
    return k;
}

void EveryFieldCounts() {
    const Key base = Sample(1);
    // Each byte of the key takes part in the comparison: a change anywhere makes another key.
    for (std::size_t i = 0; i < sizeof(Key); ++i) {
        Key other = base;
        reinterpret_cast<unsigned char*>(&other)[i] ^= 0x01;
        assert(!(other == base));
    }
    Key copy = base;
    assert(copy == base);
}

void WritersBlockTheMemo() {
    Slot slot;
    const Key k = Sample(2);
    Record r;
    assert(!sb::wvm::Load(slot, r));  // empty: nothing to use
    assert(sb::wvm::Remember(slot, k, k, 4321));
    assert(sb::wvm::Load(slot, r) && sb::wvm::CanUse(r, k) && r.answer == 4321);

    // Another day, another owner, another recalculation count, another generation: no answer.
    Key day = k;
    ++day.date;
    assert(!sb::wvm::CanUse(r, day));
    Key recalc = k;
    recalc.province += 2;
    assert(!sb::wvm::CanUse(r, recalc));
    Key reset = k;
    reset.generation += 2;
    assert(!sb::wvm::CanUse(r, reset));

    // A recalculation running (odd counter): neither used nor kept.
    Key running = k;
    running.province += 1;
    assert(!sb::wvm::Stable(running) && !sb::wvm::CanUse(r, running));
    Slot fresh;
    assert(!sb::wvm::Remember(fresh, running, running, 1));
    Key resetting = k;
    resetting.generation += 1;
    assert(!sb::wvm::Remember(fresh, resetting, resetting, 1));

    // An input moved while the game's function ran: its answer is not kept.
    Key moved = k;
    moved.autonomy += 1;
    assert(!sb::wvm::Remember(fresh, k, moved, 1));
    assert(!sb::wvm::Load(fresh, r));

    // A newer answer replaces the old one.
    assert(sb::wvm::Remember(slot, day, day, 99));
    assert(sb::wvm::Load(slot, r) && sb::wvm::CanUse(r, day) && !sb::wvm::CanUse(r, k) && r.answer == 99);
}

void WriterInProgressRefused() {
    Slot slot;
    slot.seq.store(1);  // another thread is writing
    Record r;
    assert(!sb::wvm::Load(slot, r));
    assert(!sb::wvm::Store(slot, Sample(3), 5));
    slot.seq.store(2);
    assert(sb::wvm::Store(slot, Sample(3), 5));
    assert(slot.seq.load() == 4);
}

// Writers store keys whose answer is a function of the key; readers check every record they accept is whole.
void NoTornRecords() {
    Slot slot;
    std::atomic<bool> stop{false};
    std::atomic<long long> accepted{0};
    const auto answer = [](const Key& k) { return k.tax * 7 + k.date; };
    std::vector<std::thread> threads;
    for (int w = 0; w < 3; ++w) {
        threads.emplace_back([&, w] {
            for (std::int32_t i = 0; !stop.load(std::memory_order_relaxed); ++i) {
                Key k = Sample(w * 1'000'000 + (i & 0xFFFF));
                sb::wvm::Store(slot, k, answer(k));
            }
        });
    }
    for (int r = 0; r < 3; ++r) {
        threads.emplace_back([&] {
            for (int i = 0; i < 300'000; ++i) {
                Record rec;
                if (!sb::wvm::Load(slot, rec)) continue;
                const Key expect = Sample(rec.key.tax - 3000);
                assert(rec.key == expect && rec.answer == answer(expect));
                accepted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (std::size_t i = 3; i < threads.size(); ++i) threads[i].join();
    stop = true;
    for (int i = 0; i < 3; ++i) threads[i].join();
    std::printf("war_value_memo: %lld whole records read under 3 writers\n", accepted.load());
    assert(accepted.load() > 0);
}

}  // namespace

int main() {
    EveryFieldCounts();
    WritersBlockTheMemo();
    WriterInProgressRefused();
    NoTornRecords();
    std::printf("war_value_memo: ok\n");
    return 0;
}
