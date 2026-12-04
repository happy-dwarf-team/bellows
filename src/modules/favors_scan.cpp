// favors_scan (prototype, off by default): a country's monthly favor update (0x2F99E0) over a list of the live
// countries taken once per parallel loop, with the country's wars and rivals as bit tables
// (favors_scan_core.hpp has the argument).
//
// The monthly update runs 0x2F99E0 for every country in a parallel loop (0x77EE90; its body only calls 0x2F99E0).
// For each live country, 0x2F99E0 walks every country of the game state's list, tests each one for being live, and
// for the live ones scans its own war list and rival list before it adds a favor gain or writes 0. That is
// countries x (all countries + wars), every month, on the workers.
//
// Hooks:
//   0x77EE90 (the loop): before the loop starts, the module lists the live countries (pointer and id) in the game
//   state's order on the main thread; the list is dropped when the loop returns. Within the loop every call writes
//   only favors fields, so the list stays right for the whole loop.
//   0x2F99E0 (innermost, Anvil 1.28.0): with a list, the module does the same tests on self, marks self's wars and
//   rivals in two thread-local bit tables, and walks only the listed countries, writing what the game would. Without a
//   list (a call outside the loop) or with an id the tables cannot hold, the game's function runs.
//
// "verify" computes every value the module would write, runs the game's function, and counts each row that ends
// with another value as a mismatch. "on" does that for every 64th call and leaves every call to the game for good
// after a mismatch. A background thread writes the counters every 5 s to favors_scan.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "favors_scan_core.hpp"

#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = calls, hits = calls the module did, misses = calls the game ran outside a loop with a list, skips =
// calls left to the game for another reason (answering stopped), verifications = calls the game ran after the module
// computed its values, mismatches = rows where those differ, duplicateKeys = loops left to the game (an id out of
// range), cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_FavorsScanStats = SB_STATS_INIT;
}

namespace {

using UpdateFn = void (*)(void* country);
using AvailableFn = bool (*)();

UpdateFn g_next = nullptr;
anvil::Change g_updateChange;
anvil::HookOf<sym::favors_parallel_for> g_loopHook;
decltype(g_loopHook.next_pointer()) g_loop = nullptr;

AvailableFn g_available = nullptr;
const unsigned char* const* g_gameState = nullptr;
const std::int32_t* g_rebels = nullptr;
const std::int32_t* g_pirates = nullptr;
const std::int32_t* g_natives = nullptr;
std::size_t g_tag = 0x20, g_owned = 0x1344, g_list = 0x1D08, g_listCount = 0x1D14, g_wars = 0x1548, g_warCount = 0x1554,
            g_rivals = 0x2248, g_rivalTag = 0x10, g_rivalNext = 0x28, g_statuses = 0x1510, g_gains = 0x9980,
            g_favor = 0x20;
constexpr std::size_t kStatusSize = 0x48;  // a status row; the lea rax*9, *8 in 0x2F99E0 (pinned by its hash)
constexpr std::size_t kWarSize = 0x10;     // the shl 4 in 0x2F99E0, pinned with `is`

struct Live {
    unsigned char* country;
    std::int32_t id;
};
std::vector<Live>* g_listed = nullptr;  // the live countries of the running loop
volatile LONG g_active = 0;             // 1 while the loop runs with a list

bool g_verifyOnly = false;
volatile LONG g_sample = 0;
constexpr LONG kSampleEvery = 64;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

sb::fav::Specials SpecialIds() noexcept { return {*g_rebels, *g_pirates, *g_natives}; }

void LoopDetour(const void* countries, const void* body) {
    bool listed = false;
    const unsigned char* gs = *g_gameState;
    if (gs != nullptr && EU4SB_FavorsScanStats.cacheDisabled == 0) {
        const sb::fav::Specials sp = SpecialIds();
        auto* const* list = At<unsigned char* const*>(gs, g_list);
        const std::int32_t n = At<std::int32_t>(gs, g_listCount);
        try {
            g_listed->clear();
            listed = true;
            for (std::int32_t i = 0; i < n; ++i) {
                unsigned char* c = list[i];
                const auto tag = At<std::uint64_t>(c, g_tag);
                if (!sb::fav::Live(tag, At<std::int32_t>(c, g_owned), sp)) continue;
                const std::int32_t id = sb::fav::Id(tag);
                if (id < 0 || id >= sb::fav::kIds) {
                    listed = false;
                    break;
                }
                g_listed->push_back({c, id});
            }
        } catch (...) {
            listed = false;
        }
        if (!listed) sb::Increment(&EU4SB_FavorsScanStats.duplicateKeys);
    }
    if (listed) InterlockedExchange(&g_active, 1);
    g_loop(countries, body);
    InterlockedExchange(&g_active, 0);
}

struct Scratch {
    sb::fav::Bits wars, rivals;
    std::vector<std::int32_t> expected;
};
thread_local Scratch* t_scratch = nullptr;

inline std::int32_t* FavorOf(unsigned char* other, std::uint32_t selfIndex) noexcept {
    return reinterpret_cast<std::int32_t*>(At<unsigned char*>(other, g_statuses) + std::size_t{selfIndex} * kStatusSize + g_favor);
}

// The game's walk over the listed countries: writes (or, with `expected`, only computes) every row toward self.
// Returns false when self is not live or favors are not available (the game's function then does nothing either).
bool Walk(unsigned char* self, Scratch& s, std::vector<std::int32_t>* expected) {
    if (!g_available()) return false;
    const sb::fav::Specials sp = SpecialIds();
    const auto selfTag = At<std::uint64_t>(self, g_tag);
    if (!sb::fav::Live(selfTag, At<std::int32_t>(self, g_owned), sp)) return false;
    const std::int32_t selfId = sb::fav::Id(selfTag);
    const auto selfIndex = static_cast<std::uint32_t>(selfId);  // the game's movsx eax then a 64-bit index
    const unsigned char* wars = At<const unsigned char*>(self, g_wars);
    const std::int32_t warCount = At<std::int32_t>(self, g_warCount);
    for (std::int32_t i = 0; i < warCount; ++i) s.wars.Set(At<std::int32_t>(wars, std::size_t(i) * kWarSize));
    for (const unsigned char* r = At<const unsigned char*>(self, g_rivals); r != nullptr; r = At<const unsigned char*>(r, g_rivalNext))
        s.rivals.Set(sb::fav::Id(At<std::uint64_t>(r, g_rivalTag)));
    const auto* gains = At<const std::int32_t*>(self, g_gains);
    for (const Live& o : *g_listed) {
        std::int32_t* favor = FavorOf(o.country, selfIndex);
        std::int32_t value;
        if (sb::fav::Zeroed(o.country == self, o.id, selfId, s.wars, s.rivals, sp)) {
            value = 0;
        } else {
            // The game asks again whether favors are available before each add; nothing in the loop changes it.
            value = sb::fav::Added(*favor, gains[o.id]);
        }
        if (expected != nullptr) expected->push_back(value); else *favor = value;
    }
    for (std::int32_t i = 0; i < warCount; ++i) s.wars.Clear(At<std::int32_t>(wars, std::size_t(i) * kWarSize));
    for (const unsigned char* r = At<const unsigned char*>(self, g_rivals); r != nullptr; r = At<const unsigned char*>(r, g_rivalNext))
        s.rivals.Clear(sb::fav::Id(At<std::uint64_t>(r, g_rivalTag)));
    return true;
}

void SB_Update(void* country) {
    sb::Stats& st = EU4SB_FavorsScanStats;
    sb::Increment(&st.requests);
    if (g_active == 0) {
        sb::Increment(&st.misses);
        g_next(country);
        return;
    }
    if (st.cacheDisabled != 0) {
        sb::Increment(&st.skips);
        g_next(country);
        return;
    }
    if (t_scratch == nullptr) {
        try {
            t_scratch = new Scratch();
        } catch (...) {
            sb::Increment(&st.skips);
            g_next(country);
            return;
        }
    }
    Scratch& s = *t_scratch;
    auto* self = static_cast<unsigned char*>(country);
    if (!g_verifyOnly && InterlockedIncrement(&g_sample) % kSampleEvery != 0) {
        sb::Increment(&st.hits);
        Walk(self, s, nullptr);
        return;
    }
    // A checked call: the module's values first, then the game's function, then the rows compared.
    s.expected.clear();
    const bool walked = Walk(self, s, &s.expected);
    g_next(country);
    sb::Increment(&st.verifications);
    if (!walked) return;
    const auto selfIndex = static_cast<std::uint32_t>(sb::fav::Id(At<std::uint64_t>(self, g_tag)));
    std::size_t k = 0, wrong = 0;
    for (const Live& o : *g_listed) {
        if (*FavorOf(o.country, selfIndex) != s.expected[k++]) ++wrong;
    }
    if (wrong != 0) {
        InterlockedExchangeAdd64(&st.mismatches, static_cast<LONG64>(wrong));
        if (!g_verifyOnly && InterlockedExchange(&st.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "favors_scan: the game wrote other favors than the module's for country %d (%zu rows); "
                                       "back to the game's code", sb::fav::Id(At<std::uint64_t>(self, g_tag)), wrong);
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_FavorsScanStats;
    try {
        std::ostringstream out;
        out << "calls\tby_module\toutside_loop\tverifications\tmismatches\tleft_to_game\tloops_left_to_game\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << s.skips << "\t" << s.duplicateKeys << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\favors_scan.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_FavorsScanStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallFavorsScan(anvil::Host& host, Mode mode) {
    // The update's hook is innermost: Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_listed = new std::vector<Live>();
        g_listed->reserve(2048);
    } catch (...) {
        return false;
    }
    const auto v = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::favors_update, name)); };
    // symbols.toml pins every offset below with `is`, and the whole of 0x2F99E0 with its hash.
    g_tag = v("tag_offset");
    g_owned = v("owned_count_offset");
    g_list = v("countries_offset");
    g_listCount = v("countries_count_offset");
    g_wars = v("wars_offset");
    g_warCount = v("wars_count_offset");
    g_rivals = v("rivals_offset");
    g_rivalTag = v("rival_tag_offset");
    g_rivalNext = v("rival_next_offset");
    g_statuses = v("statuses_offset");
    g_gains = v("gains_offset");
    g_favor = v("favor_offset");
    g_available = reinterpret_cast<AvailableFn>(host.data(sym::favors_available));
    g_gameState = host.data(sym::favors_game_state);
    g_rebels = host.data(sym::favors_rebels_index);
    g_pirates = host.data(sym::favors_pirates_index);
    g_natives = host.data(sym::favors_natives_index);
    Undo undo;
    host.hook(g_loopHook, sym::favors_parallel_for, &LoopDetour);
    undo.add(g_loopHook);
    g_loop = g_loopHook.next_pointer();
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(host.self(), sym::favors_update.id,
                                                               reinterpret_cast<void*>(&SB_Update),
                                                               reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost favors_update refused");
    g_updateChange = anvil::Change(handle);
    undo.keep();
    InterlockedExchange(&EU4SB_FavorsScanStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_FavorsScanStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows favors_scan writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "favors_scan: %s the monthly favor update over the live countries",
        g_verifyOnly ? "checking" : "running");
    return true;
}

void ReportFavorsScan() {
    if (g_dir != nullptr && EU4SB_FavorsScanStats.initialized != 0) WriteFile();
}

}  // namespace sb
