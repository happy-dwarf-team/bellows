// country_flag_scan (prototype, off by default): the country flag test 0xC49DC0 (has_country_flag) with an SSE2
// search of the country's flag ids.
//
// 0xC49DC0 reads the scope's country tag (+0x44, or +0x2C when the byte at +0x4B is 0); an invalid tag (top byte 0)
// logs a script error and answers false. Otherwise it asks the trigger for the flag id (vtable +0x80, 0xC49790) and
// searches the country's two vectors of 16-bit ids (+0x280..+0x288, then +0x300..+0x308) one id at a time, stopping
// at the first match. Flags accumulate over a game: on a late Anbennar save a country holds a median of 24 and up to
// 79, and a test that finds nothing reads all of them.
//
// The module replaces the whole function for a valid tag. The flag id: when the trigger's getter is 0xC49790 and the
// trigger has no scope-suffix name (+0x80 == 0), the getter returns the id at +0x68 and does nothing else, so the
// module reads it there; any other trigger calls the getter through its vtable, as the game does. The search: a
// vector shorter than 8 ids is searched one id at a time, as the game does; from 8 ids on, 8 per SSE2 compare
// (country_flag_scan_core.hpp). The answer is the same bool. An invalid tag, a null country database, list or
// country go to the game's function, which does what the game does with them.
//
// One innermost hook (Anvil 1.28.0): other plugins' hooks of 0xC49DC0 still see every call. "verify" never answers:
// the game's function runs and its answer is compared with the module's, and country_flag_scan.tsv gets the
// counters every 5 s, country_flag_scan_lengths.tsv the verified calls by vector length. "on" counts nothing: a shared counter would cost more than the search saves.
#include "modules.hpp"
#include "../file_write.hpp"
#include "country_flag_scan_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls the module answers (valid tag, country found), verifications and mismatches of
// those (verify only), skips = calls left to the game. mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_CountryFlagScanStats = SB_STATS_INIT;
}

namespace {

using TestFn = bool (*)(void* trigger, void* scope);
using GetterFn = std::uint16_t (*)(void* trigger, void* scope);

TestFn g_next = nullptr;
anvil::Change g_change;
const void* g_getter = nullptr;                       // 0xC49790
const unsigned char* const* g_countryDb = nullptr;    // the object whose +country_list is the country array
std::size_t g_countryList = 0x118;
std::size_t g_tagSwitch = 0x4B, g_tag = 0x44, g_tagAlt = 0x2C, g_getterSlot = 0x80;
std::size_t g_flagId = 0x68, g_dynamicSize = 0x80;
sb::cfs::Layout g_layout;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
// Verify only: answerable calls by the length of the first vector and the game's answer, and by the length of the
// second vector (country_flag_scan_lengths.tsv).
LONG64 g_lengthMiss[sb::cfs::kLengthBuckets] = {};
LONG64 g_lengthHit[sb::cfs::kLengthBuckets] = {};
LONG64 g_secondLength[sb::cfs::kLengthBuckets] = {};
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

// The country of a scope with a valid tag, or nullptr when the game's function should answer.
inline const unsigned char* ScopeCountry(void* scope) noexcept {
    const std::size_t at = At<std::uint8_t>(scope, g_tagSwitch) != 0 ? g_tag : g_tagAlt;
    const std::uint64_t tag = At<std::uint64_t>(scope, at);
    if ((tag >> 56) == 0) return nullptr;
    const std::int16_t index = static_cast<std::int16_t>(tag >> 32);
    const unsigned char* db = *g_countryDb;
    if (db == nullptr || index < 0) return nullptr;
    auto* const* list = At<const unsigned char* const*>(db, g_countryList);
    return list != nullptr ? list[index] : nullptr;
}

inline std::uint16_t FlagId(void* trigger, void* scope) noexcept {
    void* const* vtable = *static_cast<void* const* const*>(trigger);
    void* getter = vtable[g_getterSlot / sizeof(void*)];
    if (getter == g_getter && At<std::uint64_t>(trigger, g_dynamicSize) == 0) return At<std::uint16_t>(trigger, g_flagId);
    return reinterpret_cast<GetterFn>(getter)(trigger, scope);
}

bool SB_CountryFlag(void* trigger, void* scope) {
    const unsigned char* country = ScopeCountry(scope);
    if (country == nullptr) return g_next(trigger, scope);
    return sb::cfs::CountryHasFlag(country, g_layout, FlagId(trigger, scope));
}

bool SB_CountryFlagVerify(void* trigger, void* scope) {
    sb::Stats& s = EU4SB_CountryFlagScanStats;
    const unsigned char* country = ScopeCountry(scope);
    // The module's answer first, from the static id only: a dynamic name is resolved by the game's call below, and
    // resolving it twice would take the game's lock twice.
    bool answered = false, ours = false;
    if (country != nullptr) {
        void* const* vtable = *static_cast<void* const* const*>(trigger);
        if (vtable[g_getterSlot / sizeof(void*)] == g_getter && At<std::uint64_t>(trigger, g_dynamicSize) == 0) {
            answered = true;
            ours = sb::cfs::CountryHasFlag(country, g_layout, At<std::uint16_t>(trigger, g_flagId));
        }
    }
    const bool game = g_next(trigger, scope);
    InterlockedIncrement64(&s.requests);
    if (answered) {
        InterlockedIncrement64(&s.hits);
        InterlockedIncrement64(&s.verifications);
        if (game != ours) InterlockedIncrement64(&s.mismatches);
        // The lengths the search read: the cost of the game's loop and of the module's search depend on them, so
        // these counts times a per-length benchmark give the module's net on a save.
        const auto len = [country](std::size_t b, std::size_t e) {
            return At<const std::uint16_t*>(country, e) - At<const std::uint16_t*>(country, b);
        };
        const std::size_t first = sb::cfs::LengthBucket(len(g_layout.flagsBegin, g_layout.flagsEnd));
        InterlockedIncrement64(game ? &g_lengthHit[first] : &g_lengthMiss[first]);
        InterlockedIncrement64(&g_secondLength[sb::cfs::LengthBucket(len(g_layout.secondBegin, g_layout.secondEnd))]);
    } else {
        InterlockedIncrement64(&s.skips);
    }
    return game;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_CountryFlagScanStats;
    try {
        std::ostringstream out;
        out << "calls\tanswerable\tverifications\tmismatches\tleft_to_game\n"
            << s.requests << "\t" << s.hits << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\country_flag_scan.tsv", out.str());
        std::ostringstream lengths;
        lengths << "length\tfirst_miss\tfirst_hit\tsecond\n";
        for (std::size_t i = 0; i < sb::cfs::kLengthBuckets; ++i) {
            const LONG64 miss = g_lengthMiss[i], hit = g_lengthHit[i], second = g_secondLength[i];
            if (miss == 0 && hit == 0 && second == 0) continue;
            lengths << i << (i + 1 == sb::cfs::kLengthBuckets ? "+" : "") << "\t" << miss << "\t" << hit << "\t" << second
                    << "\n";
        }
        sb::ReplaceFileWith(*g_dir + L"\\country_flag_scan_lengths.tsv", lengths.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_CountryFlagScanStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallCountryFlagScan(anvil::Host& host, Mode mode) {
    // Innermost hooks need Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    if (g_verifyOnly) {
        try {
            g_dir = new std::wstring(host.data_dir().wstring());
        } catch (...) {
            return false;
        }
    }
    const auto test = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::country_flag_test, name)); };
    const auto getter = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::flag_test_flag, name)); };
    g_tagSwitch = test("scope_tag_switch_offset");
    g_tag = test("scope_tag_offset");
    g_tagAlt = test("scope_tag_alt_offset");
    g_getterSlot = test("flag_getter_slot");
    g_countryList = test("country_list_offset");
    g_layout.flagsBegin = test("flags_offset");
    g_layout.flagsEnd = test("flags_end_offset");
    g_layout.secondBegin = test("second_flags_offset");
    g_layout.secondEnd = test("second_flags_end_offset");
    g_flagId = getter("flag_offset");
    g_dynamicSize = getter("dynamic_name_size_offset");
    g_getter = reinterpret_cast<const void*>(host.function(sym::flag_test_flag));
    g_countryDb = host.data(sym::country_flag_db);
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(
        host.self(), sym::country_flag_test.id,
        reinterpret_cast<void*>(g_verifyOnly ? &SB_CountryFlagVerify : &SB_CountryFlag),
        reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost country_flag_test refused");
    g_change = anvil::Change(handle);
    InterlockedExchange(&EU4SB_CountryFlagScanStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_CountryFlagScanStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows country_flag_scan writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "country_flag_scan: %s the country flag test (innermost hook)", g_verifyOnly ? "checking" : "answering");
    return true;
}

void ReportCountryFlagScan() {
    if (g_verifyOnly && g_dir != nullptr) WriteFile();
}

}  // namespace sb
