// variable_index (prototype, off by default): a province's script variables found through an index instead of the
// game's hash-and-bucket walk.
//
// A province keeps its script variables in an std::unordered_map of string -> fixed-point (variable_index_core.hpp).
// Every variable access by name ends in the bucket walk 0x1FD1A0: the reads 0xD7C3B0 and 0xD7C330, the write
// 0xD7C450, the read for a scope 0xD7CE90 and the seven arithmetic effects (change, subtract, multiply, divide,
// round, square root, modulo), which find the current value inline before they write the new one. Mods that keep
// thousands of variables per province (MEIOU and Taxes) spend much of their yearly and monthly pulses there: each
// lookup misses the cache on the map's bucket array and on the node, and compares the name with a call to memcmp.
//
// The module redirects those eleven calls of the walk (the walk is shared by about sixty other maps, which keep the
// game's). On the game's main thread, for a province's map, it answers from (province, name) -> node: the name's
// id from a table keyed by the caller's own hash, then the province's table, whose neighbouring ids share cache
// lines. A name it has not seen in that province goes to the game's walk, and the node the walk finds is remembered;
// a name the map lacks is never remembered. The values stay in the game's nodes, so saves and every other reader are
// unchanged. The map's clear (0x417110, shared by 29 map types) drops the province's table first; a clear of a
// province's map on another thread drops the whole index the next time the main thread looks up a name, and so do a
// new province array and a session change. Countries and the game's temporary variable sets keep the game's walk.
//
// "verify" never answers: the game's walk runs for every lookup and the remembered node is compared with the one it
// finds. "on" compares every 1024th answer the same way and goes back to the game's walk for good after a
// difference. A background thread writes the counters every 5 s to variable_index.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_index_core.hpp"

#include <anvil/anvil_game.h>

#include <array>
#include <sstream>
#include <string>

extern "C" {
// requests = lookups in a province's map on the main thread, hits = answered from the index, misses = names the
// game's walk did not find either, skips = lookups left to the game (another thread, another map, a full table,
// the module off after a mismatch), verifications = answers compared with the game's walk, mismatches = comparisons
// that differed, cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_VariableIndexStats = SB_STATS_INIT;
}

namespace sb {
// The index's lookup, for variable_read's own read for a scope; null while the module is off.
FindFn g_variableIndexFind = nullptr;
}  // namespace sb

namespace {

constexpr std::size_t kMap = 0x10;      // the map inside the variables object
constexpr std::size_t kMapHead = 0x08;  // the node list's head (end) inside the map
constexpr int kSites = 11;
const char* const kSiteNames[kSites] = {"has", "get", "set", "scope", "change", "subtract",
                                        "multiply", "divide", "round", "sqrt", "modulo"};

using SiteHook = anvil::FunctionHook<void**(void*, void**, const void*, std::uint64_t)>;
std::array<SiteHook, kSites> g_sites;
std::array<sb::FindFn, kSites> g_next{};
anvil::HookOf<sym::variable_map_clear> g_clearHook;
sb::FindFn g_walk = nullptr;  // the game's walk, for variable_read's lookups and the checks
void (*g_clear)(void* map) = nullptr;

const unsigned char* const* g_gameState = nullptr;
std::size_t g_provincesOffset = 0, g_provincesEndOffset = 0, g_provinceSize = 0, g_mapOffset = 0;

sb::vi::Index* g_index = nullptr;
std::uintptr_t g_begin = 0, g_end = 0;
bool g_verifyOnly = false;
volatile DWORD g_mainThread = 0;
volatile LONG g_dropAll = 0;        // set by a session change or a foreign-thread clear of a province's map
volatile LONG64 g_foreignClears = 0;
// Counters of the main thread's lookups (no locked increments on the hot path; the writer thread copies them).
struct Counters {
    std::uint64_t requests = 0, hits = 0, absent = 0, fills = 0, otherMaps = 0, unnamed = 0, verifications = 0,
                  drops = 0, dropAlls = 0, checkSequence = 0;
    std::array<std::uint64_t, kSites> sites{};
};
Counters g_c;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

void Mismatch() {
    sb::Stats& s = EU4SB_VariableIndexStats;
    InterlockedIncrement64(&s.mismatches);
    if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "variable_index: a lookup differed from the game's; back to the game's walk");
}

void** Lookup(int site, sb::FindFn next, void* map, void** out, const void* name, std::uint64_t hash) {
    // Other threads (triggers evaluated by the workers) keep the game's walk; they are not counted, so no
    // counter's cache line moves between threads.
    if (EU4SB_VariableIndexStats.cacheDisabled != 0 || GetCurrentThreadId() != g_mainThread) return next(map, out, name, hash);
    ++g_c.sites[site];
    const unsigned char* gs = *g_gameState;
    std::int64_t province = -1;
    if (gs != nullptr) {
        const auto begin = sb::Read<std::uintptr_t>(gs, g_provincesOffset);
        const auto end = sb::Read<std::uintptr_t>(gs, g_provincesEndOffset);
        if (begin != g_begin || end != g_end || g_dropAll != 0) {
            // A new province array (a load) or a clear the main thread did not see: start over.
            InterlockedExchange(&g_dropAll, 0);
            g_begin = begin;
            g_end = end;
            g_index->Resize(end > begin ? (end - begin) / g_provinceSize : 0);
            ++g_c.dropAlls;
        }
        province = sb::vi::ProvinceOf(reinterpret_cast<std::uintptr_t>(map), begin, end, g_provinceSize, g_mapOffset);
    }
    if (province < 0) {
        ++g_c.otherMaps;
        return next(map, out, name, hash);
    }
    const sb::vi::Name n = sb::vi::ReadName(name);
    sb::vi::Names& names = g_index->names();
    std::uint32_t id = names.Find(static_cast<std::uint32_t>(hash), n);
    if (id == 0) id = names.Get(static_cast<std::uint32_t>(hash), n);
    if (id == 0) {
        ++g_c.unnamed;
        return next(map, out, name, hash);
    }
    ++g_c.requests;
    void* node = g_index->Find(static_cast<std::size_t>(province), id);
    if (node != nullptr && !g_verifyOnly) {
        ++g_c.hits;
        if ((++g_c.checkSequence & 1023) == 0) {
            ++g_c.verifications;
            void* game[2] = {nullptr, nullptr};
            next(map, game, name, hash);
            if (game[1] != node || game[0] != *static_cast<void**>(node)) Mismatch();
        }
        // The walk's answer for a found name: the node and the node after it in the list.
        out[0] = *static_cast<void**>(node);
        out[1] = node;
        return out;
    }
    void** result = next(map, out, name, hash);
    void* found = result[1];
    if (node != nullptr) {  // verify
        ++g_c.verifications;
        if (found != node) Mismatch();
        return result;
    }
    if (found != nullptr && found != sb::Read<void*>(map, kMapHead)) {
        if (g_index->Put(static_cast<std::size_t>(province), id, found)) ++g_c.fills;
    } else {
        ++g_c.absent;
    }
    return result;
}

template <int I>
void** SiteDetour(void* map, void** out, const void* name, std::uint64_t hash) {
    return Lookup(I, g_next[I], map, out, name, hash);
}

// variable_read's own read for a scope (it replaces the game's 0xD7CE90 on the main thread), counted as "scope".
void** ReadFind(void* map, void** out, const void* name, std::uint64_t hash) {
    return Lookup(3, g_walk, map, out, name, hash);
}

// 0x417110, the clear of a string-keyed map (29 map types share it): a province's variables map loses its nodes.
void ClearDetour(void* map) {
    const unsigned char* gs = *g_gameState;
    if (gs != nullptr) {
        const auto begin = sb::Read<std::uintptr_t>(gs, g_provincesOffset);
        const auto end = sb::Read<std::uintptr_t>(gs, g_provincesEndOffset);
        const std::int64_t province =
            sb::vi::ProvinceOf(reinterpret_cast<std::uintptr_t>(map), begin, end, g_provinceSize, g_mapOffset);
        if (province >= 0) {
            if (GetCurrentThreadId() == g_mainThread && begin == g_begin && end == g_end) {
                if (g_index->Drop(static_cast<std::size_t>(province))) ++g_c.drops;
            } else {
                // Another thread, or an array the main thread's lookups have not seen yet: start over there.
                InterlockedIncrement64(&g_foreignClears);
                InterlockedExchange(&g_dropAll, 1);
            }
        }
    }
    g_clear(map);
}

void HookSites(anvil::Host& host, sb::Undo& undo) {
    const auto hook = [&](auto site, int i, auto detour) {
        host.redirect(g_sites[i], site, detour);
        undo.add(g_sites[i]);
        g_next[i] = g_sites[i].next_pointer();
    };
    hook(sym::variable_find_has, 0, &SiteDetour<0>);
    hook(sym::variable_find_get, 1, &SiteDetour<1>);
    hook(sym::variable_find_set, 2, &SiteDetour<2>);
    hook(sym::variable_find_scope, 3, &SiteDetour<3>);
    hook(sym::variable_find_change, 4, &SiteDetour<4>);
    hook(sym::variable_find_subtract, 5, &SiteDetour<5>);
    hook(sym::variable_find_multiply, 6, &SiteDetour<6>);
    hook(sym::variable_find_divide, 7, &SiteDetour<7>);
    hook(sym::variable_find_round, 8, &SiteDetour<8>);
    hook(sym::variable_find_sqrt, 9, &SiteDetour<9>);
    hook(sym::variable_find_modulo, 10, &SiteDetour<10>);
}

void WriteFile() {
    // Racy reads of the main thread's counters: each is one aligned 64-bit word, read whole.
    const Counters c = g_c;
    sb::Stats& s = EU4SB_VariableIndexStats;
    InterlockedExchange64(&s.requests, static_cast<LONG64>(c.requests));
    InterlockedExchange64(&s.hits, static_cast<LONG64>(c.hits));
    InterlockedExchange64(&s.misses, static_cast<LONG64>(c.absent));
    InterlockedExchange64(&s.skips, static_cast<LONG64>(c.otherMaps + c.unnamed));
    InterlockedExchange64(&s.verifications, static_cast<LONG64>(c.verifications));
    try {
        std::ostringstream out;
        out << "mode\trequests\thits\tabsent\tfills\tother_maps\tunnamed\tverifications\tmismatches\tdisabled\t"
               "names\tentries\tfull\tdrops\tdrop_alls\tforeign_clears";
        for (const char* site : kSiteNames) out << "\t" << site;
        out << "\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << c.requests << "\t" << c.hits << "\t" << c.absent << "\t"
            << c.fills << "\t" << c.otherMaps << "\t" << c.unnamed << "\t" << c.verifications << "\t"
            << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_index->names().Count() << "\t"
            << g_index->Entries() << "\t" << g_index->Full() << "\t" << c.drops << "\t" << c.dropAlls << "\t"
            << g_foreignClears;
        for (const std::uint64_t calls : c.sites) out << "\t" << calls;
        out << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_index.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = static_cast<LONG64>(g_c.requests + g_c.otherMaps + g_c.drops);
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
    g_walk = host.function(sym::variable_map_find);
    g_gameState = host.data(sym::owner_game_state);
    const auto owner = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::variable_read_owner, name)); };
    g_provincesOffset = owner("provinces_offset");
    g_provinceSize = owner("province_size");
    g_mapOffset = owner("province_variables_offset") + kMap;
    g_provincesEndOffset = static_cast<std::size_t>(host.value(sym::province_range, "provinces_end_offset"));
    Undo undo;
    HookSites(host, undo);
    host.hook(g_clearHook, sym::variable_map_clear, &ClearDetour);
    undo.add(g_clearHook);
    g_clear = g_clearHook.next_pointer();
    // The main thread is the one that runs the frames (and the game's days).
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    g_variableIndexFind = &ReadFind;
    InterlockedExchange(&EU4SB_VariableIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_VariableIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_index: %s province script variable lookups", g_verifyOnly ? "verifying" : "answering");
    return true;
}

void NoteVariableIndexSession() noexcept {
    if (g_index != nullptr) InterlockedExchange(&g_dropAll, 1);
}

}  // namespace sb
