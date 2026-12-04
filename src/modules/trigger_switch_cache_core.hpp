// trigger_switch_cache: the case choice of a `trigger_switch` effect from triggers the game parsed once, and the
// game's own walk the check compares it with. No game code here; trigger_switch_cache.cpp wires it to 0x69EF60.
//
// 0x69EF60 (a `trigger_switch` effect's execution) walks the effect's cases (an array of 0x208-byte tokens from
// +0x40 to +0x48). For each case it parses the case's token into the effect's one trigger object (+0x38): slot +0x38
// (assign the token), slot +0x68 (validate after the assignment), then evaluates it (slot +0x30) with the scope it
// was given. The first case that answers true runs its effect (the array at +0x58, same index; slot +0x78, with the
// scope and the flags the execution got) and the walk ends. Every execution parses every case it passes again: the
// key lookups, string copies and heap calls of the assignment are most of the time spent in this function.
//
// The module keeps, per effect, one trigger object per case, made with the game's own trigger factory (0xB8BA90,
// with the trigger key the effect read in 0x69EDF0) and parsed with the same two slots. Case k's object gets the
// assignments and validations of cases 0..k in order, the same sequence the game's shared object went through on
// its way to case k in one execution, so an assignment that leaves part of the object as an earlier case set it
// leaves it the same way here. An execution then evaluates the kept objects in order with the game's scope and runs
// the first matching case's effect, as the game does. The objects stay the effect's until the session changes
// (an assignment may resolve names, such as a tag, against the session's database).
//
// What can differ: an assignment that reads game state which changes during a session (so the object parsed once
// would answer otherwise than one parsed now), the shared object's contents after the call (the game's object keeps
// the last case it reached; the module leaves it as the last game walk left it, and every reader of it, the
// tooltip 0x69F020 and this function, assigns a case before it evaluates), and error.log lines written by a
// validation (once per parse instead of once per execution). The check compares the chosen case.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::trigger_switch_cache {

// The offsets and slots 0x69EF60 uses (symbols.toml pins each one in the function's bytes).
struct Layout {
    std::size_t trigger = 0x38;      // the effect's trigger object
    std::size_t casesBegin = 0x40;   // the case tokens
    std::size_t casesEnd = 0x48;
    std::size_t effects = 0x58;      // the cases' effects, one per case
    std::size_t stride = 0x208;      // one case token
    std::size_t assignSlot = 0x38;   // bool (trigger*, const token*)
    std::size_t validateSlot = 0x68; // bool (trigger*)
    std::size_t evaluateSlot = 0x30; // bool (trigger*, scope*)
    std::size_t executeSlot = 0x78;  // void (effect*, scope*, int flags)
};

using AssignFn = bool (*)(void* trigger, const void* token);
using ValidateFn = bool (*)(void* trigger);
using EvaluateFn = bool (*)(void* trigger, void* scope);
using ExecuteFn = void (*)(void* effect, void* scope, std::int32_t flags);
using DeleteFn = void* (*)(void* object, std::uint32_t flags);  // slot 0, the deleting destructor

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    T value;
    const auto* p = static_cast<const unsigned char*>(base) + offset;
    std::memcpy(&value, p, sizeof(T));
    return value;
}

template <class F>
inline F Slot(const void* object, std::size_t slot) noexcept {
    const auto vtable = At<std::uintptr_t>(object, 0);
    return *reinterpret_cast<const F*>(vtable + slot);
}

// The case count as the game computes it ((end - begin) / 0x208, as an int).
inline std::int32_t CaseCount(const void* effect, const Layout& l) noexcept {
    const auto begin = At<std::uintptr_t>(effect, l.casesBegin);
    const auto end = At<std::uintptr_t>(effect, l.casesEnd);
    if (end < begin) return 0;
    return static_cast<std::int32_t>((end - begin) / l.stride);
}

inline const void* CaseToken(const void* effect, std::int32_t i, const Layout& l) noexcept {
    return reinterpret_cast<const void*>(At<std::uintptr_t>(effect, l.casesBegin) + static_cast<std::size_t>(i) * l.stride);
}

// Parses case `i` into `trigger` with the game's two slots.
inline void Parse(void* trigger, const void* effect, std::int32_t i, const Layout& l) {
    Slot<AssignFn>(trigger, l.assignSlot)(trigger, CaseToken(effect, i, l));
    Slot<ValidateFn>(trigger, l.validateSlot)(trigger);
}

inline bool Evaluate(void* trigger, void* scope, const Layout& l) {
    return Slot<EvaluateFn>(trigger, l.evaluateSlot)(trigger, scope);
}

// The game's walk on the effect's own trigger object: the index of the first case that answers true, or -1.
inline std::int32_t GameChoice(void* effect, void* scope, const Layout& l) {
    const std::int32_t count = CaseCount(effect, l);
    void* shared = At<void*>(effect, l.trigger);
    for (std::int32_t i = 0; i < count; ++i) {
        Parse(shared, effect, i, l);
        if (Evaluate(shared, scope, l)) return i;
    }
    return -1;
}

// Runs case i's effect as the game does.
inline void RunCase(void* effect, std::int32_t i, void* scope, std::int32_t flags, const Layout& l) {
    void* const* effects = At<void* const*>(effect, l.effects);
    void* caseEffect = effects[i];
    Slot<ExecuteFn>(caseEffect, l.executeSlot)(caseEffect, scope, flags);
}

// One effect's parsed cases. `shared`, `casesBegin`, `casesEnd` and `effectsBegin` are the effect's fields when
// the objects were made: a difference means another effect lives at this address (or its arrays moved), and the
// objects are made again.
struct Entry {
    const void* shared = nullptr;
    std::uintptr_t casesBegin = 0;
    std::uintptr_t casesEnd = 0;
    std::uintptr_t effectsBegin = 0;
    std::vector<void*> triggers;  // one per case, owned
    bool built = false;           // Build ran for these fields
    bool failed = false;          // and could not make an object: the effect stays the game's while they hold
};

inline bool Current(const Entry& e, const void* effect, const Layout& l) noexcept {
    return e.shared == At<const void*>(effect, l.trigger) && e.casesBegin == At<std::uintptr_t>(effect, l.casesBegin) &&
           e.casesEnd == At<std::uintptr_t>(effect, l.casesEnd) && e.effectsBegin == At<std::uintptr_t>(effect, l.effects);
}

inline void Release(Entry& e) {
    for (void* t : e.triggers)
        if (t != nullptr) Slot<DeleteFn>(t, 0)(t, 1);
    e.triggers.clear();
}

// Makes the per-case objects. `make` returns a new trigger object of the effect's key (nullptr when it cannot); case
// k's object gets cases 0..k parsed in order. False (and nothing kept) when an object could not be made.
template <class Make>
inline bool Build(Entry& e, const void* effect, const Layout& l, Make&& make) {
    Release(e);
    e.built = true;
    e.failed = false;
    e.shared = At<const void*>(effect, l.trigger);
    e.casesBegin = At<std::uintptr_t>(effect, l.casesBegin);
    e.casesEnd = At<std::uintptr_t>(effect, l.casesEnd);
    e.effectsBegin = At<std::uintptr_t>(effect, l.effects);
    const std::int32_t count = CaseCount(effect, l);
    e.triggers.reserve(static_cast<std::size_t>(count));
    for (std::int32_t k = 0; k < count; ++k) {
        void* t = make();
        if (t == nullptr) {
            Release(e);
            e.failed = true;
            return false;
        }
        e.triggers.push_back(t);
        for (std::int32_t j = 0; j <= k; ++j) Parse(t, effect, j, l);
    }
    return true;
}

// The choice from the kept objects: the first that answers true, or -1.
inline std::int32_t CachedChoice(const Entry& e, void* scope, const Layout& l) {
    const std::int32_t count = static_cast<std::int32_t>(e.triggers.size());
    for (std::int32_t i = 0; i < count; ++i)
        if (Evaluate(e.triggers[static_cast<std::size_t>(i)], scope, l)) return i;
    return -1;
}

}  // namespace sb::trigger_switch_cache
