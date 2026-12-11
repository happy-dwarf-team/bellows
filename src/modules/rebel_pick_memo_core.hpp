#pragma once

// rebel_pick_memo: the parts that need no game code (see rebel_pick_memo.cpp).
//
// The rebel faction step of a province (0xA255D0) asks 0xA93950 for the most likely rebel type: for each type, the
// spawn chance times the factor of every modifier block whose triggers all hold on a scope of the province; the first
// highest wins. A script loop that adds province modifiers one after another (MEIOU and Taxes' census adds up to 99 to
// every province on 2 January) runs that walk after every add, on a province where little or nothing it reads has
// changed in between. The memo gives the previous answer for the same province under these conditions (what they
// prove and what rests on the audited list: docs/design.md, "rebel_pick_memo"):
//
// 1. The rebel trees. At the first use, the walk below reads every trigger of every type's modifier blocks. A trigger
//    is known by its evaluate (vtable + 0x30): AND, OR and NOT keep the scope; check_variable and is_variable_equal
//    read script variables by name (two names when the second is set); has_province_modifier tests one modifier.
//    Such a test on the walked province itself (no scope bit, no tag, no saved event target, no other trigger above
//    it but AND/OR/NOT) goes into the witness; on any other scope its name or modifier goes into the "elsewhere" set.
// 2. The loop bodies. A script loop over provinces is a span in which the memo may answer: at its entry the module
//    walks its effect tree once (the result is kept per effect). The body is proven when every effect in it is a
//    block, if / else_if / else, a loop over provinces (walked the same way), a variable write, or an add or remove of
//    a province modifier, and no written variable or modifier is in the "elsewhere" set. Nothing else in such a body
//    can change what the rebel walk reads, apart from the witness: the variables and modifiers it reads on the
//    province itself.
// 3. The witness. With each answer the memo keeps the values of the witness variables (present or not, and the
//    value) and the presence of the witness modifiers on that province. A later ask for the same province, in the
//    same span (no loop entered or left since: a counter per thread), with the same witness, gets the same answer.
//
// The add's own steps (the list insert 0x9F9DE0, the faction step 0xA255D0, the modifier recalculation 0x9F9500)
// change the province's modifier block, its faction id and the faction lists. The trigger kinds above read none of
// them. Every other kind in the trees must be on the audited list (Functions::audited: kinds whose evaluate reads
// only what none of those steps and no proven body writes, each pinned in plugin/symbols.toml with what it reads);
// one kind off the list leaves the trees unaudited, and "on" then never answers (fail closed). "verify" still
// compares every would-be answer with the game's pick there, and reports the unaudited kinds by evaluate.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sb::rebel_pick {

// Offsets (each checked against the game's code in plugin/symbols.toml; the defaults are 1.37.5's, for the tests).
struct Layout {
    // rebel types: the list in the database, each type's spawn chance modifier blocks and their triggers
    std::size_t typesBegin = 0x10, typesEnd = 0x18, modsBegin = 0x58, modsEnd = 0x60, modStride = 0xF0,
                modTriggers = 0x08, modTriggerCount = 0x14;
    // triggers
    std::size_t evaluateSlot = 0x30, children = 0x08, childCount = 0x14, tag = 0x48, savedTarget = 0x54,
                scopeBits = 0x60, varKey = 0x68, varKey2 = 0x88, varKey2Size = 0x98, modModifier = 0x68;
    // effects
    std::size_t executeSlot = 0x78, effChildren = 0x10, effChildrenEnd = 0x18, ifElse = 0xB8, ifElseIf = 0xF0,
                writeKey = 0x38, exportKey = 0x58, addModifier = 0x40, removeModifier = 0x38;
};

// The functions that tell the kinds apart (addresses in the game; any distinct values in the tests).
struct Functions {
    std::uintptr_t andTest = 0, orTest = 0, notTest = 0, variableTest = 0, variableEqualTest = 0, modifierTest = 0;
    std::uintptr_t blockExecute = 0, ifExecute = 0, addModifier = 0, removeModifier = 0, exportVariable = 0;
    std::uintptr_t variableWrite[5] = {};  // set, change, subtract, multiply, divide
    std::uintptr_t loops[8] = {};          // the loop effects the module hooks
    // The other trigger kinds audited to read nothing an add, its steps or a proven body changes (header).
    std::vector<std::uintptr_t> audited;

    bool Audited(std::uintptr_t evaluate) const noexcept {
        for (std::uintptr_t a : audited)
            if (a != 0 && a == evaluate) return true;
        return false;
    }
};

inline constexpr std::size_t kMaxWitnessVars = 64;
inline constexpr std::size_t kMaxWitnessMods = 64;
inline constexpr std::size_t kMaxDepth = 64;
inline constexpr std::size_t kMaxNodes = 1u << 22;

template <class T>
inline T Field(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof value);
    return value;
}

inline std::uintptr_t Slot(const void* object, std::size_t slot) noexcept {
    const auto* vtable = Field<const unsigned char*>(object, 0);
    return Field<std::uintptr_t>(vtable, slot);
}

// The bytes of an MSVC std::string (the game's string fields): small-string buffer below a capacity of 16.
inline std::string StringAt(const void* field) {
    const auto size = Field<std::size_t>(field, 0x10);
    const auto capacity = Field<std::size_t>(field, 0x18);
    const char* data = capacity >= 16 ? Field<const char*>(field, 0) : static_cast<const char*>(field);
    return std::string(data, size);
}

enum class Refusal : int {
    None = 0,
    UnknownEffect,     // an effect the proof does not know (its execute is recorded)
    WritesElsewhere,   // a variable write whose name the trees read on another scope
    ModifierElsewhere, // an add or remove of a modifier the trees test on another scope
    TooDeep,
    TooBig,
    NoTrees,           // the rebel trees were not analysed (or too many witness entries)
    Unaudited,         // the trees hold a trigger kind off the audited list ("on" only)
};

// What the rebel trees read.
struct Trees {
    bool ok = false;       // walked to the end, within the witness limits
    bool audited = false;  // ok, and every other trigger kind is on the audited list
    std::vector<const void*> witnessVars;  // the name fields (std::string) of the variables read on the province
    std::vector<std::string> witnessVarNames;
    std::vector<const void*> witnessMods;  // one has_province_modifier trigger per tested modifier
    std::unordered_set<std::string> varsElsewhere;
    std::unordered_set<const void*> modsElsewhere;
    std::unordered_map<std::uintptr_t, std::uint64_t> otherTests;  // audited kinds: evaluate -> count, for the report
    std::unordered_map<std::uintptr_t, std::uint64_t> unaudited;   // kinds off the list: evaluate -> count
    std::uint64_t triggers = 0, types = 0;
};

class TreeWalk {
public:
    TreeWalk(const Layout& layout, const Functions& functions, Trees& out) : L(layout), F(functions), out_(out) {}

    // types: the rebel type database's object (the list at +typesBegin..+typesEnd).
    void Run(const void* types) {
        out_ = Trees{};
        bool ok = true;
        const auto begin = Field<const void* const*>(types, L.typesBegin);
        const auto end = Field<const void* const*>(types, L.typesEnd);
        for (auto p = begin; p != end && ok; ++p) {
            const void* type = *p;
            ++out_.types;
            const auto* m = Field<const unsigned char*>(type, L.modsBegin);
            const auto* mEnd = Field<const unsigned char*>(type, L.modsEnd);
            for (; m < mEnd && ok; m += L.modStride) {
                const auto triggers = Field<const void* const*>(m, L.modTriggers);
                const auto count = Field<std::int32_t>(m, L.modTriggerCount);
                for (std::int32_t i = 0; i < count && ok; ++i) ok = Visit(triggers[i], false, 0);
            }
        }
        if (out_.witnessVars.size() > kMaxWitnessVars || out_.witnessMods.size() > kMaxWitnessMods) ok = false;
        out_.ok = ok;
        out_.audited = ok && out_.unaudited.empty();
    }

private:
    bool OtherScope(const void* t) const {
        if ((Field<std::uint32_t>(t, L.scopeBits) & 0x7FFEu) != 0) return true;  // any scope bit but the first (the scope itself)
        static const unsigned char kNoTag[8] = {'-', '-', '-', 0, 0, 0, 0, 0};
        if (std::memcmp(static_cast<const unsigned char*>(t) + L.tag, kNoTag, sizeof kNoTag) != 0) return true;
        return Field<std::int16_t>(t, L.savedTarget) != -1;
    }

    void AddVar(const void* field, bool elsewhere) {
        std::string name = StringAt(field);
        if (elsewhere) {
            out_.varsElsewhere.insert(std::move(name));
            return;
        }
        for (const auto& n : out_.witnessVarNames)
            if (n == name) return;
        out_.witnessVarNames.push_back(std::move(name));
        out_.witnessVars.push_back(field);
    }

    bool Visit(const void* t, bool elsewhere, std::size_t depth) {
        if (t == nullptr) return true;
        if (depth > kMaxDepth || ++out_.triggers > kMaxNodes) return false;
        const std::uintptr_t eval = Slot(t, L.evaluateSlot);
        const bool here = !elsewhere && !OtherScope(t);
        if (eval == F.andTest || eval == F.orTest || eval == F.notTest) {
            return Children(t, !here, depth);
        }
        if (eval == F.variableTest || eval == F.variableEqualTest) {
            AddVar(static_cast<const unsigned char*>(t) + L.varKey, !here);
            if (Field<std::size_t>(t, L.varKey2Size) != 0) AddVar(static_cast<const unsigned char*>(t) + L.varKey2, !here);
            return Children(t, true, depth);
        }
        if (eval == F.modifierTest) {
            const void* modifier = Field<const void*>(t, L.modModifier);
            if (!here) {
                out_.modsElsewhere.insert(modifier);
            } else {
                bool seen = false;
                for (const void* w : out_.witnessMods) seen = seen || Field<const void*>(w, L.modModifier) == modifier;
                if (!seen) out_.witnessMods.push_back(t);
            }
            return Children(t, true, depth);
        }
        ++(F.Audited(eval) ? out_.otherTests : out_.unaudited)[eval];
        // Any other trigger with children may evaluate them on another scope (owner, any_neighbor_province, ...).
        return Children(t, true, depth);
    }

    bool Children(const void* t, bool elsewhere, std::size_t depth) {
        const auto children = Field<const void* const*>(t, L.children);
        const auto count = Field<std::int32_t>(t, L.childCount);
        for (std::int32_t i = 0; i < count; ++i)
            if (!Visit(children[i], elsewhere, depth + 1)) return false;
        return true;
    }

    const Layout& L;
    const Functions& F;
    Trees& out_;
};

struct Verdict {
    bool proven = false;
    Refusal refusal = Refusal::None;
    std::uintptr_t refusedExecute = 0;  // the unknown effect's execute (UnknownEffect)
    std::uint64_t effects = 0, adds = 0;
};

// Is a loop effect's body proven (point 2 of the header)?
class BodyProof {
public:
    // requireAudited: "on" (fail closed); "verify" proves bodies on unaudited trees too, as it answers nothing.
    BodyProof(const Layout& layout, const Functions& functions, const Trees& trees, bool requireAudited = true)
        : L(layout), F(functions), T(trees), requireAudited_(requireAudited) {}

    Verdict Run(const void* loop) {
        v_ = Verdict{};
        if (!T.ok) {
            v_.refusal = Refusal::NoTrees;
            return v_;
        }
        if (requireAudited_ && !T.audited) {
            v_.refusal = Refusal::Unaudited;
            return v_;
        }
        v_.proven = Block(loop, 0);
        return v_;
    }

private:
    bool Refuse(Refusal r, std::uintptr_t execute = 0) {
        v_.refusal = r;
        v_.refusedExecute = execute;
        return false;
    }

    bool Block(const void* e, std::size_t depth) {
        const auto begin = Field<const void* const*>(e, L.effChildren);
        const auto end = Field<const void* const*>(e, L.effChildrenEnd);
        for (auto p = begin; p != end; ++p)
            if (!Effect(*p, depth + 1)) return false;
        return true;
    }

    bool IsLoop(std::uintptr_t x) const {
        for (std::uintptr_t l : F.loops)
            if (l != 0 && l == x) return true;
        return false;
    }

    bool IsWrite(std::uintptr_t x) const {
        for (std::uintptr_t w : F.variableWrite)
            if (w != 0 && w == x) return true;
        return false;
    }

    bool Effect(const void* e, std::size_t depth) {
        if (e == nullptr) return true;
        if (depth > kMaxDepth) return Refuse(Refusal::TooDeep);
        if (++v_.effects > kMaxNodes) return Refuse(Refusal::TooBig);
        const std::uintptr_t x = Slot(e, L.executeSlot);
        if (x == F.blockExecute || IsLoop(x)) return Block(e, depth);
        if (x == F.ifExecute) {
            if (!Block(e, depth)) return false;
            const void* elseIf = Field<const void*>(e, L.ifElseIf);
            if (elseIf != nullptr && !Effect(elseIf, depth + 1)) return false;
            return Effect(static_cast<const unsigned char*>(e) + L.ifElse, depth + 1);
        }
        if (IsWrite(x) || x == F.exportVariable) {
            const std::size_t key = x == F.exportVariable ? L.exportKey : L.writeKey;
            if (T.varsElsewhere.contains(StringAt(static_cast<const unsigned char*>(e) + key)))
                return Refuse(Refusal::WritesElsewhere);
            return true;
        }
        if (x == F.addModifier || x == F.removeModifier) {
            ++v_.adds;
            const void* modifier = Field<const void*>(e, x == F.addModifier ? L.addModifier : L.removeModifier);
            if (T.modsElsewhere.contains(modifier)) return Refuse(Refusal::ModifierElsewhere);
            return true;
        }
        return Refuse(Refusal::UnknownEffect, x);
    }

    const Layout& L;
    const Functions& F;
    const Trees& T;
    bool requireAudited_;
    Verdict v_;
};

// The witness of one province (point 3).
struct Witness {
    std::uint64_t present = 0;  // bit i: variable i exists
    std::uint64_t mods = 0;     // bit j: modifier j is held
    std::int32_t values[kMaxWitnessVars] = {};

    bool operator==(const Witness& o) const noexcept {
        return present == o.present && mods == o.mods && std::memcmp(values, o.values, sizeof values) == 0;
    }
};

// readVar(province, nameField, &value) -> exists; testMod(trigger, province) -> held.
template <class ReadVar, class TestMod>
inline void TakeWitness(const Trees& trees, void* province, ReadVar&& readVar, TestMod&& testMod, Witness& w) {
    w = Witness{};
    for (std::size_t i = 0; i < trees.witnessVars.size(); ++i) {
        std::int32_t value = 0;
        if (readVar(province, trees.witnessVars[i], &value)) {
            w.present |= 1ull << i;
            w.values[i] = value;
        }
    }
    for (std::size_t j = 0; j < trees.witnessMods.size(); ++j)
        if (testMod(trees.witnessMods[j], province)) w.mods |= 1ull << j;
}

// The answers kept on one thread: a few provinces, each valid in the span it was taken in.
class Memo {
public:
    struct Entry {
        std::uint64_t span = 0;  // 0: empty
        const void* province = nullptr;
        void* type = nullptr;
        Witness witness;
    };

    Entry* Find(const void* province, std::uint64_t span) noexcept {
        Entry& e = entries_[Index(province)];
        return e.span == span && span != 0 && e.province == province ? &e : nullptr;
    }

    void Store(const void* province, std::uint64_t span, void* type, const Witness& w) noexcept {
        Entry& e = entries_[Index(province)];
        e.span = span;
        e.province = province;
        e.type = type;
        e.witness = w;
    }

private:
    static std::size_t Index(const void* province) noexcept {
        return (reinterpret_cast<std::uintptr_t>(province) >> 4) % kEntries;
    }
    static constexpr std::size_t kEntries = 8;
    Entry entries_[kEntries];
};

// The loops a thread is inside: a new span at each entry and each exit.
class Spans {
public:
    void Enter(bool proven) noexcept {
        if (depth_ < kMaxDepth) proven_[depth_] = proven;
        ++depth_;
        ++span_;
    }
    void Leave() noexcept {
        if (depth_ > 0) --depth_;
        ++span_;
    }
    // A save loaded or left: no loop is open any more and no kept answer is valid (a new span).
    void Reset() noexcept {
        depth_ = 0;
        ++span_;
    }
    bool Inside() const noexcept { return depth_ > 0 && depth_ <= kMaxDepth; }
    bool Proven() const noexcept { return Inside() && proven_[depth_ - 1]; }
    std::uint64_t Span() const noexcept { return span_; }

private:
    std::size_t depth_ = 0;
    std::uint64_t span_ = 1;
    bool proven_[kMaxDepth] = {};
};

// One loop's span: Leave() runs however the loop ends, an exception unwinding through it included.
class SpanGuard {
public:
    SpanGuard(Spans& spans, bool proven) noexcept : spans_(spans) { spans_.Enter(proven); }
    ~SpanGuard() { spans_.Leave(); }
    SpanGuard(const SpanGuard&) = delete;
    SpanGuard& operator=(const SpanGuard&) = delete;

private:
    Spans& spans_;
};

}  // namespace sb::rebel_pick
