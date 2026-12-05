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
// provided the skipped triggers only read game state. The detour checks that per call: every trigger of every
// entry must be one of the declared kinds whose Evaluate (vtable slot +0x30) only reads (has_dlc, has_global_flag,
// a bool game-rule trigger, and AND/OR/NOT whose children, at +0x08 with a count at +0x14, are such kinds too).
// Otherwise, or when an entry holds the id, the game's function runs.
//
// "verify" runs the game's function on every call it would answer and compares; "on" answers and compares every
// 1024th of them, and goes back to the game's function for good after a difference. A background thread writes
// reform_attr_filter.tsv (and the Evaluate RVAs of triggers that sent a call to the game,
// reform_attr_filter_triggers.tsv) to the data directory every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "reform_attr_core.hpp"

#include <sstream>
#include <string>

namespace {

struct Counters {
    volatile LONG64 calls, withEntries, answered, entryHasId, otherTrigger, verifications, mismatches;
    volatile LONG disabled;
};
Counters g_count = {};

constexpr int kOther = 32;
volatile LONG64 g_other[kOther] = {};  // Evaluate RVA in eu4.exe of a trigger kind not on the list
volatile LONG64 g_otherCount[kOther] = {};

anvil::HookOf<sym::reform_has_attribute> g_hook;
bool (*g_next)(void*, std::int32_t) = nullptr;
sb::ra::Layout g_layout;
std::uintptr_t g_leaf[3] = {};       // Evaluate of has_dlc, has_global_flag, the bool game-rule trigger
std::uintptr_t g_container[3] = {};  // Evaluate of AND, OR, NOT
std::uintptr_t g_imageBase = 0;
bool g_verifyOnly = false;
LONG64 g_sequence = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr int kMaxDepth = 8;

void Bump(volatile LONG64& counter) noexcept { counter = counter + 1; }  // approximate, no lock on the hot path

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

// Does evaluating this trigger only read game state? Kinds on the list, containers by their children.
bool ReadOnly(const unsigned char* trigger, int depth) noexcept {
    const auto* vtable = sb::ra::Read<const unsigned char*>(trigger, 0);
    const auto evaluate = sb::ra::Read<std::uintptr_t>(vtable, 0x30);
    for (std::uintptr_t leaf : g_leaf)
        if (evaluate == leaf) return true;
    for (std::uintptr_t container : g_container) {
        if (evaluate != container) continue;
        if (depth >= kMaxDepth) return false;
        const auto* children = sb::ra::Read<const unsigned char* const*>(trigger, 0x08);
        const std::int32_t n = sb::ra::Read<std::int32_t>(trigger, 0x14);
        for (std::int32_t i = 0; i < n; ++i)
            if (!ReadOnly(children[i], depth + 1)) return false;
        return true;
    }
    RecordOther(evaluate);
    return false;
}

// The answer without the entries' triggers, or -1 when the game's function has to run.
int Answer(const unsigned char* reform, std::int32_t id) noexcept {
    const std::int32_t n = sb::ra::Read<std::int32_t>(reform, g_layout.entryCount);
    const auto* entries = sb::ra::Read<const unsigned char* const*>(reform, g_layout.entries);
    for (std::int32_t i = 0; i < n; ++i) {
        const unsigned char* e = entries[i];
        if (sb::ra::InEither(e, g_layout, id)) {
            Bump(g_count.entryHasId);
            return -1;
        }
        const auto* list = sb::ra::Read<const unsigned char* const*>(e, g_layout.triggers);
        const std::int32_t t = sb::ra::Read<std::int32_t>(e, g_layout.triggerCount);
        for (std::int32_t k = 0; k < t; ++k) {
            if (!ReadOnly(list[k], 0)) {
                Bump(g_count.otherTrigger);
                return -1;
            }
        }
    }
    return sb::ra::InEither(reform, g_layout, id) ? 1 : 0;
}

bool Detour(void* reform, std::int32_t id) {
    Bump(g_count.calls);
    const auto* r = static_cast<const unsigned char*>(reform);
    // Without entries the game's function only probes the reform's own sets: nothing to skip.
    if (g_count.disabled != 0 || sb::ra::Read<std::int32_t>(r, g_layout.entryCount) <= 0) return g_next(reform, id);
    Bump(g_count.withEntries);
    const int answer = Answer(r, id);
    if (answer < 0) return g_next(reform, id);
    if (g_verifyOnly || (++g_sequence & 1023) == 0) {
        Bump(g_count.verifications);
        const bool game = g_next(reform, id);
        if (game != (answer == 1)) {
            InterlockedIncrement64(&g_count.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&g_count.disabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "reform_attr_filter: another answer than the game's; back to the game's function");
        }
        return game;
    }
    Bump(g_count.answered);
    return answer == 1;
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
        if (g_count.calls != written) {
            written = g_count.calls;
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
    g_leaf[0] = Address(host, sym::trigger_has_dlc_eval);
    g_leaf[1] = Address(host, sym::trigger_has_global_flag_eval);
    g_leaf[2] = Address(host, sym::trigger_end_game_tags_eval);
    g_container[0] = Address(host, sym::trigger_and_eval);
    g_container[1] = Address(host, sym::trigger_or_eval);
    g_container[2] = Address(host, sym::trigger_not_eval);
    g_imageBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    host.hook(g_hook, sym::reform_has_attribute, &Detour);
    g_next = g_hook.next_pointer();
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows reform_attr_filter writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, g_verifyOnly ? "reform_attr_filter: verify (the game's function answers, compared)"
                                     : "reform_attr_filter: on (entries whose triggers cannot change the answer are skipped)");
    return true;
}

}  // namespace sb
