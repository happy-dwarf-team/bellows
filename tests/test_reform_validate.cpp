// reform_validate: the mark is used only by the call 0x7B2940 marked, once; the check's block walk calls the
// triggers in order through slot +0x30 with the scope it is given and stops at the first false, as the game's walks.
#include "../src/modules/reform_validate_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace sb::reform_validate;

namespace {

// A trigger with the game's shape: a vtable pointer first, the evaluation in slot +0x30.
std::vector<int>* g_order = nullptr;
void* g_expectedScope = nullptr;

struct FakeTrigger {
    const void* const* vtable;
    int id;
    bool answer;
};

bool Evaluate(void* self, void* scope) {
    auto* t = static_cast<FakeTrigger*>(self);
    assert(scope == g_expectedScope);
    g_order->push_back(t->id);
    return t->answer;
}

const void* const kVtable[kEvaluateSlot / sizeof(void*) + 1] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                                                reinterpret_cast<const void*>(&Evaluate)};
static_assert(kEvaluateSlot / sizeof(void*) == 6);

// A reform with the blocks at the game's offsets.
struct FakeReform {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(0x300, 0);
    std::vector<void*> potential, valid;
    void Set() {
        void* p = potential.data();
        void* v = valid.data();
        const std::int32_t pc = static_cast<std::int32_t>(potential.size());
        const std::int32_t vc = static_cast<std::int32_t>(valid.size());
        std::memcpy(bytes.data() + kPotential, &p, sizeof(p));
        std::memcpy(bytes.data() + kPotentialCount, &pc, sizeof(pc));
        std::memcpy(bytes.data() + kValid, &v, sizeof(v));
        std::memcpy(bytes.data() + kValidCount, &vc, sizeof(vc));
    }
    const void* get() const { return bytes.data(); }
};

void Marks() {
    Tracker t;
    int a = 0, b = 0;
    assert(!Claim(t, &a));  // no mark: another caller of 0x7A5AE0, the game's walk
    Mark(t, &a);
    assert(!Claim(t, &b));  // a mark for another reform is not this call's, and it is consumed
    assert(!Claim(t, &a));
    Mark(t, &a);
    assert(Claim(t, &a));   // the marked call leaves the walk out
    assert(!Claim(t, &a));  // once
    Mark(t, &a);
    Mark(t, &b);            // the walk marks the next reform: only the last mark counts
    assert(!Claim(t, &a));
}

void Walks() {
    std::vector<int> order;
    g_order = &order;
    int scope = 0;
    g_expectedScope = &scope;
    FakeTrigger t1{kVtable, 1, true}, t2{kVtable, 2, false}, t3{kVtable, 3, true}, t4{kVtable, 4, true};
    FakeReform r;
    r.potential = {&t1, &t3, &t4};
    r.valid = {&t1, &t2, &t3};
    r.Set();
    assert(EvaluateBlock(r.get(), kPotential, kPotentialCount, &scope));
    assert((order == std::vector<int>{1, 3, 4}));  // every trigger, in order
    order.clear();
    assert(!EvaluateBlock(r.get(), kValid, kValidCount, &scope));
    assert((order == std::vector<int>{1, 2}));  // stops at the first false, as the game's AND
    order.clear();
    r.potential.clear();  // an empty block holds
    r.Set();
    assert(EvaluateBlock(r.get(), kPotential, kPotentialCount, &scope) && order.empty());
}

}  // namespace

int main() {
    Marks();
    Walks();
    std::printf("reform_validate: the marked call only, once; block walks in the game's order\n");
    return 0;
}
