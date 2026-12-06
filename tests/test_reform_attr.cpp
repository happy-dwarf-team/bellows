// reform_attr_filter: the id-set lookup of reform_attr_core.hpp against a model of the game's set (an MSVC
// unordered_set<int>: one list, a bucket's nodes adjacent, a bucket vector of first/last pointers), the FNV-1a hash
// against fixed values, and the module's decision (sb::ra::Answer) against a model of the loop of 0x7A6020.
#include "../src/modules/reform_attr_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <vector>

namespace {

struct Node {
    Node* next;
    Node* prev;
    std::int32_t id;  // at +0x10
};
static_assert(offsetof(Node, id) == 0x10);

// One object with set A at the declared offsets (set B empty), built from `ids`.
struct Object {
    std::vector<unsigned char> bytes = std::vector<unsigned char>(0x600, 0);
    Node head{};
    std::vector<Node> nodes;
    std::vector<Node*> buckets;

    Object(const std::set<std::int32_t>& ids, std::uint64_t mask, Node* headB, std::vector<Node*>* bucketsB) {
        const sb::ra::Layout l;
        std::map<std::uint64_t, std::vector<std::int32_t>> byBucket;
        for (std::int32_t id : ids) byBucket[sb::ra::Hash(id) & mask].push_back(id);
        nodes.resize(ids.size());
        buckets.assign(2 * (mask + 1), &head);
        std::size_t k = 0;
        Node* last = &head;
        for (auto& [b, list] : byBucket) {
            for (std::size_t j = 0; j < list.size(); ++j) {
                Node& n = nodes[k++];
                n.id = list[j];
                n.prev = last;
                last->next = &n;
                last = &n;
                if (j == 0) buckets[2 * b] = &n;
                buckets[2 * b + 1] = &n;
            }
        }
        last->next = &head;
        head.prev = last;
        Put(l.a.head, &head);
        Put(l.a.mask, mask);
        Put(l.a.buckets, buckets.data());
        Put(l.b.head, headB);
        Put(l.b.mask, std::uint64_t{0});
        Put(l.b.buckets, bucketsB->data());
    }
    template <class T> void Put(std::size_t at, T v) { std::memcpy(bytes.data() + at, &v, sizeof(T)); }
};

// --- The decision (sb::ra::Answer) against a model of the loop of 0x7A6020 -----------------------------------------

// Trigger kinds of the model: their Evaluate "addresses" are tokens that are only compared.
constexpr std::uintptr_t kDlc = 0x1001, kFlag = 0x1002, kRule = 0x1003, kAnd = 0x2001, kOr = 0x2002, kNot = 0x2003,
                         kUnknown = 0x3001;

struct VTable {
    std::uintptr_t slot[8];  // Evaluate at slot 6 (+0x30)
};

// A trigger as the game lays it out (vtable, children at +0x08, count at +0x14), plus the model's own fields.
struct Trigger {
    const VTable* vtable;
    const Trigger* const* children = nullptr;
    std::int32_t pad = 0;
    std::int32_t count = 0;
    std::uintptr_t kind = 0;
    bool value = false;  // a leaf's (or an unknown kind's) result in the model game
    std::vector<const Trigger*> kids;
};
static_assert(offsetof(Trigger, children) == 0x08 && offsetof(Trigger, count) == 0x14);

struct EntryModel {
    std::set<std::int32_t> ids;
    std::vector<const Trigger*> triggers;
};

struct ReformModel {
    std::set<std::int32_t> ids;
    std::vector<EntryModel> entries;
};

class World {
public:
    World() {
        emptyHead_.next = emptyHead_.prev = &emptyHead_;
        emptyBuckets_.assign(2, &emptyHead_);
        for (std::uintptr_t k : {kDlc, kFlag, kRule, kAnd, kOr, kNot, kUnknown}) {
            VTable v{};
            for (auto& s : v.slot) s = 0xDEAD;
            v.slot[6] = k;
            vtables_[k] = v;
        }
    }
    sb::ra::Kinds Kinds() const {
        sb::ra::Kinds k;
        k.leaf[0] = kDlc, k.leaf[1] = kFlag, k.leaf[2] = kRule;
        k.container[0] = kAnd, k.container[1] = kOr, k.container[2] = kNot;
        return k;
    }
    const Trigger* Leaf(std::uintptr_t kind, bool value) {
        Trigger& t = triggers_.emplace_back(Trigger{&vtables_.at(kind)});
        t.kind = kind;
        t.value = value;
        return &t;
    }
    const Trigger* Container(std::uintptr_t kind, std::vector<const Trigger*> kids) {
        Trigger& t = triggers_.emplace_back(Trigger{&vtables_.at(kind)});
        t.kind = kind;
        t.kids = std::move(kids);
        t.children = t.kids.data();
        t.count = static_cast<std::int32_t>(t.kids.size());
        return &t;
    }
    // The reform in the game's layout.
    const unsigned char* Build(const ReformModel& m) {
        const sb::ra::Layout l;
        auto& entryPtrs = pointerLists_.emplace_back();
        for (const EntryModel& e : m.entries) {
            Object& o = objects_.emplace_back(e.ids, 7, &emptyHead_, &emptyBuckets_);
            auto& list = triggerLists_.emplace_back(e.triggers);
            o.Put(l.triggers, list.data());
            o.Put(l.triggerCount, static_cast<std::int32_t>(list.size()));
            entryPtrs.push_back(o.bytes.data());
        }
        Object& r = objects_.emplace_back(m.ids, 3, &emptyHead_, &emptyBuckets_);
        r.Put(l.entries, entryPtrs.data());
        r.Put(l.entryCount, static_cast<std::int32_t>(entryPtrs.size()));
        return r.bytes.data();
    }

private:
    Node emptyHead_{};
    std::vector<Node*> emptyBuckets_;
    std::map<std::uintptr_t, VTable> vtables_;
    std::deque<Trigger> triggers_;
    std::deque<Object> objects_;
    std::deque<std::vector<const Trigger*>> triggerLists_;
    std::deque<std::vector<const unsigned char*>> pointerLists_;
};

// The game's evaluation in the model; any rule works, the claim must hold whatever the triggers say.
bool Evaluate(const Trigger* t) {
    switch (t->kind) {
        case kAnd: return std::all_of(t->kids.begin(), t->kids.end(), Evaluate);
        case kOr: return std::any_of(t->kids.begin(), t->kids.end(), Evaluate);
        case kNot: return std::none_of(t->kids.begin(), t->kids.end(), Evaluate);
        default: return t->value;
    }
}

// The loop of 0x7A6020: an entry answers true when all its triggers pass and its sets hold the id; then the reform.
bool Game(const ReformModel& m, std::int32_t id) {
    for (const EntryModel& e : m.entries)
        if (std::all_of(e.triggers.begin(), e.triggers.end(), Evaluate) && e.ids.contains(id)) return true;
    return m.ids.contains(id);
}

bool ModelReadOnly(const Trigger* t, int depth) {
    if (t->kind == kDlc || t->kind == kFlag || t->kind == kRule) return true;
    if (t->kind == kUnknown) return false;
    if (depth >= sb::ra::kMaxDepth) return false;
    return std::all_of(t->kids.begin(), t->kids.end(), [&](const Trigger* c) { return ModelReadOnly(c, depth + 1); });
}

int Decide(const World& w, const unsigned char* reform, std::int32_t id, sb::ra::Why& why,
           std::vector<std::uintptr_t>* others = nullptr) {
    const sb::ra::Layout l;
    return sb::ra::Answer(reform, l, w.Kinds(), id, why, [&](std::uintptr_t e) {
        if (others != nullptr) others->push_back(e);
    });
}

void TestDecision() {
    World w;
    sb::ra::Why why;
    const auto dlcFalse = w.Leaf(kDlc, false);
    const auto dlcTrue = w.Leaf(kDlc, true);

    // An entry with the id whose triggers fail: the game's function answers (the module cannot know they fail).
    ReformModel failing{{}, {EntryModel{{5}, {dlcFalse}}}};
    const unsigned char* failingR = w.Build(failing);
    assert(!Game(failing, 5));
    assert(Decide(w, failingR, 5, why) == -1 && why == sb::ra::Why::EntryHasId);
    // The same entry whose triggers pass: the game says true, the module still leaves it to the game.
    ReformModel passing{{}, {EntryModel{{5}, {dlcTrue}}}};
    const unsigned char* passingR = w.Build(passing);
    assert(Game(passing, 5));
    assert(Decide(w, passingR, 5, why) == -1 && why == sb::ra::Why::EntryHasId);

    // An unknown kind nested under NOT under OR: the game's function, and the kind is reported.
    const auto nested = w.Container(kOr, {w.Leaf(kFlag, true), w.Container(kNot, {w.Leaf(kUnknown, false)})});
    std::vector<std::uintptr_t> others;
    ReformModel unknown{{7}, {EntryModel{{1}, {nested}}}};
    const unsigned char* unknownR = w.Build(unknown);
    assert(Decide(w, unknownR, 7, why, &others) == -1 && why == sb::ra::Why::OtherTrigger);
    assert(others.size() == 1 && others[0] == kUnknown);
    // A known tree of every kind: answered from the reform's sets.
    const auto known = w.Container(kAnd, {w.Container(kOr, {w.Leaf(kFlag, false), w.Leaf(kRule, true)}), w.Container(kNot, {dlcFalse})});
    ReformModel allKnown{{7}, {EntryModel{{1}, {known}}}};
    const unsigned char* allKnownR = w.Build(allKnown);
    assert(Decide(w, allKnownR, 7, why) == 1 && why == sb::ra::Why::Answered && Game(allKnown, 7));
    assert(Decide(w, allKnownR, 8, why) == 0 && !Game(allKnown, 8));

    // The depth limit: containers at depths 0..7 are walked, a container at depth 8 is not.
    const auto chain = [&](int containers) {
        const Trigger* t = w.Leaf(kDlc, true);
        for (int i = 0; i < containers; ++i) t = w.Container(i % 2 == 0 ? kNot : kAnd, {t});
        return t;
    };
    ReformModel deep8{{3}, {EntryModel{{}, {chain(sb::ra::kMaxDepth)}}}};
    const unsigned char* deep8R = w.Build(deep8);
    assert(Decide(w, deep8R, 3, why) == 1 && why == sb::ra::Why::Answered);
    ReformModel deep9{{3}, {EntryModel{{}, {chain(sb::ra::kMaxDepth + 1)}}}};
    const unsigned char* deep9R = w.Build(deep9);
    others.clear();
    assert(Decide(w, deep9R, 3, why, &others) == -1 && why == sb::ra::Why::OtherTrigger && others.empty());

    // An empty trigger list: such an entry passes in the game, so it matters only when it holds the id.
    ReformModel emptyNoId{{4}, {EntryModel{{9}, {}}}};
    const unsigned char* emptyNoIdR = w.Build(emptyNoId);
    assert(Decide(w, emptyNoIdR, 4, why) == 1 && Game(emptyNoId, 4));
    assert(Decide(w, emptyNoIdR, 2, why) == 0 && !Game(emptyNoId, 2));
    assert(Decide(w, emptyNoIdR, 9, why) == -1 && why == sb::ra::Why::EntryHasId && Game(emptyNoId, 9));

    // Several entries, only a later one holds the id.
    ReformModel later{{}, {EntryModel{{1}, {dlcTrue}}, EntryModel{{2}, {dlcFalse}}, EntryModel{{6}, {dlcTrue}}}};
    const unsigned char* laterR = w.Build(later);
    assert(Decide(w, laterR, 6, why) == -1 && why == sb::ra::Why::EntryHasId && Game(later, 6));
    assert(Decide(w, laterR, 3, why) == 0 && !Game(later, 3));

    // Random reforms: whenever the module answers, the answer is the game's, whatever the triggers say; and it
    // leaves a call to the game exactly when an entry holds the id or a trigger is not a kind that only reads.
    std::mt19937 rng(11);
    std::function<const Trigger*(int)> tree = [&](int depth) -> const Trigger* {
        const unsigned roll = rng() % 100;
        if (roll < 3) return w.Leaf(kUnknown, rng() % 2 == 0);
        if (depth >= 10 || roll < 60) return w.Leaf(roll % 3 == 0 ? kDlc : roll % 3 == 1 ? kFlag : kRule, rng() % 2 == 0);
        std::vector<const Trigger*> kids(rng() % 4);
        for (auto& k : kids) k = tree(depth + 1);
        return w.Container(roll % 3 == 0 ? kAnd : roll % 3 == 1 ? kOr : kNot, kids);
    };
    long long answered = 0, total = 0;
    for (int round = 0; round < 3000; ++round) {
        ReformModel m;
        for (int i = static_cast<int>(rng() % 4); i > 0; --i) m.ids.insert(static_cast<std::int32_t>(rng() % 12));
        m.entries.resize(rng() % 5);
        for (EntryModel& e : m.entries) {
            for (int i = static_cast<int>(rng() % 3); i > 0; --i) e.ids.insert(static_cast<std::int32_t>(rng() % 12));
            e.triggers.resize(rng() % 4);
            for (auto& t : e.triggers) t = tree(0);
        }
        const unsigned char* built = w.Build(m);
        for (std::int32_t id = 0; id < 12; ++id) {
            const int answer = Decide(w, built, id, why);
            bool entryHasId = false, readOnly = true;
            for (const EntryModel& e : m.entries) {
                entryHasId = entryHasId || e.ids.contains(id);
                for (const Trigger* t : e.triggers) readOnly = readOnly && ModelReadOnly(t, 0);
            }
            assert((answer < 0) == (entryHasId || !readOnly));
            if (answer >= 0) {
                assert((answer == 1) == Game(m, id));
                ++answered;
            }
            ++total;
        }
    }
    assert(answered > total / 10 && answered < total);
    std::printf("reform_attr decision ok (%lld of %lld calls answered)\n", answered, total);
}

}  // namespace

int main() {
    // FNV-1a 64 over the four little-endian bytes of the id, against fixed values.
    assert(sb::ra::Hash(1) == 0xAD2ACA7747985764ull);
    assert(sb::ra::Hash(0x3039) == 0x37ED1A34E46A5D8Cull);
    TestDecision();

    Node emptyHead{};
    emptyHead.next = emptyHead.prev = &emptyHead;
    std::vector<Node*> emptyBuckets(2, &emptyHead);
    std::mt19937 rng(7);
    long long checks = 0;
    for (int round = 0; round < 400; ++round) {
        const std::uint64_t mask = (1ull << (rng() % 7)) - 1;
        std::set<std::int32_t> ids;
        const int n = static_cast<int>(rng() % 40);
        while (static_cast<int>(ids.size()) < n) ids.insert(static_cast<std::int32_t>(rng() % 600) - 50);
        Object o(ids, mask, &emptyHead, &emptyBuckets);
        const sb::ra::Layout l;
        for (std::int32_t id = -60; id < 560; ++id) {
            const bool want = ids.contains(id);
            assert(sb::ra::Contains(o.bytes.data(), l.a, id) == want);
            assert(!sb::ra::Contains(o.bytes.data(), l.b, id));
            assert(sb::ra::InEither(o.bytes.data(), l, id) == want);
            ++checks;
        }
    }
    std::printf("reform_attr ok (%lld lookups)\n", checks);
}
