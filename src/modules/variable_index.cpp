// variable_index (prototype, off by default): script variables found through an index (variable_index_core.hpp)
// instead of the game's hash and bucket walk, with the values left in the game's own map.
//
// A province (+0x238) and a country (+0x330) keep their script variables in an std::unordered_map of string ->
// fixed-point at +0x10 of a 0x50-byte object. Every lookup hashes the whole name one byte per multiply and walks
// the bucket comparing strings; 0xD7CE90 (the read for a scope, behind check_variable, is_variable_equal and every
// "which = <variable>" operand) also builds two one-element vectors on the heap per call. Mods that script with
// variables at scale (MEIOU and Taxes: thousands of variables per province) spend their monthly pulses there.
//
// On the game's main thread the module answers
//   0xD7C3B0 (value), 0xD7C330 (has) and 0xD7C450 (set, when the variable exists: the store into the node the game
//   would make; a new variable goes to the game's function, so inserts, rehashes and the list order - which the
//   save writes - stay the game's),
//   0xD7CE90 outside a trigger's local variables (trigger depth 0): the same owner the game picks (the province when
//   the scope has one, else the country of the scope's tag), without the vectors;
// from (map, name) -> node, filled by the game's own bucket walk 0x1FD1A0 on a miss. 0x417110 (the map's clear,
// which frees every node; the variables object's destructor calls it first) drops that map's nodes from the index
// before the game frees them. A clear on another thread of a map with nodes makes the main thread drop the whole
// index at its next lookup. Other threads always run the game's functions.
//
// "verify" never answers: the game's function runs, and the index's node is compared with the game's walk.
// "on" compares every 1024th answer the same way and goes back to the game's functions for good after a
// mismatch. A background thread writes the counters every 5 s to variable_index.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_index_core.hpp"

#include <anvil/anvil_game.h>

#include <sstream>
#include <string>

extern "C" {
// requests = lookups the index answered or checked, hits = answered from the index, misses = names the map lacks,
// skips = calls left to the game (another thread, a trigger's local variables, the module off after a mismatch),
// verifications = answers compared with the game's walk, mismatches = comparisons that differed,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_VariableIndexStats = SB_STATS_INIT;
}

namespace {

using GetFn = std::int32_t* (*)(void* vars, std::int32_t* out, const void* name);
using SetFn = void (*)(void* vars, const void* name, const std::int32_t* value);
using HasFn = bool (*)(void* vars, const void* name);
using ReadOwnerFn = std::int32_t* (*)(std::int32_t* out, const void* scope, const void* name);
using ClearFn = void (*)(void* map);
using FindFn = void** (*)(void* map, void** out, const void* name, std::uint64_t hash);
using DepthFn = std::int32_t* (*)(void* combinable, bool* exists);

constexpr std::size_t kMap = 0x10;      // the map inside the variables object
constexpr std::size_t kMapHead = 0x08;  // the list's head (end) inside the map
constexpr std::size_t kMapSize = 0x10;  // the list's size inside the map

anvil::HookOf<sym::variable_get> g_getHook;
anvil::HookOf<sym::variable_set> g_setHook;
anvil::HookOf<sym::variable_has> g_hasHook;
anvil::HookOf<sym::variable_read_owner> g_readHook;
anvil::HookOf<sym::variable_map_clear> g_clearHook;
GetFn g_get = nullptr;
SetFn g_set = nullptr;
HasFn g_has = nullptr;
ReadOwnerFn g_read = nullptr;
ClearFn g_clear = nullptr;
FindFn g_find = nullptr;
DepthFn g_depth = nullptr;
void* g_depthObject = nullptr;
const unsigned char* const* g_gameState = nullptr;
const unsigned char* const* g_countryRoot = nullptr;
std::size_t g_scopeProvince = 0, g_provinceSize = 0, g_provinces = 0, g_provinceVars = 0, g_overrideTag = 0, g_tag = 0,
            g_overrideFlag = 0, g_countryList = 0, g_countryVars = 0;

bool g_verifyOnly = false;
volatile DWORD g_mainThread = 0;
sb::vi::Index* g_index = nullptr;  // main thread only
volatile LONG g_foreignClears = 0;
LONG g_seenForeignClears = 0;  // main thread only
volatile LONG64 g_checkSequence = 0, g_readCheckSequence = 0;

// Per function: calls on the main thread answered or checked, and calls left to the game.
volatile LONG64 g_getCalls = 0, g_setCalls = 0, g_setInserts = 0, g_hasCalls = 0, g_readCalls = 0, g_readInTrigger = 0,
                g_readNoOwner = 0, g_clearsDropped = 0, g_clearsForeign = 0, g_drops = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

void* MapOf(void* vars) noexcept { return static_cast<unsigned char*>(vars) + kMap; }

// The game's lookup: its hash of the name, then its bucket walk; the node or null.
void* GameFind(const void* map, const void* name) noexcept {
    const sb::vi::Name n = sb::vi::ReadName(name);
    void* out[2] = {nullptr, nullptr};
    g_find(const_cast<void*>(map), out, name, sb::vi::GameHash(n.data));
    void* head = sb::Read<void*>(map, kMapHead);
    return out[1] != nullptr && out[1] != head ? out[1] : nullptr;
}

void Disable(const char* where) {
    if (InterlockedExchange(&EU4SB_VariableIndexStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "variable_index: %s differed from the game's lookup; back to the game's functions", where);
}

// True when this call may use the index: the main thread, the module not off. Drops the index after a clear on
// another thread.
bool Active() noexcept {
    if (EU4SB_VariableIndexStats.cacheDisabled != 0 || g_mainThread == 0 || GetCurrentThreadId() != g_mainThread) {
        InterlockedIncrement64(&EU4SB_VariableIndexStats.skips);
        return false;
    }
    const LONG foreign = g_foreignClears;
    if (foreign != g_seenForeignClears) {
        g_index->Clear();
        g_seenForeignClears = foreign;
        InterlockedIncrement64(&g_drops);
    }
    return true;
}

// The node of `name` in `map` through the index; in "verify" and on the sampled checks also through the game's
// walk, counting a difference (and answering the game's node then).
void* Find(const void* map, const void* name, const char* where) noexcept {
    InterlockedIncrement64(&EU4SB_VariableIndexStats.requests);
    const std::uint64_t hitsBefore = g_index->hits_;
    void* node = g_index->Lookup(map, name, &GameFind);
    if (g_index->hits_ != hitsBefore) InterlockedIncrement64(&EU4SB_VariableIndexStats.hits);
    if (node == nullptr) InterlockedIncrement64(&EU4SB_VariableIndexStats.misses);
    const bool check = g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) & 1023) == 0;
    if (check) {
        InterlockedIncrement64(&EU4SB_VariableIndexStats.verifications);
        void* game = GameFind(map, name);
        if (game != node) {
            InterlockedIncrement64(&EU4SB_VariableIndexStats.mismatches);
            if (!g_verifyOnly) Disable(where);
            return game;
        }
    }
    return node;
}

std::int32_t* GetDetour(void* vars, std::int32_t* out, const void* name) {
    if (!Active()) return g_get(vars, out, name);
    InterlockedIncrement64(&g_getCalls);
    void* node = Find(MapOf(vars), name, "a value read");
    if (g_verifyOnly) return g_get(vars, out, name);
    *out = node != nullptr ? *sb::vi::NodeValue(node) : 0;
    return out;
}

bool HasDetour(void* vars, const void* name) {
    if (!Active()) return g_has(vars, name);
    InterlockedIncrement64(&g_hasCalls);
    void* node = Find(MapOf(vars), name, "a presence check");
    if (g_verifyOnly) return g_has(vars, name);
    return node != nullptr;
}

void SetDetour(void* vars, const void* name, const std::int32_t* value) {
    if (!Active()) {
        g_set(vars, name, value);
        return;
    }
    InterlockedIncrement64(&g_setCalls);
    void* node = Find(MapOf(vars), name, "a store");
    if (g_verifyOnly || node == nullptr) {
        if (node == nullptr) InterlockedIncrement64(&g_setInserts);
        g_set(vars, name, value);  // a new variable: the game's insert
        return;
    }
    *sb::vi::NodeValue(node) = *value;
}

// The variables object the game reads for a scope outside a trigger's local variables (0xD7CE90): the province of
// the scope when it has one, else the country of its tag; null without either. A tag whose country slot is null is
// left to the game (`*game = true`), so a fault on it stays the game's.
void* ReadOwner(const unsigned char* scope, bool* game) noexcept {
    const std::int32_t province = sb::Read<std::int32_t>(scope, g_scopeProvince);
    if (province > 0) {
        const unsigned char* provinces = sb::Read<const unsigned char*>(*g_gameState, g_provinces);
        return const_cast<unsigned char*>(provinces) + g_provinceVars + static_cast<std::size_t>(province) * g_provinceSize;
    }
    const std::size_t at = sb::Read<std::uint8_t>(scope, g_overrideFlag) != 0 ? g_overrideTag : g_tag;
    const std::uint64_t tag = sb::Read<std::uint64_t>(scope, at);
    if ((tag >> 56) == 0) return nullptr;
    const auto index = static_cast<std::int16_t>(static_cast<std::uint16_t>(tag >> 32));
    const auto* countries = sb::Read<unsigned char* const*>(*g_countryRoot, g_countryList);
    unsigned char* country = countries[index];
    if (country == nullptr) {
        *game = true;
        return nullptr;
    }
    return country + g_countryVars;
}

std::int32_t* ReadDetour(std::int32_t* out, const void* scope, const void* name) {
    if (!Active()) return g_read(out, scope, name);
    bool exists = false;
    if (*g_depth(g_depthObject, &exists) > 0) {
        InterlockedIncrement64(&g_readInTrigger);
        return g_read(out, scope, name);
    }
    bool game = false;
    void* vars = ReadOwner(static_cast<const unsigned char*>(scope), &game);
    if (game) return g_read(out, scope, name);
    InterlockedIncrement64(&g_readCalls);
    std::int32_t ours = 0;
    if (vars == nullptr) {
        InterlockedIncrement64(&g_readNoOwner);
    } else if (void* node = Find(MapOf(vars), name, "a read for a scope")) {
        ours = *sb::vi::NodeValue(node);
    }
    // The owner too is checked against the game's function: in "verify" always, in "on" every 1024th read.
    if (g_verifyOnly || (InterlockedIncrement64(&g_readCheckSequence) & 1023) == 0) {
        InterlockedIncrement64(&EU4SB_VariableIndexStats.verifications);
        std::int32_t* result = g_read(out, scope, name);
        if (*result != ours) {
            InterlockedIncrement64(&EU4SB_VariableIndexStats.mismatches);
            if (!g_verifyOnly) Disable("a read for a scope");
        }
        return result;
    }
    *out = ours;
    return out;
}

void ClearDetour(void* map) {
    if (g_mainThread != 0 && GetCurrentThreadId() == g_mainThread) {
        if (g_index->Drop(map)) InterlockedIncrement64(&g_clearsDropped);
    } else if (sb::Read<std::size_t>(map, kMapSize) != 0) {
        // Another thread frees nodes the main thread's index may hold: it drops the index at its next lookup.
        InterlockedIncrement(&g_foreignClears);
        InterlockedIncrement64(&g_clearsForeign);
    }
    g_clear(map);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_VariableIndexStats;
    try {
        std::ostringstream out;
        out << "mode\trequests\thits\tabsent\tskips\tverifications\tmismatches\tdisabled\tget\tset\tset_inserts\thas"
               "\tread_for_scope\tread_in_trigger\tread_no_owner\tclears_dropped\tclears_other_thread\tindex_drops\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_getCalls
            << "\t" << g_setCalls << "\t" << g_setInserts << "\t" << g_hasCalls << "\t" << g_readCalls << "\t"
            << g_readInTrigger << "\t" << g_readNoOwner << "\t" << g_clearsDropped << "\t" << g_clearsForeign << "\t"
            << g_drops << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_index.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_VariableIndexStats.requests + EU4SB_VariableIndexStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallVariableIndex(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_index = new vi::Index();
    } catch (...) {
        return false;
    }
    g_find = host.function(sym::variable_map_find);
    g_depth = host.function(sym::trigger_depth_lookup);
    g_depthObject = host.data(sym::trigger_depth);
    g_gameState = host.data(sym::owner_game_state);
    g_countryRoot = host.data(sym::owner_country_root);
    const auto value = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::variable_read_owner, name)); };
    g_scopeProvince = value("scope_province_offset");
    g_provinceSize = value("province_size");
    g_provinces = value("provinces_offset");
    g_provinceVars = value("province_variables_offset");
    g_overrideTag = value("scope_override_tag_offset");
    g_tag = value("scope_tag_offset");
    g_overrideFlag = value("scope_override_flag_offset");
    g_countryList = value("owner_country_list_offset");
    g_countryVars = value("country_variables_offset");
    Undo undo;
    // The clear first: the index never holds a node the game freed without telling it.
    host.hook(g_clearHook, sym::variable_map_clear, &ClearDetour);
    undo.add(g_clearHook);
    g_clear = g_clearHook.next_pointer();
    host.hook(g_getHook, sym::variable_get, &GetDetour);
    undo.add(g_getHook);
    g_get = g_getHook.next_pointer();
    host.hook(g_setHook, sym::variable_set, &SetDetour);
    undo.add(g_setHook);
    g_set = g_setHook.next_pointer();
    host.hook(g_hasHook, sym::variable_has, &HasDetour);
    undo.add(g_hasHook);
    g_has = g_hasHook.next_pointer();
    host.hook(g_readHook, sym::variable_read_owner, &ReadDetour);
    undo.add(g_readHook);
    g_read = g_readHook.next_pointer();
    // The main thread is the one that runs the frames (and the game's days).
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    InterlockedExchange(&EU4SB_VariableIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_VariableIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_index: %s script variable lookups with an index", g_verifyOnly ? "verifying" : "answering");
    return true;
}

// A save loaded or left: the main thread drops the whole index at its next lookup (the game clears every map of
// the old game as well; this covers a load on another thread without relying on it).
void NoteVariableIndexSession() noexcept { InterlockedIncrement(&g_foreignClears); }

}  // namespace sb
