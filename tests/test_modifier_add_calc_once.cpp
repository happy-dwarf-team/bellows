// modifier_add_calc_once: the guard that lets step 3 of the add effect's tail (the second province recalculation)
// be left out, and the check's digest of the province's modifier block. That the left-out recalculation would write
// the same block is the module's "verify" in the game.
#include "modules/modifier_add_calc_once_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace core = sb::add_calc_once;

thread_local core::Tracker t_tracker;

int g_provinceA = 0, g_provinceB = 0;
void* const A = &g_provinceA;
void* const B = &g_provinceB;

// Step 1 as the game runs it: the add, which ends with one recalculation of the province (none on an early exit),
// with optional extra recalculations inside it.
void Step1(core::Tracker& t, void* province, bool recalculates = true, void* extraProvince = nullptr,
           bool extraCountry = false) {
    const core::Mark before = core::BeforeAdd(t);
    if (extraCountry) core::CountryCalc(t);
    if (extraProvince != nullptr) core::ProvinceCalc(t, extraProvince);
    if (recalculates) core::ProvinceCalc(t, province);
    core::AfterAdd(t, province, before);
}

void TestGuard() {
    core::Tracker t;
    // The plain case: step 1, the faction step (no recalculation), step 3 skipped.
    Step1(t, A);
    assert(core::Claim(t, A));
    // The record is consumed: a second step 3 without a new step 1 runs.
    assert(!core::Claim(t, A));

    // Another province at step 3.
    Step1(t, A);
    assert(!core::Claim(t, B));
    assert(!core::Claim(t, A));  // consumed by the miss as well

    // A province recalculation between steps 1 and 3 (any province, the same one included).
    Step1(t, A);
    core::ProvinceCalc(t, B);
    assert(!core::Claim(t, A));
    Step1(t, A);
    core::ProvinceCalc(t, A);
    assert(!core::Claim(t, A));

    // A country recalculation between steps 1 and 3.
    Step1(t, A);
    core::CountryCalc(t);
    assert(!core::Claim(t, A));

    // Step 1 returned early: no recalculation of its own, no record.
    Step1(t, A, false);
    assert(!core::Claim(t, A));
    // ... and an earlier record does not survive it.
    Step1(t, A);
    Step1(t, A, false);
    assert(!core::Claim(t, A));

    // Step 1 recalculated twice, or another province only, or a country too: no record.
    Step1(t, A, true, B);
    assert(!core::Claim(t, A));
    Step1(t, A, false, B);
    assert(!core::Claim(t, A) && !core::Claim(t, B));
    Step1(t, A, true, nullptr, true);
    assert(!core::Claim(t, A));

    // A nested add inside step 2 (on another province) consumes nothing of the outer record but changes the counts,
    // so neither the nested nor the outer step 3 of A is left out wrongly.
    Step1(t, A);
    Step1(t, B);
    assert(core::Claim(t, B));
    assert(!core::Claim(t, A));

    // Step 3 runs the game's recalculation when it is not left out; that recalculation counts too.
    Step1(t, A);
    assert(!core::Claim(t, B));
    core::ProvinceCalc(t, B);
    Step1(t, B);
    assert(core::Claim(t, B));

    // A null province never matches.
    Step1(t, nullptr);
    assert(!core::Claim(t, nullptr));
}

void TestThreads() {
    // The record and the counts are this thread's: another thread's step 1 makes no record here, and another
    // thread's recalculations do not count here.
    Step1(t_tracker, A);
    std::thread other([] {
        assert(!core::Claim(t_tracker, A));
        Step1(t_tracker, B);
        core::ProvinceCalc(t_tracker, A);
        core::CountryCalc(t_tracker);
    });
    other.join();
    assert(core::Claim(t_tracker, A));
    assert(!core::Claim(t_tracker, B));
}

// --- Digest -------------------------------------------------------------------------------------------------------

struct Block {
    alignas(16) unsigned char bytes[core::kBlockBytes] = {};
    std::vector<std::vector<std::uint64_t>> elements;  // per modifier object
    std::vector<std::vector<std::uint64_t>> lists;
    std::vector<std::vector<std::uint64_t>> owned;  // two words per owned copy: its address, its control block

    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;
    Block()
        : elements(std::size(core::kModifierObjects)), lists(std::size(core::kModifierObjects)),
          owned(std::size(core::kModifierObjects)) {}

    template <class T>
    void Put(std::size_t offset, T v) {
        std::memcpy(bytes + offset, &v, sizeof(T));
    }
    // Points every modifier object at its own heap arrays (moved into fresh ones: new addresses, same contents).
    void Rehome() {
        for (std::size_t i = 0; i < std::size(core::kModifierObjects); ++i) {
            const std::size_t m = core::kModifierObjects[i];
            elements[i] = std::vector<std::uint64_t>(elements[i].begin(), elements[i].end());
            elements[i].reserve(elements[i].size() + 1);
            lists[i] = std::vector<std::uint64_t>(lists[i].begin(), lists[i].end());
            lists[i].reserve(lists[i].size() + 1);
            Put<const void*>(m + core::kElementData, elements[i].empty() ? nullptr : elements[i].data());
            Put<std::int32_t>(m + core::kElementCount, static_cast<std::int32_t>(elements[i].size()));
            Put<const void*>(m + core::kListBegin, lists[i].data());
            Put<const void*>(m + core::kListEnd, lists[i].data() + lists[i].size());
            owned[i] = std::vector<std::uint64_t>(owned[i].begin(), owned[i].end());
            owned[i].reserve(owned[i].size() + 2);
            Put<const void*>(m + core::kOwnedBegin, owned[i].data());
            Put<const void*>(m + core::kOwnedEnd, owned[i].data() + owned[i].size());
        }
    }
};

std::uint64_t Element(std::int32_t id, std::int32_t value) {
    return static_cast<std::uint32_t>(id) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(value)) << 32);
}

// Fills a block in place (its arrays are its own vectors, so a block is not copied).
void Fill(Block& b) {
    for (std::size_t i = 0; i < std::size(core::kModifierObjects); ++i) {
        for (std::size_t k = 0; k < i % 5; ++k) b.elements[i].push_back(Element(static_cast<int>(10 + k), static_cast<int>(1000 * i + k)));
        for (std::size_t k = 0; k < i % 3; ++k) b.lists[i].push_back(0x140000000ull + 0x100 * (i + k));
        b.Put<std::uint8_t>(core::kModifierObjects[i] + core::kFlag, static_cast<std::uint8_t>(i & 1));
    }
    b.Put<std::uint32_t>(0x0, 2);
    b.Put<std::uint64_t>(0x2440, 0x141234560ull);
    b.Put<std::uint8_t>(0x2450, 1);
    b.Put<std::int32_t>(0x2454, 2);
    b.Put<std::int32_t>(0x2458, 3);
    b.Put<std::int32_t>(0x245C, -5000);
    b.Put<std::int32_t>(0x2460, 7000);
    b.Rehome();
}

std::size_t Compare(Block& before, Block& after) {
    core::Digest a, b;
    a.Take(before.bytes);
    b.Take(after.bytes);
    return a.FirstDifference(b);
}

void TestDigest() {
    Block a;
    Fill(a);
    // The same values in other heap arrays, and changed padding: equal.
    Block b;
    Fill(b);
    b.Rehome();
    b.Put<std::uint8_t>(0x2451, 0xCC);
    b.Put<std::uint32_t>(0x2464, 0xDEADBEEF);
    b.Put<std::uint32_t>(0x4, 0x12345678);
    assert(Compare(a, b) == SIZE_MAX);
    {
        // A value of an element.
        Block c;
        Fill(c);
        c.elements[7][1] = Element(11, 1);
        assert(Compare(a, c) == core::kModifierObjects[7]);
    }
    {
        // One element more.
        Block c;
        Fill(c);
        c.elements[2].push_back(Element(99, 1));
        c.Rehome();
        assert(Compare(a, c) == core::kModifierObjects[2]);
    }
    {
        // The pointer list of the last object.
        Block c;
        Fill(c);
        c.lists.back().push_back(0x140009999ull);
        c.Rehome();
        assert(Compare(a, c) == core::kModifierObjects[std::size(core::kModifierObjects) - 1]);
    }
    {
        // The flag byte.
        Block c;
        Fill(c);
        c.Put<std::uint8_t>(core::kModifierObjects[0] + core::kFlag, 1);
        assert(Compare(a, c) == core::kModifierObjects[0]);
    }
    for (const core::Field& f : core::kFields) {
        Block c;
        Fill(c);
        c.bytes[f.offset] ^= 1;
        assert(Compare(a, c) == f.offset);
    }
    {
        // Copies the object owns (one per building, made afresh by each recalculation): the same places in the
        // owned list give equal digests whatever their addresses; a database modifier's address counts as is.
        Block c;
        Fill(c);
        Block d;
        Fill(d);
        for (Block* x : {&c, &d}) {
            const std::uint64_t base = x == &c ? 0x7000000ull : 0x9000000ull;
            x->owned[0] = {base, 0x1234, base + 0x200, 0x5678};
            x->lists[0] = {0x140000100ull, base + 0x200, base};
            x->Rehome();
        }
        assert(Compare(c, d) == SIZE_MAX);
        d.lists[0][0] = 0x140000108ull;
        assert(Compare(c, d) == core::kModifierObjects[0]);
        d.lists[0][0] = 0x140000100ull;
        std::swap(d.lists[0][1], d.lists[0][2]);  // the owned copies in another order
        assert(Compare(c, d) == core::kModifierObjects[0]);
        std::swap(d.lists[0][1], d.lists[0][2]);
        d.owned[0].resize(2);  // one owned copy fewer
        d.Rehome();
        assert(Compare(c, d) == core::kModifierObjects[0]);
    }
    {
        // A count that cannot be read: kept as a count and a marker, no read.
        Block c;
        Fill(c);
        c.Put<std::int32_t>(core::kModifierObjects[3] + core::kElementCount, -1);
        assert(Compare(a, c) == core::kModifierObjects[3]);
        Block d;
        Fill(d);
        d.Put<std::int32_t>(core::kModifierObjects[3] + core::kElementCount, -1);
        assert(Compare(c, d) == SIZE_MAX);
    }
}

}  // namespace

int main() {
    TestGuard();
    TestThreads();
    TestDigest();
    std::puts("modifier_add_calc_once: ok");
    return 0;
}
