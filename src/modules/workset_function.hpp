#pragma once

// The item function of the game's parallel loops (0x1798A0's fifth argument), shared by parfor_probe and
// parfor_pool: the probe hands the start a function of its own that keeps a copy of the game's and calls it.
//
// MSVC's std::function: 0x40 bytes, the callable's object at +0x38 (the game's own code reads it there,
// symbols.toml's function_impl_offset), and its calls through slots 0 (copy), 2 (call) and 4 (destroy).
// WrapperWorks() checks that this build's std::function does the same before a module uses it.

#include <windows.h>

#include <cstddef>
#include <functional>

namespace sb::workset {

// The game's abort flag of a loop (one pointer); the item function only passes it on.
struct GameAtomic32 {
    void* value;
};
using ItemFunction = std::function<void(int, GameAtomic32&)>;
static_assert(sizeof(ItemFunction) == 0x40, "the game's std::function is 0x40 bytes");

// The callable's object of a std::function, or null for an empty one.
inline const void* Impl(const void* function, std::size_t implOffset) noexcept {
    return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(function) + implOffset);
}

// This build's std::function calls the callable as the game's code does: slot 2 with (object, &index, &flag),
// copies it with slot 0 and destroys a copy with slot 4, the object at implOffset.
inline bool WrapperWorks(std::size_t implOffset) {
    int seen = -1;
    GameAtomic32 flag{&seen};
    ItemFunction f = [&seen](int index, GameAtomic32& a) { seen = a.value == &seen ? index : -2; };
    using Call = void(__fastcall*)(void* self, int* index, GameAtomic32* flag);
    using Copy = void*(__fastcall*)(void* self, void* where);
    using Destroy = void(__fastcall*)(void* self, bool deallocate);
    void* impl = const_cast<void*>(Impl(&f, implOffset));
    if (impl != static_cast<void*>(&f)) return false;  // a small callable sits in the object itself
    void** vtable = *static_cast<void***>(impl);
    int index = 7;
    reinterpret_cast<Call>(vtable[2])(impl, &index, &flag);
    if (seen != 7) return false;
    alignas(16) unsigned char space[0x40] = {};
    void* copy = reinterpret_cast<Copy>(vtable[0])(impl, space);
    if (copy != space) return false;
    index = 9;
    reinterpret_cast<Call>((*static_cast<void***>(copy))[2])(copy, &index, &flag);
    reinterpret_cast<Destroy>((*static_cast<void***>(copy))[4])(copy, false);
    return seen == 9;
}

}  // namespace sb::workset
