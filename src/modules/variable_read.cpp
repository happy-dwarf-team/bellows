// variable_read (prototype, off by default): the read of a script variable for a scope (0xD7CE90) without the two
// heap vectors the game builds on every call.
//
// A province (+0x238) and a country (+0x330) keep their script variables in an std::unordered_map of string ->
// fixed-point at +0x10 of a 0x50-byte object (variable_read_core.hpp). 0xD7CE90 is the read behind
// check_variable, is_variable_equal and every "which = <variable>" operand: it picks the scope's owner, puts that
// one map into a one-element vector, copies it into a second one, walks them and frees both. Mods that script with
// variables at scale (MEIOU and Taxes: thousands of variables per province) spend much of their monthly pulses in
// that allocator.
//
// On the game's main thread, outside a trigger's local variables (trigger depth 0), the module picks the same owner
// (the province when the scope has one, else the country of the scope's tag) and finds the name with the game's own
// hash and bucket walk 0x1FD1A0. It keeps no state of the game's: nothing to drop on a clear or a load. A trigger's
// local variables, other threads and a tag without a country stay the game's.
//
// "verify" never answers: the game's function runs and its value is compared with the module's. "on" compares
// every 1024th read the same way and goes back to the game's function for good after a difference. A background
// thread writes the counters every 5 s to variable_read.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "variable_read_core.hpp"

#include <anvil/anvil_game.h>

#include <sstream>
#include <string>

extern "C" {
// requests = reads the module answered or checked, misses = names the map lacks, skips = calls left to the game
// (another thread, a trigger's local variables, a tag without a country, the module off after a mismatch),
// verifications = reads compared with the game's function, mismatches = comparisons that differed,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_VariableReadStats = SB_STATS_INIT;
}

namespace {

using ReadOwnerFn = std::int32_t* (*)(std::int32_t* out, const void* scope, const void* name);
using FindFn = void** (*)(void* map, void** out, const void* name, std::uint64_t hash);
using DepthFn = std::int32_t* (*)(void* combinable, bool* exists);

constexpr std::size_t kMap = 0x10;      // the map inside the variables object
constexpr std::size_t kMapHead = 0x08;  // the list's head (end) inside the map

anvil::HookOf<sym::variable_read_owner> g_readHook;
ReadOwnerFn g_read = nullptr;
FindFn g_find = nullptr;
DepthFn g_depth = nullptr;
void* g_depthObject = nullptr;
const unsigned char* const* g_gameState = nullptr;
const unsigned char* const* g_countryRoot = nullptr;
sb::vr::OwnerLayout g_layout;

bool g_verifyOnly = false;
volatile DWORD g_mainThread = 0;
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_readInTrigger = 0, g_readNoOwner = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// The game's lookup: its hash of the name, then its bucket walk; the node or null.
void* GameFind(void* map, const void* name) noexcept {
    void* out[2] = {nullptr, nullptr};
    g_find(map, out, name, sb::vr::GameHash(sb::vr::ReadName(name).data));
    void* head = sb::Read<void*>(map, kMapHead);
    return out[1] != nullptr && out[1] != head ? out[1] : nullptr;
}

std::int32_t* ReadDetour(std::int32_t* out, const void* scope, const void* name) {
    sb::Stats& s = EU4SB_VariableReadStats;
    if (s.cacheDisabled != 0 || g_mainThread == 0 || GetCurrentThreadId() != g_mainThread) {
        InterlockedIncrement64(&s.skips);
        return g_read(out, scope, name);
    }
    bool exists = false;
    if (*g_depth(g_depthObject, &exists) > 0) {
        InterlockedIncrement64(&s.skips);
        InterlockedIncrement64(&g_readInTrigger);
        return g_read(out, scope, name);
    }
    bool game = false;
    void* vars = sb::vr::ReadOwner(static_cast<const unsigned char*>(scope), *g_gameState, *g_countryRoot, g_layout, &game);
    if (game) {
        InterlockedIncrement64(&s.skips);
        return g_read(out, scope, name);
    }
    InterlockedIncrement64(&s.requests);
    std::int32_t ours = 0;
    bool dense = false;
    if (vars == nullptr) {
        InterlockedIncrement64(&g_readNoOwner);
    } else if (sb::DenseScopeRead(vars, name, &ours)) {
        dense = true;  // variable_dense_probe: a province's array
    } else if (void* node = GameFind(static_cast<unsigned char*>(vars) + kMap, name)) {
        ours = sb::vr::NodeValue(node);
    } else {
        InterlockedIncrement64(&s.misses);
    }
    if (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) & 1023) == 0) {
        InterlockedIncrement64(&s.verifications);
        std::int32_t* result = g_read(out, scope, name);
        if (*result != ours) {
            if (dense) sb::NoteDenseDifference();
            InterlockedIncrement64(&s.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "variable_read: a read for a scope differed from the game's; back to the game's function");
        }
        return result;
    }
    *out = ours;
    return out;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_VariableReadStats;
    try {
        std::ostringstream out;
        out << "mode\trequests\tabsent\tskips\tverifications\tmismatches\tdisabled\tread_in_trigger\tread_no_owner\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.misses << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_readInTrigger << "\t"
            << g_readNoOwner << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\variable_read.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_VariableReadStats.requests + EU4SB_VariableReadStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallVariableRead(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_find = host.function(sym::variable_map_find);
    g_depth = host.function(sym::trigger_depth_lookup);
    g_depthObject = host.data(sym::trigger_depth);
    g_gameState = host.data(sym::owner_game_state);
    g_countryRoot = host.data(sym::owner_country_root);
    const auto value = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::variable_read_owner, name)); };
    g_layout.scopeProvince = value("scope_province_offset");
    g_layout.provinceSize = value("province_size");
    g_layout.provinces = value("provinces_offset");
    g_layout.provinceVars = value("province_variables_offset");
    g_layout.overrideTag = value("scope_override_tag_offset");
    g_layout.tag = value("scope_tag_offset");
    g_layout.overrideFlag = value("scope_override_flag_offset");
    g_layout.countryList = value("owner_country_list_offset");
    g_layout.countryVars = value("country_variables_offset");
    Undo undo;
    host.hook(g_readHook, sym::variable_read_owner, &ReadDetour);
    undo.add(g_readHook);
    g_read = g_readHook.next_pointer();
    // The main thread is the one that runs the frames (and the game's days).
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    InterlockedExchange(&EU4SB_VariableReadStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_VariableReadStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows variable_read writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "variable_read: %s script variable reads for a scope", g_verifyOnly ? "verifying" : "answering");
    if (VariableDenseProbeWanted()) InstallVariableDense(host, mode);
    return true;
}

}  // namespace sb
