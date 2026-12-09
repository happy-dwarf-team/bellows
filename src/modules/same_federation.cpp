// same_federation (prototype, off by default): the same-federation test 0x373DC0 without its shared-pointer copies.
//
// 0x373DC0 answers whether a country and the country of a tag are in the same federation. A country's federation
// object (+0x9A78, null outside a federation) holds a shared pointer whose object (+0x48) stands for the federation.
// The game copies that shared pointer for both countries, each copy a locked increment and decrement of the control
// block's counts, and compares the two objects. Countries of one federation share one control block, so on the pool's
// threads every test of a federation member writes the same cache line.
//
// The module reads the same two pointers and compares them, with no copy (same_federation_core.hpp): the answer is
// the game's. A tag whose index (bits 32-47) is negative, or whose country slot is empty, and a null country database
// go to the game's function, which does what the game does with them.
//
// One innermost hook (Anvil 1.28.0): other plugins' hooks of 0x373DC0 still see every call. "verify" never answers:
// the game's function runs and its answer is compared with the module's; same_federation.tsv gets the counters every
// 5 s and at exit. "on" counts nothing: a shared counter on this function would cost what the module saves.
#include "modules.hpp"
#include "../file_write.hpp"
#include "same_federation_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls the module answers (tag's country found), verifications and mismatches of those
// (verify only), skips = calls left to the game. mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_SameFederationStats = SB_STATS_INIT;
}

namespace {

using TestFn = bool (*)(void* country, std::uint64_t tag);

TestFn g_next = nullptr;
anvil::Change g_change;
const unsigned char* const* g_countryDb = nullptr;
std::size_t g_countryList = 0x118;
sb::fed::Layout g_layout;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// The country of a tag, or nullptr when the game's function should answer.
inline const void* TagCountry(std::uint64_t tag) noexcept {
    const std::int16_t index = static_cast<std::int16_t>(tag >> 32);
    const unsigned char* db = *g_countryDb;
    if (db == nullptr || index < 0) return nullptr;
    auto* const* list = sb::fed::At<const void* const*>(db, g_countryList);
    return list != nullptr ? list[index] : nullptr;
}

bool SB_SameFederation(void* country, std::uint64_t tag) {
    // Outside a federation the answer is false whatever the tag (the game reads no other country then either).
    if (sb::fed::At<const void*>(country, g_layout.federation) == nullptr) return false;
    const void* other = TagCountry(tag);
    if (other == nullptr) return g_next(country, tag);
    return sb::fed::SameFederation(country, other, g_layout);
}

bool SB_SameFederationVerify(void* country, std::uint64_t tag) {
    sb::Stats& s = EU4SB_SameFederationStats;
    const bool outside = sb::fed::At<const void*>(country, g_layout.federation) == nullptr;
    const void* other = outside ? nullptr : TagCountry(tag);
    const bool answered = outside || other != nullptr;
    const bool ours = !outside && other != nullptr && sb::fed::SameFederation(country, other, g_layout);
    const bool game = g_next(country, tag);
    InterlockedIncrement64(&s.requests);
    if (answered) {
        InterlockedIncrement64(&s.hits);
        InterlockedIncrement64(&s.verifications);
        if (game != ours) InterlockedIncrement64(&s.mismatches);
    } else {
        InterlockedIncrement64(&s.skips);
    }
    return game;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_SameFederationStats;
    try {
        std::ostringstream out;
        out << "calls\tanswerable\tverifications\tmismatches\tleft_to_game\n"
            << s.requests << "\t" << s.hits << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\same_federation.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_SameFederationStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallSameFederation(anvil::Host& host, Mode mode) {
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
    const auto value = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::same_federation, name)); };
    g_layout.federation = value("federation_offset");
    g_layout.key = value("federation_key_offset");
    g_layout.otherFederation = value("other_federation_offset");
    g_layout.otherKey = value("other_federation_key_offset");
    g_countryList = value("federation_country_list_offset");
    g_countryDb = host.data(sym::federation_country_db);
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(
        host.self(), sym::same_federation.id,
        reinterpret_cast<void*>(g_verifyOnly ? &SB_SameFederationVerify : &SB_SameFederation),
        reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost same_federation refused");
    g_change = anvil::Change(handle);
    InterlockedExchange(&EU4SB_SameFederationStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_SameFederationStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows same_federation writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "same_federation: %s the same-federation test (innermost hook)",
        g_verifyOnly ? "checking" : "answering");
    return true;
}

void ReportSameFederation() {
    if (g_verifyOnly && g_dir != nullptr) WriteFile();
}

}  // namespace sb
