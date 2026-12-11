// modifier_add_calc_once (prototype, off by default): the add-province-modifier effect 0x60C230 recalculates the
// province's modifiers twice in a row (in 0x9F9DE0, then at 0x60C5CD) with only the rebel-faction step 0xA255D0 in
// between, which changes nothing the recalculation reads. The module leaves the second recalculation out when it
// provably repeats the first; modifier_add_calc_once_core.hpp has the argument and the guard.
//
// Changes:
//   hooks of the entries of 0x9F9500 (a province's modifier recalculation) and 0x327DC0 (a country's): per-thread
//   counts and the last province. Other modules hook them too; these hooks only count and call on.
//   a redirect of the call of 0x9F9DE0 (step 1): the counts before and after, and the record.
//   a redirect of the call of 0x9F9500 at 0x60C5CD (step 3): the record is consumed; the call is left out when it
//   matches.
//
// "verify" never leaves the call out: where the module would, it takes a digest of the block (province + 0x988)
// before and after the game's call and compares them (values, not heap addresses), and logs the first 16 differences
// with the province id. A background thread writes the counters every 5 s, and once more at exit, to
// modifier_add_calc_once.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "modifier_add_calc_once_core.hpp"

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = step-3 calls at 0x60C5CD, hits = calls left out ("on"), misses = calls the game ran because the record
// did not match, verifications = calls the module would have left out, compared ("verify"), mismatches = those whose
// block changed. mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ModifierAddCalcOnceStats = SB_STATS_INIT;
}

namespace {

namespace core = sb::add_calc_once;

anvil::HookOf<sym::province_calculate_modifier> g_provinceHook;
anvil::HookOf<sym::country_day_327dc0> g_countryHook;
anvil::FunctionHook<void(void*, const void*, std::int32_t, std::uint8_t, std::uint8_t)> g_addSite;
anvil::FunctionHook<void(void*)> g_recalcSite;
decltype(g_provinceHook.next_pointer()) g_province = nullptr;
decltype(g_countryHook.next_pointer()) g_country = nullptr;
void (*g_add)(void*, const void*, std::int32_t, std::uint8_t, std::uint8_t) = nullptr;
void (*g_recalc)(void*) = nullptr;

std::size_t g_provinceId = 0x20;
std::size_t g_block = 0x988;
bool g_verifyOnly = false;
volatile LONG g_logged = 0;
constexpr LONG kLogFirst = 16;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

thread_local core::Tracker t_tracker;
thread_local core::Digest* t_before = nullptr;  // allocated on the first check of the thread
thread_local core::Digest* t_after = nullptr;

void ProvinceDetour(void* province) {
    core::ProvinceCalc(t_tracker, province);
    g_province(province);
}

void CountryDetour(void* country, char* a2, std::uint8_t a3) {
    core::CountryCalc(t_tracker);
    g_country(country, a2, a3);
}

void AddDetour(void* province, const void* modifier, std::int32_t days, std::uint8_t a4, std::uint8_t a5) {
    const core::Mark before = core::BeforeAdd(t_tracker);
    g_add(province, modifier, days, a4, a5);
    core::AfterAdd(t_tracker, province, before);
}

// "verify": the game's call between two digests of the block.
void CheckedRecalc(void* province) {
    const auto* block = static_cast<const unsigned char*>(province) + g_block;
    bool taken = false;
    try {
        if (t_before == nullptr) t_before = new core::Digest();
        if (t_after == nullptr) t_after = new core::Digest();
        t_before->Take(block);
        taken = true;
    } catch (...) {
    }
    g_recalc(province);
    if (!taken) {
        InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.misses);
        return;
    }
    std::size_t differs = SIZE_MAX;
    try {
        t_after->Take(block);
        differs = t_before->FirstDifference(*t_after);
    } catch (...) {
        InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.misses);
        return;
    }
    InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.verifications);
    if (differs == SIZE_MAX) return;
    InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.mismatches);
    if (InterlockedIncrement(&g_logged) <= kLogFirst) {
        std::int32_t id = 0;
        std::memcpy(&id, static_cast<const unsigned char*>(province) + g_provinceId, sizeof(id));
        sb::Log(ANVIL_LOG_WARNING,
                "modifier_add_calc_once: province %d: the repeated recalculation changed the block at +0x%zX",
                static_cast<int>(id), differs);
    }
}

void RecalcDetour(void* province) {
    InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.requests);
    if (!core::Claim(t_tracker, province)) {
        InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.misses);
        g_recalc(province);
        return;
    }
    if (g_verifyOnly) {
        CheckedRecalc(province);
        return;
    }
    InterlockedIncrement64(&EU4SB_ModifierAddCalcOnceStats.hits);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ModifierAddCalcOnceStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tskips\tran\tcomparisons\tmismatches\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.verifications << "\t" << s.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\modifier_add_calc_once.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ModifierAddCalcOnceStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallModifierAddCalcOnce(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_provinceId = static_cast<std::size_t>(host.value(sym::province_calculate_modifier, "province_id_offset"));
    g_block = static_cast<std::size_t>(host.value(sym::province_calculate_modifier, "block_offset"));
    Undo undo;
    host.hook(g_provinceHook, sym::province_calculate_modifier, &ProvinceDetour);
    undo.add(g_provinceHook);
    g_province = g_provinceHook.next_pointer();
    host.hook(g_countryHook, sym::country_day_327dc0, &CountryDetour);
    undo.add(g_countryHook);
    g_country = g_countryHook.next_pointer();
    host.redirect(g_recalcSite, sym::modifier_add_calc_once_recalc_call, &RecalcDetour);
    undo.add(g_recalcSite);
    g_recalc = g_recalcSite.next_pointer();
    // Last: until it is in place no record is made, so every step 3 stays the game's.
    host.redirect(g_addSite, sym::modifier_add_calc_once_add_call, &AddDetour);
    undo.add(g_addSite);
    g_add = g_addSite.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ModifierAddCalcOnceStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ModifierAddCalcOnceStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows modifier_add_calc_once writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "modifier_add_calc_once: %s the repeated province modifier recalculation of 0x60C230",
        g_verifyOnly ? "checking" : "leaving out");
    return true;
}

void ReportModifierAddCalcOnce() {
    if (g_dir != nullptr) WriteFile();
}

}  // namespace sb
