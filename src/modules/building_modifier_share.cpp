// building_modifier_share (prototype, off by default): one shared copy of each building's modifier per thread instead
// of a new copy at every province recalculation.
//
// 0x95DCC0 (called by the province recalculation 0x960330) adds each active building's modifier to the province's
// sum. For every building it allocates a 0x150-byte modifier (0x95DDFE / 0x95DE66), copies the building's default
// (+0x70) or variant (+0x1E0) modifier into it with the copy constructor 0x1EE0F0 (0x95DE0F / 0x95DE7A: its name,
// entries and picture strings, each a heap block), merges the building's extra modifier (+0x350, scale 1000) into
// it when the province qualifies (0x95DEA6), and hands it to 0x8EA610 (0x95DECA). That wraps the copy in a
// shared_ptr (a 0x18-byte control block), appends it to the sum's owned list (+0xA8) and adds its entries
// (0x8EA420, which also records the copy's address in the sum's list of added modifiers). The province's old sum,
// destroyed at the next recalculation, frees all of it again.
//
// The copy depends only on the building's modifiers, which the game never changes after loading: the same
// (source, extra modifier) pair always gives the same copy. The module redirects the six call sites. The two
// allocations hand out a per-thread placeholder, the two copy constructors and the merge only record their source
// on it, and the add takes this thread's copy for that pair (made once, by the game's own allocation, copy
// constructor and merge), appends a shared_ptr to it to the owned list (one more use on its control block, which is
// the game's own kind: vtable from 0x8EA610) and calls 0x8EA420 with it, as 0x8EA610 does. The sum's lists then
// hold the shared copy's address instead of a fresh copy's; its values are the same. The cache holds one use of
// each copy. The use count is changed with interlocked operations: a sum holding the copy can be destroyed on
// another thread. The placeholder never reaches the game: a call the module did not expect on it ends the process
// (__fastfail) instead of letting the game read an empty object.
//
// A save loaded or left (the session event) bumps a generation; each thread drops its cache at its next add after
// that, releasing the cache's use of each copy. A copy no sum holds any more stays allocated (a few hundred bytes
// per pair and thread, once per session).
//
// "verify" takes the same path for the sum, but lets the game allocate and copy as always: the add puts the
// shared copy into the sum, compares the game's fresh copy with it field by field (flags, name, added list,
// entries, owned list size, the graphical fields) and leaves the fresh copy to the caller, which deletes it.
// building_modifier_share.tsv gets the counters every 5 s and at exit. In "on", adds are counted per thread and
// added to the totals every 1024 adds and when the thread drops its cache; copies made and mismatches at once.
#include "modules.hpp"
#include "../file_write.hpp"

#include <cstring>
#include <intrin.h>
#include <sstream>
#include <string>
#include <unordered_map>

extern "C" {
// requests = adds, hits = adds served from (on) or compared with (verify) a cached copy, misses = copies made for
// the cache, skips = adds left to the game (a copy the module did not see made), verifications / mismatches (verify).
__declspec(dllexport) sb::Stats EU4SB_BuildingModifierShareStats = SB_STATS_INIT;
}

namespace {

using NewFn = void* (*)(std::size_t);
using CopyFn = void* (*)(void* dst, const void* src);
using MergeFn = void* (*)(void* dst, const void* src, const int* scale);
using AddFn = void* (*)(void* sum, void** owned);
using AddEntriesFn = void* (*)(void* dest, void* src);
using EmplaceFn = void* (*)(void* vector, void* where, void* value);

constexpr std::size_t kModifierSize = 0x150;
constexpr std::size_t kOwnedList = 0xA8;  // the owned list: first, last, end of 16-byte shared_ptr entries
constexpr LONG64 kFlushEvery = 1024;

anvil::FunctionHook<void*(std::size_t)> g_newA, g_newB;
anvil::FunctionHook<void*(void*, const void*)> g_copyA, g_copyB;
anvil::FunctionHook<void*(void*, const void*, const int*)> g_merge;
anvil::FunctionHook<void*(void*, void**)> g_add;
NewFn g_gameNew = nullptr;
CopyFn g_gameCopy = nullptr;
MergeFn g_gameMerge = nullptr;
AddFn g_gameAdd = nullptr;
AddEntriesFn g_addEntries = nullptr;
EmplaceFn g_emplace = nullptr;
const void* g_refCountVtable = nullptr;
bool g_verifyOnly = false;
volatile LONG g_generation = 0;  // bumped at every session event
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

struct Key {
    const void* source;
    const void* extra;  // the merged extra modifier, or nullptr
    int scale;
    bool operator==(const Key& o) const noexcept { return source == o.source && extra == o.extra && scale == o.scale; }
};
struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept {
        const auto a = reinterpret_cast<std::uintptr_t>(k.source);
        const auto b = reinterpret_cast<std::uintptr_t>(k.extra);
        return static_cast<std::size_t>((a * 0x9E3779B97F4A7C15ull) ^ (b + static_cast<std::uintptr_t>(k.scale)));
    }
};
struct ControlBlock {  // the game's control block of a shared_ptr to one modifier
    const void* vtable;
    volatile LONG uses;
    volatile LONG weaks;
    void* object;
};
struct Shared {
    void* object;
    ControlBlock* control;
};

// The placeholder the redirected allocation hands out (on) and what the copy and merge recorded about the copy
// being made (on and verify).
struct alignas(16) Pending {
    unsigned char block[kModifierSize];
    const void* made;  // the copy the record is about (the placeholder, or the game's copy in verify)
    Key key;
};

struct ThreadState {
    Pending pending{};
    std::unordered_map<Key, Shared, KeyHash> cache;
    LONG generation = 0;
    LONG64 adds = 0, shared = 0, skips = 0, verifications = 0;  // not yet in the totals
};
thread_local ThreadState* t_state = nullptr;

ThreadState* State() {
    if (t_state == nullptr) t_state = new ThreadState();
    return t_state;
}

void Flush(ThreadState& st) {
    sb::Stats& s = EU4SB_BuildingModifierShareStats;
    if (st.adds != 0) InterlockedAdd64(&s.requests, st.adds);
    if (st.shared != 0) InterlockedAdd64(&s.hits, st.shared);
    if (st.skips != 0) InterlockedAdd64(&s.skips, st.skips);
    if (st.verifications != 0) InterlockedAdd64(&s.verifications, st.verifications);
    st.adds = st.shared = st.skips = st.verifications = 0;
}

// Releases the cache's use of each copy, if another holder is left; a copy only the cache still holds stays
// allocated rather than be destroyed here.
void DropCache(ThreadState& st) {
    for (auto& entry : st.cache) {
        volatile LONG* uses = &entry.second.control->uses;
        for (LONG seen = *uses; seen > 1;) {
            const LONG before = InterlockedCompareExchange(uses, seen - 1, seen);
            if (before == seen) break;
            seen = before;
        }
    }
    st.cache.clear();
}

[[noreturn]] void Unexpected() { __fastfail(FAST_FAIL_INVALID_ARG); }

// This thread's copy for a key: made once by the game's own functions, kept with one use.
Shared CachedCopy(ThreadState& st, const Key& key) {
    const auto it = st.cache.find(key);
    if (it != st.cache.end()) return it->second;
    void* object = g_gameNew(kModifierSize);
    g_gameCopy(object, key.source);
    if (key.extra != nullptr) g_gameMerge(object, key.extra, &key.scale);
    auto* control = static_cast<ControlBlock*>(g_gameNew(sizeof(ControlBlock)));
    control->vtable = g_refCountVtable;
    control->uses = 1;
    control->weaks = 1;
    control->object = object;
    const Shared shared{object, control};
    st.cache.emplace(key, shared);
    InterlockedIncrement64(&EU4SB_BuildingModifierShareStats.misses);
    return shared;
}

void Append(unsigned char* sum, Shared shared) {
    auto** list = reinterpret_cast<Shared**>(sum + kOwnedList);  // first, last, end
    InterlockedIncrement(&shared.control->uses);
    if (list[1] != list[2]) {
        *list[1] = shared;
        ++list[1];
        return;
    }
    Shared moved = shared;  // the reallocating insert moves from it
    g_emplace(sum + kOwnedList, list[1], &moved);
    if (moved.control != nullptr) InterlockedDecrement(&moved.control->uses);  // copied, not moved: never the last use
}

void* SB_BmsNew(std::size_t size) {
    if (size != kModifierSize) return g_gameNew(size);
    ThreadState* st = State();
    st->pending.made = st->pending.block;
    st->pending.key = Key{nullptr, nullptr, 0};
    return st->pending.block;
}

void* SB_BmsCopy(void* dst, const void* src, CopyFn next) {
    ThreadState* st = State();
    if (!g_verifyOnly && dst == st->pending.block) {
        if (st->pending.key.source != nullptr) Unexpected();  // a second copy into the placeholder
        st->pending.key = Key{src, nullptr, 0};
        return dst;
    }
    void* r = next(dst, src);
    st->pending.made = dst;
    st->pending.key = Key{src, nullptr, 0};
    return r;
}
void* SB_BmsCopyA(void* dst, const void* src) { return SB_BmsCopy(dst, src, g_copyA.next_pointer()); }
void* SB_BmsCopyB(void* dst, const void* src) { return SB_BmsCopy(dst, src, g_copyB.next_pointer()); }

void* SB_BmsMerge(void* dst, const void* src, const int* scale) {
    ThreadState* st = State();
    if (dst == st->pending.made && st->pending.key.extra == nullptr) {
        st->pending.key.extra = src;
        st->pending.key.scale = *scale;
        if (!g_verifyOnly && dst == st->pending.block) return dst;
    } else {
        if (!g_verifyOnly && dst == st->pending.block) Unexpected();  // a second merge into the placeholder
        st->pending.made = nullptr;  // not a copy the module can name: leave the add to the game
    }
    return g_gameMerge(dst, src, scale);
}

bool SameString(const unsigned char* a, const unsigned char* b) {
    const auto size = *reinterpret_cast<const std::size_t*>(a + 0x10);
    if (size != *reinterpret_cast<const std::size_t*>(b + 0x10)) return false;
    const auto text = [](const unsigned char* s) {
        return *reinterpret_cast<const std::size_t*>(s + 0x18) >= 16 ? *reinterpret_cast<const char* const*>(s)
                                                                      : reinterpret_cast<const char*>(s);
    };
    return std::memcmp(text(a), text(b), size) == 0;
}

template <typename T>
std::size_t Count(const unsigned char* vec) {
    const auto* first = *reinterpret_cast<const unsigned char* const*>(vec);
    const auto* last = *reinterpret_cast<const unsigned char* const*>(vec + 8);
    return static_cast<std::size_t>(last - first) / sizeof(T);
}

bool SameBytes(const unsigned char* a, const unsigned char* b) {
    const std::size_t n = Count<unsigned char>(a);
    if (n != Count<unsigned char>(b)) return false;
    return n == 0 || std::memcmp(*reinterpret_cast<const void* const*>(a), *reinterpret_cast<const void* const*>(b), n) == 0;
}

bool SameStrings(const unsigned char* a, const unsigned char* b) {
    const std::size_t n = Count<unsigned char[0x20]>(a);
    if (n != Count<unsigned char[0x20]>(b)) return false;
    const auto* ea = *reinterpret_cast<const unsigned char* const*>(a);
    const auto* eb = *reinterpret_cast<const unsigned char* const*>(b);
    for (std::size_t i = 0; i < n; ++i) {
        if (!SameString(ea + i * 0x20, eb + i * 0x20)) return false;
    }
    return true;
}

// A copy the game made against the cached one.
bool SameModifier(const void* game, const void* cached) {
    const auto* a = static_cast<const unsigned char*>(game);
    const auto* b = static_cast<const unsigned char*>(cached);
    if (std::memcmp(a + 0x10, b + 0x10, 3) != 0) return false;  // dense, religious, syncretic
    if (!SameString(a + 0x18, b + 0x18)) return false;          // name
    if (!SameBytes(a + 0x38, b + 0x38)) return false;        // added modifiers (pointers)
    const int count = *reinterpret_cast<const int*>(a + 0x64);  // entries: (type, value) pairs
    if (count != *reinterpret_cast<const int*>(b + 0x64)) return false;
    if (count > 0 && std::memcmp(*reinterpret_cast<const void* const*>(a + 0x58),
                                 *reinterpret_cast<const void* const*>(b + 0x58), static_cast<std::size_t>(count) * 8) != 0)
        return false;
    if (Count<Shared>(a + kOwnedList) != Count<Shared>(b + kOwnedList)) return false;
    if (a[0xC0] != b[0xC0]) return false;                                   // religion sub-modifier
    if (!SameBytes(a + 0xC8, b + 0xC8)) return false;                    // modifier types
    if (!SameStrings(a + 0xE0, b + 0xE0) || !SameStrings(a + 0xF8, b + 0xF8)) return false;  // pictures, icons
    return SameString(a + 0x110, b + 0x110) && SameString(a + 0x130, b + 0x130);
}

// The game's own steps for a copy the module recorded but could not take from the cache (out of memory there).
void* GameCopyAdd(void* sum, void** owned, const Key& key) {
    void* object = g_gameNew(kModifierSize);
    g_gameCopy(object, key.source);
    if (key.extra != nullptr) g_gameMerge(object, key.extra, &key.scale);
    *owned = object;
    return g_gameAdd(sum, owned);
}

void* SB_BmsAdd(void* sum, void** owned) {
    ThreadState* st = State();
    const LONG generation = g_generation;
    if (st->generation != generation) {
        DropCache(*st);
        Flush(*st);
        st->generation = generation;
    }
    ++st->adds;
    const bool known = *owned != nullptr && *owned == st->pending.made && st->pending.key.source != nullptr;
    if (!known) {
        if (*owned == st->pending.block) Unexpected();  // the placeholder without a recorded copy
        ++st->skips;
        if (g_verifyOnly || st->adds >= kFlushEvery) Flush(*st);
        return g_gameAdd(sum, owned);
    }
    const Key key = st->pending.key;
    st->pending.made = nullptr;
    st->pending.key = Key{nullptr, nullptr, 0};
    Shared shared{};
    try {
        shared = CachedCopy(*st, key);
    } catch (...) {
        ++st->skips;
        if (g_verifyOnly) return g_gameAdd(sum, owned);  // the game's fresh copy is in *owned
        return GameCopyAdd(sum, owned, key);
    }
    ++st->shared;
    if (g_verifyOnly) {
        ++st->verifications;
        if (!SameModifier(*owned, shared.object)) InterlockedIncrement64(&EU4SB_BuildingModifierShareStats.mismatches);
        Flush(*st);
        // *owned stays: the caller deletes the game's fresh copy.
    } else {
        *owned = nullptr;  // the placeholder: the caller then deletes nothing
        if (st->adds >= kFlushEvery) Flush(*st);
    }
    Append(static_cast<unsigned char*>(sum), shared);
    return g_addEntries(sum, shared.object);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_BuildingModifierShareStats;
    try {
        std::ostringstream out;
        out << "adds\tshared\tcopies_made\tleft_to_game\tverifications\tmismatches\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.skips << "\t" << s.verifications << "\t"
            << s.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\building_modifier_share.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_BuildingModifierShareStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallBuildingModifierShare(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_refCountVtable = host.data(sym::owned_ref_count_vtable);
    g_addEntries = host.function(sym::modifier_merge);
    g_emplace = host.function(sym::owned_modifier_emplace);
    Undo undo;
    host.redirect(g_copyA, sym::building_modifier_copy_a, &SB_BmsCopyA);
    undo.add(g_copyA);
    host.redirect(g_copyB, sym::building_modifier_copy_b, &SB_BmsCopyB);
    undo.add(g_copyB);
    host.redirect(g_merge, sym::building_modifier_merge, &SB_BmsMerge);
    undo.add(g_merge);
    host.redirect(g_add, sym::building_modifier_add, &SB_BmsAdd);
    undo.add(g_add);
    g_gameCopy = g_copyA.next_pointer();
    g_gameMerge = g_merge.next_pointer();
    g_gameAdd = g_add.next_pointer();
    g_gameNew = host.function(sym::game_operator_new);
    if (!g_verifyOnly) {
        host.redirect(g_newA, sym::building_modifier_new_a, &SB_BmsNew);
        undo.add(g_newA);
        host.redirect(g_newB, sym::building_modifier_new_b, &SB_BmsNew);
        undo.add(g_newB);
        g_gameNew = g_newA.next_pointer();
    }
    undo.keep();
    InterlockedExchange(&EU4SB_BuildingModifierShareStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_BuildingModifierShareStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows building_modifier_share writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "building_modifier_share: %s building modifiers (%s call sites of 0x95DCC0)",
        g_verifyOnly ? "sharing and checking" : "sharing", g_verifyOnly ? "four" : "six");
    return true;
}

void ReportBuildingModifierShare() {
    if (g_dir != nullptr) WriteFile();
}

// A save loaded or left: each thread drops its cached copies at its next add.
void NoteBuildingModifierShareSession() noexcept { InterlockedIncrement(&g_generation); }

}  // namespace sb
