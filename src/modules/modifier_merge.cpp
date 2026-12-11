// modifier_merge (on by default): the game's modifier-list merge 0x8EA420 and its twin 0x8EA730, which subtracts,
// without the game's linear scan per entry (lab docs: docs/simulation-profile.md, "Tick miesięczny"; the loop in
// modifier_merge_core.hpp).
//
// The hooks take every call the module covers. A call whose scans would compare many entries (the monthly ranking of
// the countries counts every fleet's cannons, which adds the country's dense list of about 700 modifiers to the fleet's
// list) runs MergeFast, with an index of the destination's ids; every other call runs MergeScan, the game's loop with
// its scan eight entries per step. Both work on the game's list, growing it with the game's operator new and the
// list's own release call exactly where the game would, then record the source in the list's vector of sources the
// way 0x8EA420 and 0x8EA730 end. A null list, a negative source id, a dense destination whose buffer cannot hold the
// static slots, and a list merged into itself go to the game's function.
//
// 0x8EA730 is hooked only in "verify": in the saves measured it was called 24 times, each with an empty source, so its
// code has no proof from the game yet. "on" leaves it to the game.
//
// "verify" never changes a list: the game's function runs, and the module's merge runs on a copy, which must end
// with the same entries, count and capacity. "on" checks every 1024th call of a thread the same way (the game's
// function on the real list, the module's on the copy) and goes back to the game's functions for good after a
// mismatch. modifier_merge_dense (a value of the Default and M&T profiles) also sends dense lists merged into dense
// lists to MergeDense, with the same check. Per-call counters are per thread (the merges run millions of times a
// month on every simulation thread). A background thread writes the counters every 5 s to modifier_merge.tsv in the
// data directory, because the game is usually closed without a clean exit.
#include "modules.hpp"
#include "../file_write.hpp"
#include "modifier_merge_core.hpp"

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = calls of both hooks, hits = calls merged by MergeFast, skips = calls with a null list or a null source
// buffer, misses = calls left to the game's function for a negative source id or a dense destination with a short
// buffer (not_covered in the file; a list merged into itself and calls after the module turned itself off are in
// requests only), verifications = calls compared with the game's function, mismatches = comparisons that differed,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify. The per-thread counts (requests, hits, skips)
// reach this struct every 4096 calls of a thread.
__declspec(dllexport) sb::Stats EU4SB_ModifierMergeStats = SB_STATS_INIT;
}

namespace {

using MergeFn = void* (*)(void* dest, void* src);
using NewFn = void* (*)(std::size_t size);
using EmplaceFn = void* (*)(void* vector, void* where, void** value);

constexpr std::int64_t kMinScanWork = 4096;  // compared entries from which the index beats the scan
constexpr std::size_t kModSourcesEnd = 0x40;  // std::vector<list*> of merged sources at +0x38
constexpr std::size_t kModSourcesCap = 0x48;
constexpr std::size_t kModRelease = 0x50;     // object whose vtable slot 2 releases the entry buffer
constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::HookOf<sym::modifier_merge> g_hook;
anvil::HookOf<sym::modifier_subtract> g_subtractHook;
MergeFn g_next[2] = {nullptr, nullptr};  // [kSub]: 0x8EA420, 0x8EA730
NewFn g_new = nullptr;
EmplaceFn g_emplace = nullptr;
bool g_verifyOnly = false;
bool g_subtract = false;  // the 0x8EA730 hook is in ("verify" only)
thread_local sb::ModIndex* t_index = nullptr;
// Time of the MergeFast calls: in the game's function (verify, checks) and in MergeFast on the real list.
volatile LONG64 g_gameTicks = 0, g_fastTicks = 0;
// Calls MergeFastApplies refused (they run MergeScan), and the first refused source id and destination slot id seen.
volatile LONG64 g_refusedSource = 0, g_refusedDense = 0, g_refusedEmpty = 0;
volatile LONG g_firstSourceId = 0, g_firstSlotId = 0;
// MergeScan: checked calls and the game's time on them; every 1024th call of a thread (offset by 512) timed on the
// real list. Per call, game_ms / checks against fast_ms / samples.
volatile LONG64 g_scanChecks = 0, g_scanGameTicks = 0, g_scanSamples = 0, g_scanFastTicks = 0;
volatile LONG64 g_leftNegative = 0, g_leftShortDense = 0;
std::wstring* g_dir = nullptr;
// modifier_merge_dense: dense lists into dense lists with MergeDense. Its calls count in requests, verifications and
// mismatches as well as here.
bool g_dense = false;
volatile LONG64 g_denseHits = 0, g_denseTicks = 0, g_denseVerifications = 0, g_denseMismatches = 0;
// Flushed per-thread counts that have no place in sb::Stats.
volatile LONG64 g_scanHits = 0, g_subtracts = 0;

struct ThreadCounters {
    LONG64 calls = 0, hits = 0, skips = 0, scans = 0, subtracts = 0;
    std::uint32_t sequence = 0;  // not flushed: picks the checked and the timed calls
};
thread_local ThreadCounters t_counters;

void Flush(ThreadCounters& c) {
    InterlockedExchangeAdd64(&EU4SB_ModifierMergeStats.requests, c.calls);
    InterlockedExchangeAdd64(&EU4SB_ModifierMergeStats.hits, c.hits);
    InterlockedExchangeAdd64(&EU4SB_ModifierMergeStats.skips, c.skips);
    InterlockedExchangeAdd64(&g_scanHits, c.scans);
    InterlockedExchangeAdd64(&g_subtracts, c.subtracts);
    c.calls = c.hits = c.skips = c.scans = c.subtracts = 0;
}

// A destination list in game memory.
struct GameModList {
    unsigned char* base;

    bool dense() const { return sb::Read<std::uint8_t>(base, sb::kModDense) != 0; }
    std::int32_t* entries() const { return sb::Read<std::int32_t*>(base, sb::kModEntries); }
    std::int32_t count() const { return sb::Read<std::int32_t>(base, sb::kModCount); }
    std::int32_t capacity() const { return sb::Read<std::int32_t>(base, sb::kModCapacity); }
    void set_count(std::int32_t c) const { std::memcpy(base + sb::kModCount, &c, sizeof c); }
    // As 0x8EA420 and 0x8EA730: allocate, copy the entries, release the old buffer through the list, then store.
    void grow(std::int32_t cap) const {
        // 8 * the zero-extended capacity, as the game computes it (it cannot overflow 64 bits).
        auto* fresh = static_cast<std::int32_t*>(g_new(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cap)) * 8));
        const std::int32_t n = count();
        if (n > 0) std::memcpy(fresh, entries(), static_cast<std::size_t>(n) * 8);
        unsigned char* holder = base + kModRelease;
        const auto* vtable = sb::Read<void* const*>(holder, 0);
        reinterpret_cast<void (*)(void*)>(vtable[2])(holder);
        std::memcpy(base + sb::kModEntries, &fresh, sizeof fresh);
        std::memcpy(base + sb::kModCapacity, &cap, sizeof cap);
    }
};

sb::ModIndex& Index() {
    if (t_index == nullptr) t_index = new sb::ModIndex;  // one per thread, for the process
    return *t_index;
}

// The end of 0x8EA420 and 0x8EA730: push the source into the list's vector of merged sources.
void RecordSource(unsigned char* dest, void* src) {
    auto* end = sb::Read<void**>(dest, kModSourcesEnd);
    if (end != sb::Read<void**>(dest, kModSourcesCap)) {
        *end = src;
        ++end;
        std::memcpy(dest + kModSourcesEnd, &end, sizeof end);
    } else {
        void* value = src;
        g_emplace(dest + 0x38, end, &value);
    }
}

sb::VectorModList Copy(const GameModList& list) {
    sb::VectorModList copy;
    copy.is_dense = list.dense();
    copy.n = list.count();
    copy.data.assign(2 * static_cast<std::size_t>(list.capacity()), 0);
    if (list.capacity() > 0) std::memcpy(copy.data.data(), list.entries(), copy.data.size() * 4);
    return copy;
}

bool SameAs(const GameModList& list, const sb::VectorModList& copy) {
    if (list.count() != copy.n || list.capacity() != copy.capacity()) return false;
    return copy.n == 0 || std::memcmp(list.entries(), copy.data.data(), static_cast<std::size_t>(copy.n) * 8) == 0;
}

void Disable(const char* what) {
    if (!g_verifyOnly && InterlockedExchange(&EU4SB_ModifierMergeStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "modifier_merge: %s differed from the game's; back to the game's functions", what);
}

// A checked call: the module's merge on a copy (merge(copy)), then the game's function on the real list, which must
// end the same. *gameTicks gets the game's time. Returns false when the copy failed (the call is then the game's,
// unchecked); *result is the game's return value.
template <bool kSub, class Merge>
bool Checked(const GameModList& list, void* destPtr, void* srcPtr, Merge&& merge, volatile LONG64* gameTicks, void** result,
             bool* same) {
    sb::VectorModList copy;
    try {
        copy = Copy(list);
        merge(copy);
    } catch (...) {
        ++t_counters.skips;
        *result = g_next[kSub](destPtr, srcPtr);
        return false;
    }
    const LONG64 start = sb::Ticks();
    *result = g_next[kSub](destPtr, srcPtr);
    InterlockedExchangeAdd64(gameTicks, sb::Ticks() - start);
    InterlockedIncrement64(&EU4SB_ModifierMergeStats.verifications);
    *same = SameAs(list, copy);
    if (!*same) InterlockedIncrement64(&EU4SB_ModifierMergeStats.mismatches);
    return true;
}

// A dense list into a dense list (modifier_merge_dense): MergeDense on the game's list, checked like the others.
template <bool kSub> void* DenseMerge(const GameModList& list, void* destPtr, void* srcPtr, const sb::ModSource& src, bool check) {
    if (check) {
        void* result = nullptr;
        bool same = true;
        if (Checked<kSub>(list, destPtr, srcPtr, [&](sb::VectorModList& copy) { sb::MergeDense<kSub>(copy, src); },
                          &g_gameTicks, &result, &same)) {
            InterlockedIncrement64(&g_denseVerifications);
            if (!same) {
                InterlockedIncrement64(&g_denseMismatches);
                Disable("a dense merge");
            }
        }
        return result;
    }
    const LONG64 start = sb::Ticks();
    sb::MergeDense<kSub>(list, src);
    RecordSource(static_cast<unsigned char*>(destPtr), srcPtr);
    InterlockedExchangeAdd64(&g_denseTicks, sb::Ticks() - start);
    InterlockedIncrement64(&g_denseHits);
    return destPtr;
}

// MergeFast with the thread's index: false (nothing changed) when the index cannot be had.
template <bool kSub> bool IndexMerge(const GameModList& list, void* destPtr, void* srcPtr, const sb::ModSource& src, bool check,
                                     void** result) {
    sb::ModIndex* index = nullptr;
    try {
        index = &Index();
    } catch (...) {
        return false;
    }
    if (check) {
        bool same = true;
        if (Checked<kSub>(list, destPtr, srcPtr, [&](sb::VectorModList& copy) { sb::MergeFast<kSub>(copy, src, *index); },
                          &g_gameTicks, result, &same) &&
            !same)
            Disable("a merge");
        return true;
    }
    const LONG64 start = sb::Ticks();
    sb::MergeFast<kSub>(list, src, *index);
    RecordSource(static_cast<unsigned char*>(destPtr), srcPtr);
    InterlockedExchangeAdd64(&g_fastTicks, sb::Ticks() - start);
    ++t_counters.hits;
    *result = destPtr;
    return true;
}

void CountRefused(const GameModList& list, const sb::ModSource& src) {
    std::int32_t badSource = 0, badSlot = 0;
    if (src.count <= 0) {
        InterlockedIncrement64(&g_refusedEmpty);
    } else if (sb::FirstUncoveredId(src, &badSource)) {
        InterlockedIncrement64(&g_refusedSource);
        InterlockedCompareExchange(&g_firstSourceId, badSource, 0);
    } else {
        InterlockedIncrement64(&g_refusedDense);
        if (sb::FirstDynamicStaticSlot(list, &badSlot)) InterlockedCompareExchange(&g_firstSlotId, badSlot, 0);
    }
}

template <bool kSub> void* Merge(void* destPtr, void* srcPtr) {
    ThreadCounters& c = t_counters;
    if (++c.calls >= kFlushEvery) Flush(c);
    if constexpr (kSub) ++c.subtracts;
    // A null list is the caller's (anvil#426: a country's modifier source left null, likely by a mod); the game's
    // function faults on it too, so the fault and the crash report stay the game's.
    if (destPtr == nullptr || srcPtr == nullptr) {
        ++c.skips;
        return g_next[kSub](destPtr, srcPtr);
    }
    if (destPtr == srcPtr || EU4SB_ModifierMergeStats.cacheDisabled != 0) return g_next[kSub](destPtr, srcPtr);
    const auto* srcBase = static_cast<const unsigned char*>(srcPtr);
    const sb::ModSource src{sb::Read<std::uint8_t>(srcBase, sb::kModDense) != 0,
                            sb::Read<const std::int32_t*>(srcBase, sb::kModEntries),
                            sb::Read<std::int32_t>(srcBase, sb::kModCount)};
    const GameModList list{static_cast<unsigned char*>(destPtr)};
    const std::uint32_t sequence = ++c.sequence;
    const bool check = g_verifyOnly || (sequence & 1023) == 0;
    if (g_dense && src.dense && list.dense() && sb::MergeDenseApplies(list, src)) return DenseMerge<kSub>(list, destPtr, srcPtr, src, check);
    if (src.entries == nullptr) {  // the game's function reads it, not Bellows
        ++c.skips;
        return g_next[kSub](destPtr, srcPtr);
    }
    const bool dense = list.dense();
    if (dense && list.capacity() < sb::kModStaticEnd) {  // an in-place add could land past the buffer: the game's
        InterlockedIncrement64(&EU4SB_ModifierMergeStats.misses);
        InterlockedIncrement64(&g_leftShortDense);
        return g_next[kSub](destPtr, srcPtr);
    }
    const sb::ModSurvey survey = sb::Survey(list, src);
    if (survey.negative) {  // into a dense list the game writes before the buffer; the write stays the game's
        InterlockedIncrement64(&EU4SB_ModifierMergeStats.misses);
        InterlockedIncrement64(&g_leftNegative);
        return g_next[kSub](destPtr, srcPtr);
    }
    if (sb::SurveyWork(list, survey) >= kMinScanWork) {
        if (sb::MergeFastApplies(list, src)) {
            void* result = nullptr;
            if (IndexMerge<kSub>(list, destPtr, srcPtr, src, check, &result)) return result;
        } else {
            CountRefused(list, src);
        }
    }
    if (check) {
        void* result = nullptr;
        bool same = true;
        if (Checked<kSub>(list, destPtr, srcPtr, [&](sb::VectorModList& copy) { sb::MergeScan<kSub>(copy, src, survey.scanned); },
                          &g_scanGameTicks, &result, &same)) {
            InterlockedIncrement64(&g_scanChecks);
            if (!same) Disable("a small merge");
        }
        return result;
    }
    const bool timed = (sequence & 1023) == 512;
    const LONG64 start = timed ? sb::Ticks() : 0;
    sb::MergeScan<kSub>(list, src, survey.scanned);
    RecordSource(static_cast<unsigned char*>(destPtr), srcPtr);
    if (timed) {
        InterlockedExchangeAdd64(&g_scanFastTicks, sb::Ticks() - start);
        InterlockedIncrement64(&g_scanSamples);
    }
    ++c.scans;
    return destPtr;
}

void* Detour(void* destPtr, void* srcPtr) { return Merge<false>(destPtr, srcPtr); }
void* SubtractDetour(void* destPtr, void* srcPtr) { return Merge<true>(destPtr, srcPtr); }

void WriteFile() {
    const sb::Stats& s = EU4SB_ModifierMergeStats;
    try {
        const std::wstring path = *g_dir + L"\\modifier_merge.tsv";
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\trequests\thits\tskips\tverifications\tmismatches\tdisabled\tgame_ms\tfast_ms\tnot_covered"
               "\trefused_source\trefused_dense\trefused_empty\tfirst_source_id\tfirst_slot_id"
               "\tdense\tdense_hits\tdense_verifications\tdense_mismatches\tdense_ms"
               "\tscan_hits\tscan_checks\tscan_game_ms\tscan_samples\tscan_fast_ms\tsubtracts\tsubtract_hook"
               "\tleft_negative\tleft_short_dense\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_gameTicks * ms << "\t"
            << g_fastTicks * ms << "\t" << s.misses << "\t" << g_refusedSource << "\t" << g_refusedDense << "\t"
            << g_refusedEmpty << "\t" << g_firstSourceId << "\t" << g_firstSlotId << "\t" << (g_dense ? 1 : 0) << "\t"
            << g_denseHits << "\t" << g_denseVerifications << "\t" << g_denseMismatches << "\t" << g_denseTicks * ms
            << "\t" << g_scanHits << "\t" << g_scanChecks << "\t" << g_scanGameTicks * ms << "\t" << g_scanSamples
            << "\t" << g_scanFastTicks * ms << "\t" << g_subtracts << "\t" << (g_subtract ? 1 : 0) << "\t"
            << g_leftNegative << "\t" << g_leftShortDense << "\n";
        sb::ReplaceFileWith(path, out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ModifierMergeStats.requests + EU4SB_ModifierMergeStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

void SetModifierMergeDense(bool on) { g_dense = on; }

bool InstallModifierMerge(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_new = host.function(sym::game_operator_new);
    g_emplace = host.function(sym::pointer_vector_emplace);
    host.hook(g_hook, sym::modifier_merge, &Detour);
    g_next[0] = g_hook.next_pointer();
    // The subtraction, in "verify" only (the comment at the top); the addition works without it.
    if (g_verifyOnly) {
        try {
            host.hook(g_subtractHook, sym::modifier_subtract, &SubtractDetour);
            g_next[1] = g_subtractHook.next_pointer();
            g_subtract = true;
        } catch (...) {
            Log(ANVIL_LOG_WARNING, "modifier_merge: the subtraction stays the game's (its hook was refused)");
        }
    }
    InterlockedExchange(&EU4SB_ModifierMergeStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ModifierMergeStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows modifier_merge writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "modifier_merge: %s modifier merges%s%s", g_verifyOnly ? "verifying" : "speeding up",
        g_subtract ? " and subtractions" : "", g_dense ? ", dense merges eight entries at a time" : "");
    // The value lookup 0x8E6BD0 (a prototype, off unless modifier_value_scan is on) shares the switch and the
    // check; the merge works without it.
    try {
        InstallModifierLookup(host, mode);
    } catch (...) {
        Log(ANVIL_LOG_WARNING, "modifier_merge: the value lookup stays the game's (its hook was refused)");
    }
    return true;
}

void ReportModifierMerge() {
    Flush(t_counters);  // the reporting thread's own; the others flush as they run
    LogStats("modifier_merge", EU4SB_ModifierMergeStats);
    ReportModifierLookup();
    bench::SetCounters("modifier_merge", EU4SB_ModifierMergeStats);
}

}  // namespace sb
