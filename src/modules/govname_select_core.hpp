// govname_select: which government name entries a country can skip without evaluating their trigger, and the walk
// that picks the first entry whose trigger holds, in the game's order. No game code here; govname_select.cpp wires it
// to 0x3165D0.
//
// 0x316430 (a country's government name) walks the government name entries in the order the game loaded them and
// takes the first one whose `trigger` holds: for each entry it calls the entry's slot +0x40 (a constant true for
// these entries), then evaluates the entry's triggers (pointer array at +0xE0, count at +0xEC) as an AND through
// each trigger's slot +0x30 with one scope it built for the country, stopping at the first false. On M&T 3.0 that is
// 1,370 entries per country and month, and most fail.
//
// Most entries carry a cheap test of the country among their top-level triggers (`tag = X`, `government = Y`,
// `primary_culture = Z`, a culture group, a religion, a reform, a country flag or modifier), and the same tests come
// back across entries (331 entries test one of six `title_N` flag/modifier pairs). The module builds an index once:
// for each entry, its guards, which are the top-level triggers (and those of top-level AND blocks) of a whitelisted
// test class, or an OR block made only of such tests. Two test objects of the same class whose parameter bytes are
// equal are one test: the index keeps one of them, its representative. During one call, each test the walk needs is
// evaluated once, with the game's own evaluation of the representative on the call's scope, and its answer is reused
// for every entry that has an equal test. An entry with a guard that answers false is skipped; for every other entry
// the module calls slot +0x40 and evaluates the entry's whole trigger list with the game's own calls, in order. The
// first entry that holds is the answer, as in the game.
//
// Why that gives the game's answer: an entry's trigger list is an AND, so a false guard makes the entry fail in the
// game too. Two equal test objects evaluated on the same scope within one call give the same answer if evaluating a
// test changes nothing a test reads: the tests on the whitelist read the country, the game's databases and their own
// fields. The same trigger blocks run from the interface and from AI worker threads, so a test that wrote game state
// would already race in the game; that is the hypothesis, and the check counts any entry the module would pick
// differently. What the module does change: tests the game would not have reached are evaluated (once per call), and
// tests the game would have evaluated again are not; a test that writes an error.log line would write it a different
// number of times. The whitelisted tests log only when the scope is not a country, and this scope always is.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace sb::govname_select {

constexpr std::uintptr_t kEntryTriggers = 0xE0;  // the entry's triggers: pointer to the trigger pointers
constexpr std::uintptr_t kEntryCount = 0xEC;     // int32
constexpr std::uintptr_t kChildren = 0x8;        // a trigger's children: pointer to the trigger pointers
constexpr std::uintptr_t kChildCount = 0x14;     // int32
constexpr std::uintptr_t kEvaluateSlot = 0x30;   // a trigger's evaluation: bool (trigger*, scope*)
constexpr std::uintptr_t kValidSlot = 0x40;      // an entry's validity: bool (entry*)

// The parameter bytes of a test: the common trigger fields the evaluation reads (the parsed tag at +0x48, the
// token and the saved event target at +0x50..+0x56, the scope switches at +0x60) and the class's own fields from
// +0x68 to its size. Left out: the child array and the second vtable (+0x00..+0x48, with a pointer to the object's
// own storage) and a ranking counter at +0x58. Padding and unused string bytes are compared as they are: two equal
// tests with different padding are only kept apart, which costs a second evaluation, never a wrong answer.
constexpr std::uintptr_t kCommonBegin = 0x48;
constexpr std::uintptr_t kCommonEnd = 0x56;
constexpr std::uintptr_t kSwitches = 0x60;
constexpr std::uintptr_t kSwitchesEnd = 0x64;
constexpr std::uintptr_t kOwnBegin = 0x68;

struct LeafKind {
    const void* vtable = nullptr;  // the test class's vtable
    std::uint32_t size = 0;        // its object size (what its factory allocates)
    std::uint8_t rank = 0;         // guards are checked in rank order: cheap and selective first
};

struct Guard {
    std::uint32_t first = 0;  // into Index::members
    std::uint32_t count = 0;  // 1: one test; more: an OR of tests
    std::uint8_t rank = 0;
};

struct Entry {
    const void* text = nullptr;
    std::uint32_t guardBegin = 0, guardEnd = 0;  // into Index::guards
};

struct Index {
    const void* const* begin = nullptr;  // the entry vector the index was built for
    const void* const* end = nullptr;
    std::vector<Entry> entries;
    std::vector<Guard> guards;
    std::vector<std::uint32_t> members;  // test ids
    std::vector<const void*> tests;      // the representative of each test id
    std::uint32_t guardedEntries = 0;    // entries with at least one guard
    std::uint32_t testObjects = 0;       // test objects found (before merging equal ones)
};

inline const void* VtableOf(const void* object) noexcept {
    return *static_cast<const void* const*>(object);
}

template <class T>
inline T ReadAt(const void* object, std::uintptr_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(T));
    return value;
}

inline const LeafKind* FindKind(const std::vector<LeafKind>& kinds, const void* vtable) noexcept {
    for (const LeafKind& kind : kinds)
        if (kind.vtable == vtable) return &kind;
    return nullptr;
}

// The key of a test: its vtable and its parameter bytes.
inline std::string TestKey(const void* test, const LeafKind& kind) {
    const auto* bytes = static_cast<const unsigned char*>(test);
    std::string key(reinterpret_cast<const char*>(&kind.vtable), sizeof(kind.vtable));
    key.append(reinterpret_cast<const char*>(bytes + kCommonBegin), kCommonEnd - kCommonBegin);
    key.append(reinterpret_cast<const char*>(bytes + kSwitches), kSwitchesEnd - kSwitches);
    key.append(reinterpret_cast<const char*>(bytes + kOwnBegin), kind.size - kOwnBegin);
    return key;
}

class Builder {
public:
    Builder(const std::vector<LeafKind>& kinds, const void* andVtable, const void* orVtable)
        : kinds_(kinds), and_(andVtable), or_(orVtable) {}

    Index Build(const void* const* begin, const void* const* end) {
        Index index;
        index.begin = begin;
        index.end = end;
        index_ = &index;
        for (const void* const* at = begin; at < end; ++at) {
            Entry entry;
            entry.text = *at;
            entry.guardBegin = static_cast<std::uint32_t>(index.guards.size());
            const auto* triggers = ReadAt<const void* const*>(entry.text, kEntryTriggers);
            const auto count = ReadAt<std::int32_t>(entry.text, kEntryCount);
            for (std::int32_t i = 0; i < count; ++i) AddGuards(triggers[i], 0);
            entry.guardEnd = static_cast<std::uint32_t>(index.guards.size());
            // Cheap and selective guards first; the answer does not depend on the order.
            std::stable_sort(index.guards.begin() + entry.guardBegin, index.guards.begin() + entry.guardEnd,
                             [](const Guard& a, const Guard& b) { return a.rank < b.rank; });
            if (entry.guardEnd != entry.guardBegin) ++index.guardedEntries;
            index.entries.push_back(entry);
        }
        index_ = nullptr;
        return index;
    }

private:
    // A test object's id, merging tests with equal parameters; -1 when it is not a whitelisted test.
    std::int64_t TestId(const void* trigger) {
        const LeafKind* kind = FindKind(kinds_, VtableOf(trigger));
        if (kind == nullptr || kind->size <= kOwnBegin) return -1;
        if (ReadAt<std::int32_t>(trigger, kChildCount) != 0) return -1;  // a test has no children
        ++index_->testObjects;
        auto [it, added] = ids_.try_emplace(TestKey(trigger, *kind), static_cast<std::uint32_t>(index_->tests.size()));
        if (added) {
            index_->tests.push_back(trigger);
            ranks_.push_back(kind->rank);
        }
        return it->second;
    }

    void AddGuards(const void* trigger, int depth) {
        const void* vtable = VtableOf(trigger);
        if (vtable == and_) {
            // An AND among an AND's children is part of the same AND.
            if (depth >= 8) return;
            const auto* children = ReadAt<const void* const*>(trigger, kChildren);
            const auto count = ReadAt<std::int32_t>(trigger, kChildCount);
            for (std::int32_t i = 0; i < count; ++i) AddGuards(children[i], depth + 1);
            return;
        }
        if (vtable == or_) {
            const auto* children = ReadAt<const void* const*>(trigger, kChildren);
            const auto count = ReadAt<std::int32_t>(trigger, kChildCount);
            if (count <= 0) return;  // an empty OR: not a guard
            std::vector<std::uint32_t> ids;
            std::uint8_t rank = 0;
            for (std::int32_t i = 0; i < count; ++i) {
                const std::int64_t id = TestId(children[i]);
                if (id < 0) return;  // an OR with anything else in it is not a guard
                ids.push_back(static_cast<std::uint32_t>(id));
                if (ranks_[static_cast<std::size_t>(id)] > rank) rank = ranks_[static_cast<std::size_t>(id)];
            }
            Guard guard{static_cast<std::uint32_t>(index_->members.size()), static_cast<std::uint32_t>(ids.size()),
                        static_cast<std::uint8_t>(rank + 1)};
            index_->members.insert(index_->members.end(), ids.begin(), ids.end());
            index_->guards.push_back(guard);
            return;
        }
        const std::int64_t id = TestId(trigger);
        if (id < 0) return;
        index_->guards.push_back(Guard{static_cast<std::uint32_t>(index_->members.size()), 1,
                                       ranks_[static_cast<std::size_t>(id)]});
        index_->members.push_back(static_cast<std::uint32_t>(id));
    }

    const std::vector<LeafKind>& kinds_;
    const void* and_;
    const void* or_;
    Index* index_ = nullptr;
    std::unordered_map<std::string, std::uint32_t> ids_;
    std::vector<std::uint8_t> ranks_;
};

// The answers of one call: a test's answer is valid while its stamp equals the call's.
struct Answers {
    std::uint32_t call = 0;
    std::vector<std::uint32_t> stamps;
    std::vector<std::uint8_t> values;

    void Begin(std::size_t tests) {
        if (stamps.size() != tests) {
            stamps.assign(tests, 0);
            values.assign(tests, 0);
            call = 0;
        }
        if (++call == 0) {  // wrapped: forget every stamp
            std::fill(stamps.begin(), stamps.end(), 0);
            call = 1;
        }
    }
};

using EvaluateFn = bool (*)(const void* trigger, void* scope);
using ValidFn = bool (*)(const void* entry);

inline bool Evaluate(const void* trigger, void* scope) {
    const auto vtable = reinterpret_cast<std::uintptr_t>(VtableOf(trigger));
    const auto evaluate = *reinterpret_cast<const EvaluateFn*>(vtable + kEvaluateSlot);
    return evaluate(trigger, scope);
}

inline bool IsValid(const void* entry) {
    const auto vtable = reinterpret_cast<std::uintptr_t>(VtableOf(entry));
    const auto valid = *reinterpret_cast<const ValidFn*>(vtable + kValidSlot);
    return valid(entry);
}

struct Counts {
    std::uint64_t skipped = 0;    // entries left out by a false guard
    std::uint64_t walked = 0;     // entries whose triggers the game's calls evaluated
    std::uint64_t testsRun = 0;   // test evaluations (once per test and call)
    std::uint64_t testsReused = 0;
};

inline bool TestAnswer(const Index& index, Answers& answers, std::uint32_t id, void* scope, Counts& counts) {
    if (answers.stamps[id] == answers.call) {
        ++counts.testsReused;
        return answers.values[id] != 0;
    }
    const bool value = Evaluate(index.tests[id], scope);
    answers.stamps[id] = answers.call;
    answers.values[id] = value ? 1 : 0;
    ++counts.testsRun;
    return value;
}

// The entry the game would pick, or nullptr when none holds (the game then keeps what it stored before the walk).
inline const void* Select(const Index& index, Answers& answers, void* scope, Counts& counts) {
    answers.Begin(index.tests.size());
    for (const Entry& entry : index.entries) {
        bool skip = false;
        for (std::uint32_t g = entry.guardBegin; g < entry.guardEnd && !skip; ++g) {
            const Guard& guard = index.guards[g];
            bool any = false;
            for (std::uint32_t m = 0; m < guard.count && !any; ++m)
                any = TestAnswer(index, answers, index.members[guard.first + m], scope, counts);
            skip = !any;
        }
        if (skip) {
            ++counts.skipped;
            continue;
        }
        ++counts.walked;
        if (!IsValid(entry.text)) continue;
        const auto* triggers = ReadAt<const void* const*>(entry.text, kEntryTriggers);
        const auto count = ReadAt<std::int32_t>(entry.text, kEntryCount);
        bool holds = true;
        for (std::int32_t i = 0; i < count && holds; ++i) holds = Evaluate(triggers[i], scope);
        if (holds) return entry.text;
    }
    return nullptr;
}

// The game's own walk, for tests and for comparison: every entry in order, slot +0x40, then the AND.
inline const void* SelectAsGame(const void* const* begin, const void* const* end, void* scope) {
    for (const void* const* at = begin; at < end; ++at) {
        const void* entry = *at;
        if (!IsValid(entry)) continue;
        const auto* triggers = ReadAt<const void* const*>(entry, kEntryTriggers);
        const auto count = ReadAt<std::int32_t>(entry, kEntryCount);
        bool holds = true;
        for (std::int32_t i = 0; i < count && holds; ++i) holds = Evaluate(triggers[i], scope);
        if (holds) return entry;
    }
    return nullptr;
}

}  // namespace sb::govname_select
