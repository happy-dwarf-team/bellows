// reform_attr_filter (prototype, off by default): answers the reform attribute test 0x7A6020 without evaluating
// the triggers of conditional entries that cannot change the answer.
//
// 0x7A6020 answers whether one government reform has an attribute id (the `has_government_attribute` trigger
// 0xD135C0 asks it for each reform of a country's stack). When the reform has conditional entries (a count at
// +0x5BC, pointers at +0x5B0) and every entry of the game's DLC list at the first `lea` passes, it sets up a
// trigger scope of about 0x100 bytes on its stack and, for each entry, evaluates the entry's trigger list
// (+0x2A8, count +0x2B4, virtual call +0x30) and only then probes the entry's two id sets (+0x500, +0x580); a hit
// answers true. After the loop, or without entries, it probes the reform's own two sets at the same offsets.
//
// An entry whose sets do not hold the id cannot make the answer true, whatever its triggers say. When no entry
// holds the id, the answer is the reform's own sets, and the scope and every trigger evaluation can be skipped,
// provided the skipped triggers only read game state. sb::ra::Answer (reform_attr_core.hpp) checks that per call:
// every trigger of every entry must be one of the declared kinds whose Evaluate (vtable slot +0x30) only reads
// (has_dlc, has_global_flag, a bool game-rule trigger, and AND/OR/NOT whose children are such kinds too).
// Otherwise, or when an entry holds the id, the game's function runs.
//
// One innermost hook (Anvil 1.28.0): other plugins' hooks of 0x7A6020, a function-time probe among them, still see
// every call and the module's time. "verify" never answers: it runs the game's function on every call the module
// would answer, compares, and counts (reform_attr_filter.tsv and the Evaluate RVAs of triggers that sent a call to
// the game, reform_attr_filter_triggers.tsv, every 5 s and at exit). "on" counts nothing on its path (a shared
// counter on a function called 60-90 million times a year would cost what the module saves): it compares one call
// in 1024 of each thread with the game's function and goes back to the game's function for good after a difference.
#include "modules.hpp"
#include "../file_write.hpp"
#include "reform_attr_core.hpp"

#include <sstream>
#include <string>

namespace {

using TestFn = bool (*)(void* reform, std::int32_t id);

struct Counters {  // "verify" counts all; "on" only its sampled comparisons
    volatile LONG64 calls, withEntries, answered, entryHasId, otherTrigger, verifications, mismatches;
    volatile LONG disabled;
};
Counters g_count = {};

constexpr int kOther = 32;
volatile LONG64 g_other[kOther] = {};  // Evaluate RVA in eu4.exe of a trigger kind not on the list
volatile LONG64 g_otherCount[kOther] = {};

TestFn g_next = nullptr;
anvil::Change g_change;
sb::ra::Layout g_layout;
sb::ra::Kinds g_kinds;
std::uintptr_t g_imageBase = 0;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

void Bump(volatile LONG64& counter) noexcept { InterlockedIncrement64(&counter); }

void RecordOther(std::uintptr_t evaluate) noexcept {
    const auto rva = static_cast<LONG64>(evaluate - g_imageBase);
    for (int i = 0; i < kOther; ++i) {
        LONG64 seen = g_other[i];
        if (seen == 0) seen = InterlockedCompareExchange64(&g_other[i], rva, 0);
        if (seen == 0 || seen == rva) {
            InterlockedIncrement64(&g_otherCount[i]);
            return;
        }
    }
}

const auto kNoRecord = [](std::uintptr_t) noexcept {};

// "on": answers where the entries cannot change the answer; no shared write on the way.
bool SB_ReformHasAttribute(void* reform, std::int32_t id) {
    const auto* r = static_cast<const unsigned char*>(reform);
    // Without entries the game's function only probes the reform's own sets: nothing to skip.
    if (sb::ra::Read<std::int32_t>(r, g_layout.entryCount) <= 0 || g_count.disabled != 0) return g_next(reform, id);
    sb::ra::Why why;
    const int answer = sb::ra::Answer(r, g_layout, g_kinds, id, why, kNoRecord);
    if (answer < 0) return g_next(reform, id);
    thread_local unsigned sequence = 0;
    if ((++sequence & 1023) == 0) {
        Bump(g_count.verifications);
        const bool game = g_next(reform, id);
        if (game != (answer == 1)) {
            Bump(g_count.mismatches);
            if (InterlockedExchange(&g_count.disabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "reform_attr_filter: another answer than the game's; back to the game's function");
        }
        return game;
    }
    return answer == 1;
}

// "verify": the game's function answers every call; the module's answer is compared where it would give one.
bool SB_ReformHasAttributeVerify(void* reform, std::int32_t id) {
    Bump(g_count.calls);
    const auto* r = static_cast<const unsigned char*>(reform);
    if (sb::ra::Read<std::int32_t>(r, g_layout.entryCount) <= 0) return g_next(reform, id);
    Bump(g_count.withEntries);
    sb::ra::Why why;
    const int answer = sb::ra::Answer(r, g_layout, g_kinds, id, why, RecordOther);
    const bool game = g_next(reform, id);
    if (why == sb::ra::Why::EntryHasId) Bump(g_count.entryHasId);
    if (why == sb::ra::Why::OtherTrigger) Bump(g_count.otherTrigger);
    if (answer >= 0) {
        Bump(g_count.answered);
        Bump(g_count.verifications);
        if (game != (answer == 1)) Bump(g_count.mismatches);
    }
    return game;
}

void WriteFiles() {
    try {
        std::ostringstream out;
        out << "mode\tcalls\twith_entries\tanswered\tentry_has_id\tother_trigger\tverifications\tmismatches\tdisabled\n"
            << (g_verifyOnly ? 2 : 1) << "\t" << g_count.calls << "\t" << g_count.withEntries << "\t" << g_count.answered
            << "\t" << g_count.entryHasId << "\t" << g_count.otherTrigger << "\t" << g_count.verifications << "\t"
            << g_count.mismatches << "\t" << g_count.disabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\reform_attr_filter.tsv", out.str());
        std::ostringstream v;
        v << "evaluate_rva\ttriggers\n";
        for (int i = 0; i < kOther && g_other[i] != 0; ++i)
            v << "0x" << std::hex << std::uppercase << g_other[i] << std::dec << "\t" << g_otherCount[i] << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\reform_attr_filter_triggers.tsv", v.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = g_count.calls + g_count.verifications;
        if (now != written) {
            written = now;
            WriteFiles();
        }
    }
}

std::int32_t Value(anvil::Host& host, const char* name) {
    return static_cast<std::int32_t>(host.value(sym::reform_has_attribute, name));
}

template <class Symbol> std::uintptr_t Address(anvil::Host& host, const Symbol& symbol) {
    return reinterpret_cast<std::uintptr_t>(host.address(symbol));
}

}  // namespace

namespace sb {

void ReportReformAttrFilter() {
    if (g_dir != nullptr) WriteFiles();
}

bool InstallReformAttrFilter(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_verifyOnly = mode == Mode::Verify;
    g_layout.entryCount = static_cast<std::size_t>(Value(host, "entry_count"));
    g_layout.entries = static_cast<std::size_t>(Value(host, "entries"));
    g_layout.triggers = static_cast<std::size_t>(Value(host, "triggers"));
    g_layout.triggerCount = static_cast<std::size_t>(Value(host, "trigger_count"));
    g_layout.a = {static_cast<std::size_t>(Value(host, "set_a_buckets")), static_cast<std::size_t>(Value(host, "set_a_mask")),
                  static_cast<std::size_t>(Value(host, "set_a_head"))};
    g_layout.b = {static_cast<std::size_t>(Value(host, "set_b_buckets")), static_cast<std::size_t>(Value(host, "set_b_mask")),
                  static_cast<std::size_t>(Value(host, "set_b_head"))};
    g_kinds.leaf[0] = Address(host, sym::trigger_has_dlc_eval);
    g_kinds.leaf[1] = Address(host, sym::trigger_has_global_flag_eval);
    g_kinds.leaf[2] = Address(host, sym::trigger_end_game_tags_eval);
    g_kinds.container[0] = Address(host, sym::trigger_and_eval);
    g_kinds.container[1] = Address(host, sym::trigger_or_eval);
    g_kinds.container[2] = Address(host, sym::trigger_not_eval);
    g_imageBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(
        host.self(), sym::reform_has_attribute.id,
        reinterpret_cast<void*>(g_verifyOnly ? &SB_ReformHasAttributeVerify : &SB_ReformHasAttribute),
        reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost reform_has_attribute refused");
    g_change = anvil::Change(handle);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows reform_attr_filter writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, g_verifyOnly ? "reform_attr_filter: checking the reform attribute test (innermost hook)"
                                     : "reform_attr_filter: answering the reform attribute test (innermost hook)");
    return true;
}

}  // namespace sb
