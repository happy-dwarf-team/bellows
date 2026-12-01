// province_view_leak: deletes the province view's modifier items that the game builds and then drops.
//
// The province view's modifier list 0x13483B0 (view, modifiers, statics, triggered, with_box) fills three lists
// and, with with_box, the view's "modifiers" box with one item per modifier; each item owns a window. The view's
// update 0x13468D0 calls it on every update with with_box = false, only to compare the lists with the shown ones.
// Every item is built only when the box exists, except two (core cost, hostile attrition: the constructor
// 0x1342950 at province_view_item_call_a / _b): those are built either way and handed only to the box's append, its slot 0x260
// (province_view_item_add_a / _b), so without a box nobody holds them. Their windows stay in the GUI manager's
// registry and under the root render node, which the renderer walks every frame, so paused frames get slower
// the longer the province view is used (lab docs/ui-widget-leak-2026-12-01.md).
//
// The module redirects the two constructor calls to note each item built inside 0x13483B0 on this thread, hooks
// the box's append 0x163D9E0 to see which of them a box took, and, when 0x13483B0 returns, deletes the others
// through their own deleting destructor (vtable slot 0, flags 1), as the box's clear-and-delete 0x163D790 deletes the
// items it holds: the item's strings, then the list item base, which destroys the window through its slot
// 0x130. At that point the game holds the item in no register or variable (the function returned) and in no
// list (no box took it), so nothing can reach it after the delete. An item whose vtable is not the class's is
// left alone and counted.
//
// "verify" (setting province_view_leak_check) deletes nothing: it keeps up to kKept of the dropped items with a
// copy of their bytes and, every kCheckEvery calls, compares each with its copy under an exception guard. A
// difference (the game changed or freed an item nobody should hold) is a mismatch: the proof that no one uses
// them, in the game, without changing what the game does.
#include "../file_write.hpp"
#include "modules.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = calls of 0x13483B0, hits = items deleted (verify: items kept for the check), misses = items a box
// took, skips = dropped items left alone (another vtable, or more than kPerCall in one call), verifications =
// kept items compared (verify), mismatches = kept items the game changed or freed (verify), duplicateKeys = items
// a box took that were noted twice, mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ProvinceViewLeakStats = SB_STATS_INIT;
}

namespace {

constexpr std::size_t kItemBytes = 0xC0;   // the item's size, as its deleting destructor frees it
constexpr int kPerCall = 8;                // the function builds at most two; more is counted and left
constexpr std::size_t kKept = 256;         // verify: dropped items kept for the check
constexpr std::uint32_t kCheckEvery = 64;  // verify: calls between two checks

anvil::HookOf<sym::province_view_modifiers> g_entry;
anvil::HookOf<sym::list_box_add> g_add;
using Construct = void*(void* item, void* idler, void* text, void* tooltip, void* sprite);
anvil::FunctionHook<Construct> g_callA, g_callB;
const void* g_vtable = nullptr;
bool g_verifyOnly = false;

// The items built in the current call of 0x13483B0 on this thread (it runs on the main thread).
struct Call {
    int depth = 0;
    int count = 0;
    std::array<void*, kPerCall> items{};
    std::array<bool, kPerCall> taken{};
};
thread_local Call t_call;

struct Kept {
    void* item = nullptr;
    unsigned char bytes[kItemBytes];
};
Kept g_kept[kKept];  // verify: a ring of dropped items and their bytes when dropped
std::size_t g_keptNext = 0;
std::uint32_t g_calls = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

void WriteFile() {
    const sb::Stats& s = EU4SB_ProvinceViewLeakStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tdeleted_or_kept\ttaken_by_box\tleft\tchecked\tmismatches\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\province_view_leak.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const sb::Stats& s = EU4SB_ProvinceViewLeakStats;
        const LONG64 now = s.requests + s.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

bool Copy(void* out, const void* from, std::size_t size) noexcept {
    __try {
        std::memcpy(out, from, size);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

void Keep(void* item) noexcept {
    Kept& k = g_kept[g_keptNext];
    if (!Copy(k.bytes, item, kItemBytes)) {
        InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.skips);
        return;
    }
    k.item = item;  // the item it replaces stays leaked, as without the module
    g_keptNext = (g_keptNext + 1) % kKept;
    InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.hits);
}

void CheckKept() noexcept {
    unsigned char now[kItemBytes];
    for (Kept& k : g_kept) {
        if (k.item == nullptr) continue;
        InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.verifications);
        if (Copy(now, k.item, kItemBytes) && std::memcmp(now, k.bytes, kItemBytes) == 0) continue;
        if (InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.mismatches) <= 10)
            sb::Log(ANVIL_LOG_WARNING, "province_view_leak: a dropped item at %p changed or was freed", k.item);
        k.item = nullptr;  // counted once
    }
}

void Delete(void* item) noexcept {
    using Destructor = void*(void* self, unsigned flags);
    auto** vtable = *static_cast<Destructor***>(item);
    vtable[0](item, 1);
}

void* Note(void* item) noexcept {
    Call& c = t_call;
    if (c.depth == 0 || item == nullptr) return item;  // not inside 0x13483B0: cannot happen, the sites are in it
    if (c.count < kPerCall) {
        c.items[c.count] = item;
        c.taken[c.count] = false;
        ++c.count;
    } else {
        InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.skips);
    }
    return item;
}

void* ConstructA(void* item, void* idler, void* text, void* tooltip, void* sprite) noexcept {
    return Note(g_callA.next(item, idler, text, tooltip, sprite));
}

void* ConstructB(void* item, void* idler, void* text, void* tooltip, void* sprite) noexcept {
    return Note(g_callB.next(item, idler, text, tooltip, sprite));
}

void AddDetour(void* box, void* item, bool update) noexcept {
    Call& c = t_call;
    if (c.depth != 0) {
        for (int i = 0; i < c.count; ++i) {
            if (c.items[i] != item) continue;
            if (c.taken[i]) InterlockedIncrement64(&EU4SB_ProvinceViewLeakStats.duplicateKeys);
            c.taken[i] = true;
        }
    }
    g_add.next(box, item, update);
}

void EntryDetour(void* view, void* modifiers, void* statics, void* triggered, bool with_box) noexcept {
    Call& c = t_call;
    if (c.depth != 0) {  // not seen: the function does not call itself; leave a nested call alone
        g_entry.next(view, modifiers, statics, triggered, with_box);
        return;
    }
    c.depth = 1;
    c.count = 0;
    g_entry.next(view, modifiers, statics, triggered, with_box);
    c.depth = 0;
    sb::Stats& s = EU4SB_ProvinceViewLeakStats;
    InterlockedIncrement64(&s.requests);
    for (int i = 0; i < c.count; ++i) {
        void* item = c.items[i];
        if (c.taken[i]) {
            InterlockedIncrement64(&s.misses);
            continue;
        }
        if (*static_cast<const void* const*>(item) != g_vtable) {
            InterlockedIncrement64(&s.skips);
            continue;
        }
        if (g_verifyOnly) {
            Keep(item);
        } else {
            Delete(item);
            InterlockedIncrement64(&s.hits);
        }
    }
    c.count = 0;
    if (g_verifyOnly && ++g_calls % kCheckEvery == 0) CheckKept();
}

}  // namespace

namespace sb {

bool InstallProvinceViewLeak(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_vtable = host.address(sym::province_view_item_vtable);
    Undo undo;
    host.redirect(g_callA, sym::province_view_item_call_a, &ConstructA);
    undo.add(g_callA);
    host.redirect(g_callB, sym::province_view_item_call_b, &ConstructB);
    undo.add(g_callB);
    host.hook(g_add, sym::list_box_add, &AddDetour);
    undo.add(g_add);
    host.hook(g_entry, sym::province_view_modifiers, &EntryDetour);
    undo.add(g_entry);
    undo.keep();
    InterlockedExchange(&EU4SB_ProvinceViewLeakStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ProvinceViewLeakStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows province_view_leak writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "province_view_leak: %s the province view's dropped modifier items",
        g_verifyOnly ? "keeping and checking (deleting none of)" : "deleting");
    return true;
}

void ReportProvinceViewLeak() {
    if (g_verifyOnly) CheckKept();
    LogStats("province_view_leak", EU4SB_ProvinceViewLeakStats);
}

}  // namespace sb
