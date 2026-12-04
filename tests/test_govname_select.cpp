// govname_select: on generated government name entries (tests of the whitelisted classes, AND and OR blocks, other
// triggers, entries whose slot +0x40 answers false) the module's pick equals the game's walk for every country, each
// distinct test is evaluated at most once per call, equal tests merge in the index, and anything that is not a pure
// test (an OR with another trigger in it, a test object with children, a class off the whitelist) is no guard.
#include "../src/modules/govname_select_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <random>
#include <vector>

using namespace sb::govname_select;

namespace {

// The country the scope points at: a tag, a government, flags.
struct Country {
    int tag = 0;
    int government = 0;
    std::uint32_t flags = 0;  // bit i: flag i set
};

int g_evaluations = 0;
std::map<const void*, int>* g_perObject = nullptr;  // evaluations per test object within a call

// A trigger with the game's shape: vtable at +0, children at +0x8 (count +0x14), parameters from +0x68.
struct alignas(16) FakeTrigger {
    unsigned char bytes[0x100] = {};
    std::vector<const void*> children;
    void SetVtable(const void* const* vtable) { std::memcpy(bytes, &vtable, sizeof(vtable)); }
    void SetParam(int value) { std::memcpy(bytes + kOwnBegin, &value, sizeof(value)); }
    int Param() const {
        int v;
        std::memcpy(&v, bytes + kOwnBegin, sizeof(v));
        return v;
    }
    void SetChildren() {
        const void* const* data = children.data();
        const auto count = static_cast<std::int32_t>(children.size());
        std::memcpy(bytes + kChildren, &data, sizeof(data));
        std::memcpy(bytes + kChildCount, &count, sizeof(count));
    }
};

const Country& Of(void* scope) { return *static_cast<const Country*>(scope); }
const FakeTrigger& T(const void* self) { return *static_cast<const FakeTrigger*>(self); }

void Note(const void* self) {
    ++g_evaluations;
    if (g_perObject != nullptr) ++(*g_perObject)[self];
}

bool EvalTag(const void* self, void* scope) { Note(self); return Of(scope).tag == T(self).Param(); }
bool EvalGovernment(const void* self, void* scope) { Note(self); return Of(scope).government == T(self).Param(); }
bool EvalFlag(const void* self, void* scope) { Note(self); return (Of(scope).flags >> T(self).Param()) & 1u; }
// Not on the whitelist: "tag greater than"; the module must leave it to the game's walk.
bool EvalOther(const void* self, void* scope) { Note(self); return Of(scope).tag > T(self).Param(); }
bool EvalAnd(const void* self, void* scope) {
    for (const void* c : T(self).children)
        if (!Evaluate(c, scope)) return false;
    return true;
}
bool EvalOr(const void* self, void* scope) {
    for (const void* c : T(self).children)
        if (Evaluate(c, scope)) return true;
    return false;
}
bool EvalNot(const void* self, void* scope) {
    for (const void* c : T(self).children)
        if (Evaluate(c, scope)) return false;
    return true;
}
bool ValidTrue(const void*) { return true; }
bool ValidFalse(const void*) { return false; }

constexpr std::size_t kSlots = 16;
struct Vtable {
    const void* slots[kSlots] = {};
    Vtable(EvaluateFn evaluate, ValidFn valid = nullptr) {
        slots[kEvaluateSlot / sizeof(void*)] = reinterpret_cast<const void*>(evaluate);
        slots[kValidSlot / sizeof(void*)] = reinterpret_cast<const void*>(valid);
    }
};
static_assert(kEvaluateSlot / sizeof(void*) == 6 && kValidSlot / sizeof(void*) == 8);

const Vtable kTag(EvalTag), kGovernment(EvalGovernment), kFlag(EvalFlag), kOther(EvalOther), kAnd(EvalAnd),
    kOr(EvalOr), kNot(EvalNot);
const Vtable kEntryValid(nullptr, ValidTrue), kEntryInvalid(nullptr, ValidFalse);

struct alignas(16) FakeEntry {
    unsigned char bytes[0x100] = {};
    std::vector<const void*> triggers;
    void Set(const Vtable& vtable) {
        const void* const* v = vtable.slots;
        std::memcpy(bytes, &v, sizeof(v));
        const void* const* data = triggers.data();
        const auto count = static_cast<std::int32_t>(triggers.size());
        std::memcpy(bytes + kEntryTriggers, &data, sizeof(data));
        std::memcpy(bytes + kEntryCount, &count, sizeof(count));
    }
};

struct World {
    std::deque<FakeTrigger> triggers;  // stable addresses
    std::deque<FakeEntry> entries;
    std::vector<const void*> table;    // the entry vector

    FakeTrigger* Make(const Vtable& vtable, int param) {
        FakeTrigger& t = triggers.emplace_back();
        t.SetVtable(vtable.slots);
        t.SetParam(param);
        // Bytes outside the key (the ranking counter at +0x58) differ between equal tests.
        const auto noise = static_cast<std::uint64_t>(triggers.size());
        std::memcpy(t.bytes + 0x58, &noise, sizeof(noise));
        return &t;
    }
    FakeTrigger* Block(const Vtable& vtable, std::vector<const void*> children) {
        FakeTrigger* t = Make(vtable, 0);
        t->children = std::move(children);
        t->SetChildren();
        return t;
    }
};

std::vector<LeafKind> Kinds() {
    return {{kTag.slots, 0x88, 0}, {kGovernment.slots, 0x98, 1}, {kFlag.slots, 0x90, 4}};
}

// One random trigger: mostly whitelisted tests (few distinct parameters, so tests repeat), some blocks, some others.
const void* RandomTrigger(World& w, std::mt19937& rng, int depth) {
    const int pick = static_cast<int>(rng() % 100);
    if (depth < 2 && pick < 15) {
        std::vector<const void*> children;
        const int n = 1 + static_cast<int>(rng() % 3);
        for (int i = 0; i < n; ++i) children.push_back(RandomTrigger(w, rng, depth + 1));
        const Vtable& v = pick < 6 ? kAnd : pick < 12 ? kOr : kNot;
        return w.Block(v, children);
    }
    if (pick < 45) return w.Make(kTag, static_cast<int>(rng() % 12));
    if (pick < 65) return w.Make(kGovernment, static_cast<int>(rng() % 4));
    if (pick < 88) return w.Make(kFlag, static_cast<int>(rng() % 6));
    return w.Make(kOther, static_cast<int>(rng() % 12));
}

void RandomWorld(World& w, std::mt19937& rng, int entries) {
    for (int e = 0; e < entries; ++e) {
        FakeEntry& entry = w.entries.emplace_back();
        const int n = rng() % 50 == 0 ? 0 : 1 + static_cast<int>(rng() % 4);  // an empty trigger holds
        for (int i = 0; i < n; ++i) entry.triggers.push_back(RandomTrigger(w, rng, 0));
        entry.Set(rng() % 20 == 0 ? kEntryInvalid : kEntryValid);
        w.table.push_back(entry.bytes);
    }
}

void TestRandomWorlds() {
    std::mt19937 rng(20261203);
    std::uint64_t gameEvaluations = 0, moduleEvaluations = 0, calls = 0, picked = 0;
    for (int world = 0; world < 60; ++world) {
        World w;
        RandomWorld(w, rng, 20 + static_cast<int>(rng() % 400));
        const std::vector<LeafKind> kinds = Kinds();
        Builder builder(kinds, kAnd.slots, kOr.slots);
        const Index index = builder.Build(w.table.data(), w.table.data() + w.table.size());
        assert(index.entries.size() == w.table.size());
        assert(index.tests.size() <= index.testObjects);
        Answers answers;
        for (int c = 0; c < 200; ++c) {
            Country country{static_cast<int>(rng() % 13), static_cast<int>(rng() % 4),
                            static_cast<std::uint32_t>(rng() & 0x3F)};
            g_evaluations = 0;
            const void* game = SelectAsGame(w.table.data(), w.table.data() + w.table.size(), &country);
            gameEvaluations += g_evaluations;
            std::map<const void*, int> perObject;
            g_perObject = &perObject;
            g_evaluations = 0;
            Counts counts;
            const void* mine = Select(index, answers, &country, counts);
            g_perObject = nullptr;
            moduleEvaluations += g_evaluations;
            assert(mine == game);
            ++calls;
            if (mine != nullptr) ++picked;
            // Each representative test runs at most once per call through the guards.
            assert(counts.testsRun <= index.tests.size());
        }
    }
    assert(picked > 0 && picked < calls);  // both outcomes covered
    std::printf("random worlds: %llu calls, %llu picked; test evaluations game %llu, module %llu\n",
                static_cast<unsigned long long>(calls), static_cast<unsigned long long>(picked),
                static_cast<unsigned long long>(gameEvaluations), static_cast<unsigned long long>(moduleEvaluations));
    assert(moduleEvaluations < gameEvaluations);
}

// The M&T shape: hundreds of entries `AND = { OR = { modifier title_k, flag title_k } } tag = X ...`, one per tag.
void TestTitleShape() {
    World w;
    for (int tag = 0; tag < 300; ++tag)
        for (int title = 1; title <= 6; ++title) {
            FakeEntry& entry = w.entries.emplace_back();
            entry.triggers.push_back(w.Block(kAnd, {w.Block(kOr, {w.Make(kFlag, title), w.Make(kFlag, 10 + title)})}));
            entry.triggers.push_back(w.Make(kTag, tag));
            entry.triggers.push_back(w.Make(kGovernment, 1));
            entry.Set(kEntryValid);
            w.table.push_back(entry.bytes);
        }
    const std::vector<LeafKind> kinds = Kinds();
    Builder builder(kinds, kAnd.slots, kOr.slots);
    const Index index = builder.Build(w.table.data(), w.table.data() + w.table.size());
    assert(index.guardedEntries == 1800);
    assert(index.testObjects == 1800 * 4);
    assert(index.tests.size() == 300 + 1 + 12);  // equal tests merged
    // The guards of each entry are sorted: the tag test first.
    for (const Entry& e : index.entries) {
        assert(e.guardEnd - e.guardBegin == 3);
        assert(index.guards[e.guardBegin].rank == 0 && index.guards[e.guardBegin].count == 1);
        assert(index.guards[e.guardEnd - 1].count == 2);
    }
    Answers answers;
    Country country{150, 1, 1u << 13};  // title 3 through its second test
    g_evaluations = 0;
    const void* game = SelectAsGame(w.table.data(), w.table.data() + w.table.size(), &country);
    const int gameCount = g_evaluations;
    g_evaluations = 0;
    Counts counts;
    const void* mine = Select(index, answers, &country, counts);
    assert(mine == game && game == w.table[150 * 6 + 2]);
    std::printf("title shape: game %d test evaluations, module %d (skipped %llu, walked %llu)\n", gameCount,
                g_evaluations, static_cast<unsigned long long>(counts.skipped),
                static_cast<unsigned long long>(counts.walked));
    assert(g_evaluations * 8 < gameCount);
}

// What is not a guard.
void TestNotGuards() {
    World w;
    FakeEntry& a = w.entries.emplace_back();
    a.triggers.push_back(w.Block(kOr, {w.Make(kTag, 1), w.Make(kOther, 0)}));  // OR with a non-test
    a.triggers.push_back(w.Block(kNot, {w.Make(kTag, 1)}));                      // NOT
    a.triggers.push_back(w.Make(kOther, 3));                                      // off the whitelist
    FakeTrigger* withChildren = w.Make(kTag, 2);
    withChildren->children = {w.Make(kTag, 2)};
    withChildren->SetChildren();
    a.triggers.push_back(withChildren);                                           // a "test" with children
    a.triggers.push_back(w.Block(kOr, {}));                                       // an empty OR
    a.Set(kEntryValid);
    w.table.push_back(a.bytes);
    const std::vector<LeafKind> kinds = Kinds();
    Builder builder(kinds, kAnd.slots, kOr.slots);
    const Index index = builder.Build(w.table.data(), w.table.data() + w.table.size());
    assert(index.guardedEntries == 0 && index.guards.empty());
}

// The stamps of a call: answers do not leak into the next call, also when the counter wraps.
void TestStamps() {
    World w;
    FakeEntry& a = w.entries.emplace_back();
    a.triggers.push_back(w.Make(kTag, 5));
    a.Set(kEntryValid);
    w.table.push_back(a.bytes);
    const std::vector<LeafKind> kinds = Kinds();
    Builder builder(kinds, kAnd.slots, kOr.slots);
    const Index index = builder.Build(w.table.data(), w.table.data() + w.table.size());
    Answers answers;
    Counts counts;
    Country five{5, 0, 0}, six{6, 0, 0};
    assert(Select(index, answers, &five, counts) == w.table[0]);
    assert(Select(index, answers, &six, counts) == nullptr);
    answers.call = 0xFFFFFFFFu;  // the next call wraps
    assert(Select(index, answers, &five, counts) == w.table[0]);
    assert(answers.call == 1);
    assert(Select(index, answers, &six, counts) == nullptr);
}

}  // namespace

int main() {
    TestRandomWorlds();
    TestTitleShape();
    TestNotGuards();
    TestStamps();
    std::puts("govname_select: ok");
    return 0;
}
