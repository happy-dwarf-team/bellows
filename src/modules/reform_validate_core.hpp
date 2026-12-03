// reform_validate: which evaluation of a government reform's `potential` block can be left out, and the trigger
// walk the check uses. No game code here; reform_validate.cpp wires it to the two sites.
//
// 0x7B2940 walks a country's reforms and takes out the ones the country no longer qualifies for. For each reform
// (but those with the byte at +0x58 set) it calls 0x7A5880, which builds a country scope on its stack and evaluates
// the reform's `potential` block (the triggers at +0x1B8, count at +0x1C4) as an AND. Only when that answers true
// it calls 0x7A5AE0, which builds the same scope again and evaluates the same `potential` block, then the `valid`
// block (+0x230, count +0x23C). A reform that fails either call is replaced (0x7B0270).
//
// Between the first evaluation and the second nothing runs but register moves in 0x7B2940 (0x7B29F0 to 0x7B29FA)
// and 0x7A5AE0's prologue, which writes only its own stack frame: the scope it builds holds the same values as the
// one 0x7A5880 built (the same vtable, kind, country and empty lists). The second evaluation therefore calls the
// same triggers, in the same order, with an identical scope, on a game state the first evaluation left. It answers
// true again unless evaluating the block changed something that the block reads. Triggers are read-only by design
// (the same blocks run from the interface and from AI threads), but that is not proven for every trigger a mod can
// write: the check runs the second evaluation and counts any false answer. What leaving it out does change is
// whatever the second evaluation itself would write, such as an error.log line a broken block writes per run.
//
// The module marks the reform on its thread at 0x7B29F4 (after the first evaluation answered true, before the
// call); at the start of the `potential` walk in 0x7A5AE0 a mark for this reform is consumed and the walk is left
// out. Any other caller of 0x7A5AE0 finds no mark and runs the game's code.
#pragma once

#include <cstdint>

namespace sb::reform_validate {

constexpr std::uintptr_t kPotential = 0x1B8;       // the `potential` block: pointer to the trigger pointers
constexpr std::uintptr_t kPotentialCount = 0x1C4;  // int32
constexpr std::uintptr_t kValid = 0x230;           // the `valid` block
constexpr std::uintptr_t kValidCount = 0x23C;      // int32
constexpr std::uintptr_t kScope = 0x79;            // the scope 0x7A5AE0 builds is at rbp - 0x79
constexpr std::uintptr_t kEvaluateSlot = 0x30;     // a trigger's evaluation: bool (trigger*, scope*)

struct Tracker {
    const void* marked = nullptr;  // the reform 0x7B2940 is about to pass to 0x7A5AE0 on this thread
};

inline void Mark(Tracker& tracker, const void* reform) noexcept {
    tracker.marked = reform;
}

// At the start of 0x7A5AE0's `potential` walk: true when 0x7B2940 marked this reform just before the call. The mark
// is consumed either way, so a later call from anywhere else runs the game's walk.
inline bool Claim(Tracker& tracker, const void* reform) noexcept {
    const bool mine = tracker.marked != nullptr && tracker.marked == reform;
    tracker.marked = nullptr;
    return mine;
}

// The game's AND over a block, as 0x7A5880 and 0x7A5AE0 run it: every trigger in order through its evaluation
// slot, stopping at the first false.
inline bool EvaluateBlock(const void* reform, std::uintptr_t block, std::uintptr_t countAt, void* scope) {
    const auto base = reinterpret_cast<std::uintptr_t>(reform);
    void* const* triggers = *reinterpret_cast<void* const* const*>(base + block);
    const std::int32_t count = *reinterpret_cast<const std::int32_t*>(base + countAt);
    for (std::int32_t i = 0; i < count; ++i) {
        void* trigger = triggers[i];
        using Evaluate = bool (*)(void*, void*);
        const auto vtable = *reinterpret_cast<const std::uintptr_t*>(trigger);
        const auto evaluate = *reinterpret_cast<const Evaluate*>(vtable + kEvaluateSlot);
        if (!evaluate(trigger, scope)) return false;
    }
    return true;
}

}  // namespace sb::reform_validate
