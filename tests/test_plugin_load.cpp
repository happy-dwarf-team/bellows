// bellows.dll's anvil_plugin_load against a stand-in API 2 host: the settings
// it reads, the changes each module requests (none reaches a game: the image
// is this test's own executable and nothing is enabled), the per-module undo
// when Anvil refuses a change, the ready event and
// the start-up benchmark fields (a stand-in anvil.benchmark that checks every
// call as Anvil 1.4 does; "old" is an Anvil without the service), and the module switches (Anvil
// ADR 0011, 0013): in every scenario the core keeps open_warmup, ram_prefetch and metascript_subst off,
// and turns Diagnostics on with every profile but token_dict_profile and the check of attr_cache; in
// "modules" the player also turned exists_index, verifypath_session and Diagnostics off and left never_throttle
// off; in "nolisting" verifypath_listing is off, so listing_lookup is off too (not failed); in
// "checks0".."checks4" a different set of the features' checks is on, and each feature must run as "verify"
// exactly when its own check is. Each change records the handle that requested it: a feature's changes belong
// to its own module, a profile's to Diagnostics.
// "available" is the pinned SDK's host with every module of plugin.toml turned on (open_warmup, ram_prefetch
// and metascript_subst too) and every Diagnostics profile chosen: it fails when any of them is not running after
// the load ("off", "FAILED", a "module off" or "needs Anvil" line, any warning the load logs on its own thread),
// whatever the reason. It needs
// no expected line kept by hand, so a module that a new SDK pin turns off cannot pass with CI green.
// Every scenario also pins src/mode_slots.hpp against plugin.toml: every module has one slot of the packed
// modes, and the slots of earlier releases keep their place.
//   test_plugin_load <bellows.dll> <plugin folder> ok|refuse|old|modules|nolisting|checks0..checks4|available
#include <anvil/anvil_benchmark.h>
#include <anvil/anvil_game.h>
#include <anvil/anvil_plugin.h>

#include "mode_slots.hpp"
#include "settings.gen.h"
#include "symbols.gen.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Change {
    std::string what;
    std::string owner;  // the module whose handle requested it; "bellows" for the plugin's own
    bool live = true;
};

std::mutex g_mutex;
std::vector<Change> g_changes;  // handle = index + 1
std::map<const void*, std::string> g_owners;  // module handles (and the plugin's own) -> module id
std::vector<std::string> g_log;
// The lines anvil_plugin_load logged on its own thread, and those of them logged as a warning or an error.
// open_warmup's and ram_prefetch's starter threads log what they find in the machine's EU4 folders (no
// dlc_load.json on a CI runner): that is not whether the module loaded.
DWORD g_loadThread = 0;
std::vector<std::string> g_loadLog;
std::vector<std::string> g_warnings;
std::string g_scenario;
std::wstring g_pluginDir, g_dataDir;
AnvilEventCallback g_ready = nullptr;
void* g_readyContext = nullptr;
AnvilEventCallback g_session = nullptr;
void* g_sessionContext = nullptr;
AnvilEventCallback g_frame = nullptr;
void* g_frameContext = nullptr;
unsigned char g_symbolMemory[256] = {};  // what address_of returns for every symbol

void NeverCalled() { std::abort(); }  // what `next` and `previous` lead to: nothing runs the changes

bool Refused(const std::string& what) {
    return g_scenario == "refuse" && (what == "redirect_call " + std::to_string(SYM_TRIGGER_INTERN_CALL_B) ||
                                      what == "replace_import HeapAlloc" ||
                                      what == "hook_function " + std::to_string(SYM_COUNTRY_MODIFIERS));
}

AnvilResult Request(AnvilPlugin* self, const std::string& what, void** next, AnvilChange** out) {
    std::lock_guard lock(g_mutex);
    if (Refused(what)) return ANVIL_ERROR_CONFLICT;
    const auto owner = g_owners.find(self);
    g_changes.push_back({what, owner != g_owners.end() ? owner->second : "unknown"});
    if (next != nullptr) *next = reinterpret_cast<void*>(&NeverCalled);
    if (out != nullptr) *out = reinterpret_cast<AnvilChange*>(g_changes.size());
    return ANVIL_OK;
}

void Log(AnvilPlugin*, AnvilLogLevel level, const char* message) {
    std::lock_guard lock(g_mutex);
    g_log.emplace_back(message);
    if (GetCurrentThreadId() == g_loadThread) {
        g_loadLog.emplace_back(message);
        if (level >= ANVIL_LOG_WARNING) g_warnings.emplace_back(message);
    }
    std::printf("log: %s\n", message);
}

const wchar_t* PluginDir(AnvilPlugin*) { return g_pluginDir.c_str(); }
const wchar_t* DataDir(AnvilPlugin*) { return g_dataDir.c_str(); }

// The test's data folder, removed at the end while Bellows' threads may still write into it: the ready report runs
// on a thread of its own (the scenarios without the benchmark service do not wait for its end) and the writer
// threads never end. A file written meanwhile makes the removal fail; the throwing overload then ends the test in
// std::terminate (0xC0000409) after it passed. A folder left in %TEMP% is harmless.
void RemoveDataDir(const std::filesystem::path& data) {
    std::error_code error;
    std::filesystem::remove_all(data, error);
}

AnvilResult HookFunction(AnvilPlugin* self, AnvilSymbol fn, void*, void** next, AnvilChange** out) {
    return Request(self, "hook_function " + std::to_string(fn), next, out);
}
AnvilResult HookFunctionInnermost(AnvilPlugin* self, AnvilSymbol fn, void*, void** next, AnvilChange** out) {
    return Request(self, "hook_function_innermost " + std::to_string(fn), next, out);
}
AnvilResult MidHook(AnvilPlugin* self, AnvilSymbol site, AnvilCpuCallback, void*, AnvilChange** out) {
    return Request(self, "mid_hook " + std::to_string(site), nullptr, out);
}
AnvilResult ReplaceBlock(AnvilPlugin* self, AnvilSymbol block, AnvilCpuCallback, void*, AnvilChange** out) {
    return Request(self, "replace_block " + std::to_string(block), nullptr, out);
}
AnvilResult RedirectCall(AnvilPlugin* self, AnvilSymbol site, void*, void** next, AnvilChange** out) {
    return Request(self, "redirect_call " + std::to_string(site), next, out);
}
AnvilResult PatchBytes(AnvilPlugin* self, AnvilSymbol site, const void*, size_t, AnvilChange** out) {
    return Request(self, "patch_bytes " + std::to_string(site), nullptr, out);
}
AnvilResult SwapPointer(AnvilPlugin* self, AnvilSymbol slot, void*, void** previous, AnvilChange** out) {
    return Request(self, "swap_pointer " + std::to_string(slot), previous, out);
}
AnvilResult ReplaceImport(AnvilPlugin* self, const char* module, const char* function, void*, void** next,
                          AnvilChange** out) {
    assert(std::string(module) == "KERNEL32.dll" || std::string(module) == "pops_api.dll" ||
           std::string(module) == "tbb.dll");
    return Request(self, std::string("replace_import ") + function, next, out);
}
AnvilResult Unsupported() { return ANVIL_ERROR_UNSUPPORTED; }
AnvilResult HookFunctionAt(AnvilPlugin*, void*, const void*, size_t, void*, void**, AnvilChange**) { return Unsupported(); }
AnvilResult MidHookAt(AnvilPlugin*, void*, const void*, size_t, AnvilCpuCallback, void*, AnvilChange**) {
    return Unsupported();
}
AnvilResult Remove(AnvilPlugin*, AnvilChange* change) {
    std::lock_guard lock(g_mutex);
    const auto index = reinterpret_cast<std::uintptr_t>(change);
    if (index == 0 || index > g_changes.size() || !g_changes[index - 1].live) return ANVIL_ERROR_NOT_FOUND;
    g_changes[index - 1].live = false;
    return ANVIL_OK;
}
AnvilResult WrongPhase(AnvilPlugin*) { return ANVIL_ERROR_WRONG_PHASE; }
void NoGroup(AnvilPlugin*) {}
void* AddressOf(AnvilPlugin*, AnvilSymbol) { return g_symbolMemory; }
AnvilResult SymbolValue(AnvilPlugin*, AnvilSymbol, const char*, uint64_t* out) {
    *out = 0x40;  // an RVA inside this executable's headers: readable
    return ANVIL_OK;
}
// Each feature's "Check: ..." setting, as plugin/settings.toml names it. In "checks<k>" the check at index i
// is on when bit k of i + 1 is set: over checks0..checks4 every check has its own pattern, so a Feature(...)
// of src/plugin.cpp that reads another module's check shows that module's pattern in some scenario.
const std::pair<const char*, AnvilSetting> kChecks[] = {
    {"ram_prefetch", CFG_RAM_PREFETCH_CHECK},
    {"verifypath_listing", CFG_VERIFYPATH_LISTING_CHECK},
    {"listing_lookup", CFG_LISTING_LOOKUP_CHECK},
    {"exists_index", CFG_EXISTS_INDEX_CHECK},
    {"trigger_intern", CFG_TRIGGER_INTERN_CHECK},
    {"metascript_subst", CFG_METASCRIPT_SUBST_CHECK},
    {"metascript_blocks", CFG_METASCRIPT_BLOCKS_CHECK},
    {"attr_cache", CFG_ATTR_CACHE_CHECK},
    {"token_dict_cache", CFG_TOKEN_DICT_CACHE_CHECK},
    {"loc_index", CFG_LOC_INDEX_CHECK},
    {"range_witness", CFG_RANGE_WITNESS_CHECK},
    {"pops_pacing", CFG_POPS_PACING_CHECK},
    {"modifier_merge", CFG_MODIFIER_MERGE_CHECK},
    {"port_table", CFG_PORT_TABLE_CHECK},
    {"province_modifier_view", CFG_PROVINCE_MODIFIER_VIEW_CHECK},
    {"army_search_memo", CFG_ARMY_SEARCH_MEMO_CHECK},
    {"conquer_scan", CFG_CONQUER_SCAN_CHECK},
    {"diplo_scan", CFG_DIPLO_SCAN_CHECK},
    {"relation_month", CFG_RELATION_MONTH_CHECK},
    {"month_loops", CFG_MONTH_LOOPS_CHECK},
    {"modifier_reset_once", CFG_MODIFIER_RESET_ONCE_CHECK},
    {"modifier_reset_in_place", CFG_MODIFIER_RESET_IN_PLACE_CHECK},
    {"reform_validate", CFG_REFORM_VALIDATE_CHECK},
    {"govname_select", CFG_GOVNAME_SELECT_CHECK},
    {"trigger_switch_cache", CFG_TRIGGER_SWITCH_CACHE_CHECK},
    {"parfor_tasks", CFG_PARFOR_TASKS_CHECK},
    {"parfor_pool", CFG_PARFOR_POOL_CHECK},
    {"main_affinity", CFG_MAIN_AFFINITY_CHECK},
    {"province_flag_index", CFG_PROVINCE_FLAG_INDEX_CHECK},
    {"is_number", CFG_IS_NUMBER_CHECK},
    {"province_modifier_heap", CFG_PROVINCE_MODIFIER_HEAP_CHECK},
    {"variable_read", CFG_VARIABLE_READ_CHECK},
    {"variable_index", CFG_VARIABLE_INDEX_CHECK},
    {"variable_op", CFG_VARIABLE_OP_CHECK},
    {"province_view_leak", CFG_PROVINCE_VIEW_LEAK_CHECK},
    {"knowledge_index", CFG_KNOWLEDGE_INDEX_CHECK},
    {"save_compress", CFG_SAVE_COMPRESS_CHECK},
    {"transfer_skip", CFG_TRANSFER_SKIP_CHECK},
    {"save_checksum", CFG_SAVE_CHECKSUM_CHECK},
    {"save_parallel", CFG_SAVE_PARALLEL_CHECK},
    {"save_inflate", CFG_SAVE_INFLATE_CHECK},
    {"variable_write", CFG_VARIABLE_WRITE_CHECK},
    {"history_add", CFG_HISTORY_ADD_CHECK},
    {"fixed_read", CFG_FIXED_READ_CHECK},
    {"checksum_defer", CFG_CHECKSUM_DEFER_CHECK},
    {"unit_name_index", CFG_UNIT_NAME_INDEX_CHECK},
    {"rebel_pick_memo", CFG_REBEL_PICK_MEMO_CHECK},
    {"separatism_end", CFG_SEPARATISM_END_CHECK},
    {"land_maintenance", CFG_LAND_MAINTENANCE_CHECK},
    {"core_expiry", CFG_CORE_EXPIRY_CHECK},
    {"trade_access", CFG_TRADE_ACCESS_CHECK},
};
int ChecksBit() { return g_scenario.starts_with("checks") ? g_scenario.back() - '0' : -1; }
bool CheckOn(std::size_t index, int bit) { return (((index + 1) >> bit) & 1) != 0; }

int SettingBool(AnvilPlugin*, AnvilSetting setting) {
    if (const int bit = ChecksBit(); bit >= 0) {
        for (std::size_t i = 0; i < std::size(kChecks); ++i) {
            if (kChecks[i].second == setting) return CheckOn(i, bit) ? 1 : 0;
        }
    }
    // "available": every profile chosen (no ready event follows, so token_dict_profile's report never runs), no check.
    if (g_scenario == "available") {
        switch (setting) {
        case CFG_ZIP_PROFILE:
        case CFG_TOKEN_DICT_PROFILE:
        case CFG_RANGE_PROFILE:
        case CFG_TICK_PROFILE:
        case CFG_ARMY_SEARCH_PROFILE:
        case CFG_SCORE_PROBE:
        case CFG_MONTHLY_PROBE:
        case CFG_PROVINCE_LOOP_PROBE:
        case CFG_ALLOC_PROBE:
        case CFG_STAT_PROBE:
        case CFG_PARFOR_PROBE: return 1;
        default: return 0;
        }
    }
    switch (setting) {
    // token_dict_profile stays off: its ready report walks the (here fake) keyword tree.
    case CFG_ZIP_PROFILE:
    case CFG_RANGE_PROFILE:
    case CFG_TICK_PROFILE:
    case CFG_ARMY_SEARCH_PROFILE:
    case CFG_SCORE_PROBE:
    case CFG_MONTHLY_PROBE:
    case CFG_PROVINCE_LOOP_PROBE:
    case CFG_ALLOC_PROBE:
    case CFG_STAT_PROBE:
    case CFG_PARFOR_PROBE:
    case CFG_ATTR_CACHE_CHECK: return 1;
    default: return 0;
    }
}
// mimalloc_scope 0 is "menu" (Mode::Startup, also a benchmark field value); frame_pacing_input 0 is "draw".
int64_t SettingInt(AnvilPlugin*, AnvilSetting setting) { return setting == CFG_RAM_PREFETCH_BUDGET_MB ? 1024 : 0; }
double SettingFloat(AnvilPlugin*, AnvilSetting) { return 0.0; }
const char* SettingString(AnvilPlugin*, AnvilSetting) { return ""; }
// Anvil accepts frame_pacing's subscriptions; "available" fails on the warning a refusal logs.
AnvilResult SubscribeSetting(AnvilPlugin*, AnvilSetting, AnvilSettingCallback, void*) {
    return g_scenario == "available" ? ANVIL_OK : ANVIL_ERROR_WRONG_KIND;
}
// --- the stand-in module() of Anvil 1.22 and later ----------------------------
std::vector<std::string> g_moduleCalls;
std::set<std::string> g_manifestModules;  // the ids of plugin.toml's [[modules]], as Anvil knows them
unsigned char g_moduleHandles[128] = {};  // a distinct address per module (Anvil allows 128); the calls ignore `self`

// The `id` of each [[modules]] table of the built plugin's plugin.toml, in its order.
std::vector<std::string> ManifestModuleList(const fs::path& manifest) {
    std::vector<std::string> out;
    std::ifstream in(manifest);
    bool in_module = false;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("[")) in_module = line == "[[modules]]";
        if (in_module && line.starts_with("id = \"") && line.ends_with("\"")) out.push_back(line.substr(6, line.size() - 7));
    }
    return out;
}

// The slots of the Benchmark report's packed modes as Bellows 3.0 shipped them (plugin.toml's order on
// 5 December 2026). A field's name never changes its meaning: these stay where they are, and a module
// added later takes a slot after them.
constexpr const char* kShippedSlots[] = {
    "mimalloc", "open_warmup", "ram_prefetch", "verifypath_listing", "listing_lookup", "exists_index",
    "trigger_intern", "metascript_subst", "metascript_blocks", "attr_cache", "token_dict_cache", "text_lexer",
    "loc_index", "history_add", "fixed_read", "checksum_defer", "verifypath_session", "range_witness",
    "frame_pacing", "pops_pacing", "never_throttle", "modifier_merge", "port_table", "province_modifier_view",
    "army_search_memo", "conquer_scan", "diplo_scan", "relation_month", "month_loops", "modifier_reset_once",
    "reform_validate", "govname_select", "trigger_switch_cache", "province_flag_index", "is_number",
    "province_modifier_heap", "variable_read", "ets_lookup", "country_flag_scan", "timed_modifier_skip",
    "fleet_reach", "parfor_tasks", "parfor_pool", "favors_scan", "variable_op", "trade_power_skip",
    "same_federation", "building_modifier_share", "province_view_leak", "knowledge_index", "save_compress",
    "variable_write", "transfer_skip", "save_checksum", "save_inflate", "diagnostics"};
// Modules removed from plugin.toml since: their slots stay and read "off".
const std::set<std::string> kRemovedModules = {};

// src/mode_slots.hpp against plugin.toml: append-only, one slot per module, no slot for a name that is not one.
void CheckModeSlots(const std::vector<std::string>& manifest) {
    const std::size_t shipped = std::size(kShippedSlots);
    assert(std::size(sb::bench::kModeSlots) >= shipped);
    for (std::size_t i = 0; i < shipped; ++i) {
        if (std::string(sb::bench::kModeSlots[i]) != kShippedSlots[i]) {
            std::printf("mode slot %zu is %s, shipped as %s: slots are append-only\n", i, sb::bench::kModeSlots[i],
                        kShippedSlots[i]);
            assert(false);
        }
    }
    std::set<std::string> slots;
    for (const char* name : sb::bench::kModeSlots) {
        assert(slots.insert(name).second);  // one slot per module
        const bool known = std::find(manifest.begin(), manifest.end(), name) != manifest.end();
        if (!known && !kRemovedModules.contains(name)) {
            std::printf("mode slot %s is not a module of plugin.toml (a removed one goes in kRemovedModules)\n", name);
            assert(false);
        }
    }
    for (const auto& id : manifest) {
        if (!slots.contains(id)) {
            std::printf("module %s has no mode slot: append it to kModeSlots in src/mode_slots.hpp\n", id.c_str());
            assert(false);
        }
    }
    // 3 bits a slot below 2^53 in every field.
    assert(sb::bench::kModesPerField * 3 <= 53);
}

// The module's mode as the report's packed field `modes.<n>` holds it (the caller holds g_mutex).
std::string PackedMode(const std::string& module);

AnvilResult Module(AnvilPlugin*, const char* module, AnvilPlugin** out) {
    std::lock_guard lock(g_mutex);
    *out = nullptr;
    g_moduleCalls.push_back(module);
    const std::string id = module;
    // Anvil answers ANVIL_ERROR_NOT_DECLARED for an id plugin.toml does not declare: a typo in a
    // Feature("...") of src/plugin.cpp would leave that feature off at every start.
    if (!g_manifestModules.contains(id)) return ANVIL_ERROR_NOT_DECLARED;
    if (g_scenario == "available") {  // the player turned every module on
        *out = reinterpret_cast<AnvilPlugin*>(&g_moduleHandles[g_moduleCalls.size() % sizeof(g_moduleHandles)]);
        g_owners[*out] = id;
        return ANVIL_OK;
    }
    // open_warmup's and ram_prefetch's threads would read the game folder.
    if (id == "open_warmup" || id == "ram_prefetch" || id == "metascript_subst") return ANVIL_ERROR_DISABLED;
    if (g_scenario == "modules" && (id == "exists_index" || id == "never_throttle" || id == "diagnostics" ||
                                    id == "verifypath_session")) {
        return ANVIL_ERROR_DISABLED;
    }
    if (g_scenario == "nolisting" && id == "verifypath_listing") return ANVIL_ERROR_DISABLED;
    *out = reinterpret_cast<AnvilPlugin*>(&g_moduleHandles[g_moduleCalls.size() % sizeof(g_moduleHandles)]);
    g_owners[*out] = id;
    return ANVIL_OK;
}
AnvilResult RegisterService(AnvilPlugin*, const char*, uint32_t, const void*) { return ANVIL_OK; }
// --- the stand-in anvil.benchmark ---------------------------------------------
struct BenchField {
    uint32_t kind = 0;
    std::vector<std::string> options;
};
bool g_loading = false;  // inside anvil_plugin_load
std::map<std::string, BenchField> g_fields;
std::map<std::string, std::string> g_values;  // field -> value as text

std::string PackedMode(const std::string& module) {
    const auto* begin = std::begin(sb::bench::kModeSlots);
    const auto* end = std::end(sb::bench::kModeSlots);
    const auto* found = std::find_if(begin, end, [&](const char* name) { return module == name; });
    assert(found != end);
    const auto slot = static_cast<std::size_t>(found - begin);
    const std::string field = "modes." + std::to_string(slot / sb::bench::kModesPerField);
    const long long value = std::stoll(g_values.at(field));
    assert(value >= 0 && value < (1LL << 53));
    const auto code = static_cast<std::size_t>((value >> (3 * (slot % sb::bench::kModesPerField))) & 7);
    assert(code < std::size(sb::bench::kModeCodes));
    return sb::bench::kModeCodes[code];
}
std::vector<std::string> g_benchErrors;       // calls Anvil would refuse
int g_declares = 0, g_dones = 0;
std::string g_learning;
bool g_openCost = false;

// `group.field` or `field`, identifiers of [a-z0-9_], at most 64 characters.
bool BenchName(const char* name) {
    if (name == nullptr) return false;
    const std::string text = name;
    if (text.empty() || text.size() > ANVIL_BENCHMARK_MAX_NAME || text.front() == '.' || text.back() == '.') return false;
    int dots = 0;
    for (char c : text) {
        if (c == '.') {
            ++dots;
        } else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return dots <= 1;
}

AnvilResult BenchRefuse(const std::string& why) {  // under g_mutex
    g_benchErrors.push_back(why);
    std::printf("benchmark refused: %s\n", why.c_str());
    return ANVIL_ERROR_INVALID_ARGUMENT;
}

int BenchActive() { return 1; }
AnvilResult BenchDeclare(AnvilPlugin*, const AnvilBenchmarkField* fields, uint32_t count) {
    std::lock_guard lock(g_mutex);
    ++g_declares;
    if (!g_loading) return BenchRefuse("declare outside anvil_plugin_load");
    if (g_fields.size() + count > ANVIL_BENCHMARK_MAX_FIELDS) return BenchRefuse("more than 128 fields");
    std::map<std::string, BenchField> added;  // all or none
    for (uint32_t i = 0; i < count; ++i) {
        const AnvilBenchmarkField& f = fields[i];
        const std::string name = f.name != nullptr ? f.name : "";
        if (!BenchName(f.name)) return BenchRefuse("bad name '" + name + "'");
        if (g_fields.contains(name) || added.contains(name)) return BenchRefuse("declared twice: " + name);
        if (f.kind < ANVIL_BENCHMARK_INT || f.kind > ANVIL_BENCHMARK_FLAG) return BenchRefuse("bad kind: " + name);
        if (f.unit > ANVIL_BENCHMARK_UNIT_PERCENT) return BenchRefuse("bad unit: " + name);
        if ((f.kind == ANVIL_BENCHMARK_ENUM || f.kind == ANVIL_BENCHMARK_FLAG) && f.unit != ANVIL_BENCHMARK_UNIT_NONE) {
            return BenchRefuse("a unit on an enum or a flag: " + name);
        }
        if (f.label != nullptr && std::strlen(f.label) > ANVIL_BENCHMARK_MAX_LABEL) return BenchRefuse("long label: " + name);
        BenchField field{f.kind, {}};
        if (f.kind == ANVIL_BENCHMARK_ENUM) {
            if (f.options == nullptr || f.option_count == 0 || f.option_count > ANVIL_BENCHMARK_MAX_OPTIONS) {
                return BenchRefuse("bad option list: " + name);
            }
            for (uint32_t k = 0; k < f.option_count; ++k) {
                if (!BenchName(f.options[k]) || std::strchr(f.options[k], '.') != nullptr) {
                    return BenchRefuse("bad option of " + name);
                }
                field.options.emplace_back(f.options[k]);
            }
        } else if (f.options != nullptr || f.option_count != 0) {
            return BenchRefuse("options on a field that is not an enum: " + name);
        }
        added.emplace(name, std::move(field));
    }
    g_fields.merge(added);
    return ANVIL_OK;
}
AnvilResult BenchSet(const char* field, uint32_t kind, const std::string& value) {
    std::lock_guard lock(g_mutex);
    const auto found = field != nullptr ? g_fields.find(field) : g_fields.end();
    if (found == g_fields.end()) return BenchRefuse(std::string("not declared: ") + (field ? field : "(null)"));
    if (found->second.kind != kind) return BenchRefuse(std::string("wrong kind: ") + field);
    if (g_dones != 0) return BenchRefuse(std::string("set after done(): ") + field);
    const auto& options = found->second.options;
    if (kind == ANVIL_BENCHMARK_ENUM && std::find(options.begin(), options.end(), value) == options.end()) {
        return BenchRefuse(std::string("not an option of ") + field + ": " + value);
    }
    g_values[field] = value;
    return ANVIL_OK;
}
AnvilResult BenchSetInt(AnvilPlugin*, const char* field, int64_t value) {
    return BenchSet(field, ANVIL_BENCHMARK_INT, std::to_string(value));
}
AnvilResult BenchSetNumber(AnvilPlugin*, const char* field, double value) {
    if (!std::isfinite(value)) {
        std::lock_guard lock(g_mutex);
        return BenchRefuse(std::string("not finite: ") + (field ? field : "(null)"));
    }
    return BenchSet(field, ANVIL_BENCHMARK_NUMBER, std::to_string(value));
}
AnvilResult BenchSetEnum(AnvilPlugin*, const char* field, const char* option) {
    return BenchSet(field, ANVIL_BENCHMARK_ENUM, option != nullptr ? option : "");
}
AnvilResult BenchSetFlag(AnvilPlugin*, const char* field, int value) {
    return BenchSet(field, ANVIL_BENCHMARK_FLAG, value ? "true" : "false");
}
AnvilResult BenchDone(AnvilPlugin*) {
    std::lock_guard lock(g_mutex);
    ++g_dones;
    return ANVIL_OK;
}
AnvilResult BenchLearning(AnvilPlugin*, const char* reason) {
    std::lock_guard lock(g_mutex);
    if (!BenchName(reason) || std::strchr(reason, '.') != nullptr) return BenchRefuse("bad learning reason");
    if (g_dones != 0) return BenchRefuse("learning() after done()");
    g_learning = reason;
    return ANVIL_OK;
}
AnvilResult BenchOpenCost(AnvilPlugin*, uint64_t, double ms) {
    std::lock_guard lock(g_mutex);
    if (!std::isfinite(ms) || ms < 0) return BenchRefuse("bad open cost");
    if (g_dones != 0) return BenchRefuse("open_cost() after done()");
    g_openCost = true;
    return ANVIL_OK;
}
const AnvilBenchmarkService g_benchmark = {sizeof(AnvilBenchmarkService), BenchActive, BenchDeclare,
                                           BenchSetInt, BenchSetNumber, BenchSetEnum, BenchSetFlag,
                                           BenchDone, BenchLearning, BenchOpenCost};

// An Anvil older than 1.4 (scenario "old") has no anvil.benchmark: get_service returns NULL.
const void* GetService(AnvilPlugin*, const char* name, uint32_t version) {
    if (g_scenario == "old" || std::string(name) != ANVIL_BENCHMARK_SERVICE || version != ANVIL_BENCHMARK_SERVICE_VERSION) {
        return nullptr;
    }
    return &g_benchmark;
}
AnvilResult Subscribe(AnvilPlugin*, const char* event, AnvilEventCallback callback, void* context) {
    if (std::string(event) == ANVIL_GAME_EVENT_SESSION) {
        g_session = callback;
        g_sessionContext = context;
        return ANVIL_OK;
    }
    if (std::string(event) == ANVIL_GAME_EVENT_FRAME) {
        g_frame = callback;
        g_frameContext = context;
        return ANVIL_OK;
    }
    assert(std::string(event) == ANVIL_GAME_EVENT_READY);
    g_ready = callback;
    g_readyContext = context;
    return ANVIL_OK;
}
AnvilResult Publish(AnvilPlugin*, const char*, const void*) { return ANVIL_OK; }

bool Logged(const std::string& text) {
    std::lock_guard lock(g_mutex);
    for (const auto& line : g_log) {
        if (line.find(text) != std::string::npos) return true;
    }
    return false;
}

bool Live(const std::string& what) {
    for (const auto& c : g_changes) {
        if (c.live && c.what == what) return true;
    }
    return false;
}

// Whether a live change `what` was requested through the handle of `module` (two modules may chain one hook).
bool OwnedBy(const std::string& what, const std::string& module) {
    for (const auto& c : g_changes) {
        if (c.live && c.what == what && c.owner == module) return true;
    }
    std::printf("%s: no live change requested by %s\n", what.c_str(), module.c_str());
    return false;
}

// Diagnostics' profiles: each has an entry in the modules line, none is a module of plugin.toml.
const char* const kProfiles[] = {"zip_profile", "token_dict_profile", "range_profile", "tick_profile",
                                 "army_search_profile", "score_probe", "monthly_probe", "province_loop_probe",
                                 "alloc_probe", "stat_probe", "parfor_probe"};

// The last "modules: a=on, b=off, ..." line of the log as module -> mode.
std::map<std::string, std::string> LoggedModules() {
    std::lock_guard lock(g_mutex);
    std::map<std::string, std::string> modes;
    for (const auto& line : g_log) {
        if (!line.starts_with("modules: ")) continue;
        modes.clear();
        for (std::size_t start = 9; start < line.size();) {
            std::size_t end = line.find(", ", start);
            if (end == std::string::npos) end = line.size();
            const std::string entry = line.substr(start, end - start);
            const std::size_t eq = entry.find('=');
            assert(eq != std::string::npos);
            modes[entry.substr(0, eq)] = entry.substr(eq + 1);
            start = end + 2;
        }
    }
    return modes;
}

// The modules line has an entry for every module of plugin.toml but Diagnostics and for every profile, and no
// other; each mode is the one `expected` names, or "on". A new module that starts "on" against the stand-in host
// needs no change here, so two module pull requests no longer edit the same line of this test.
bool ModulesAre(const std::map<std::string, std::string>& expected) {
    const auto logged = LoggedModules();
    std::set<std::string> names(std::begin(kProfiles), std::end(kProfiles));
    for (const auto& module : g_manifestModules) {
        if (module != "diagnostics") names.insert(module);
    }
    bool ok = !logged.empty();
    if (!ok) std::printf("no \"modules:\" line in the log\n");
    for (const auto& [module, mode] : expected) {
        if (!names.contains(module)) {
            std::printf("%s: expected %s, but it is neither a module of plugin.toml nor a profile\n", module.c_str(),
                        mode.c_str());
            ok = false;
        }
    }
    for (const auto& name : names) {
        const auto want = expected.find(name);
        const std::string mode = want == expected.end() ? "on" : want->second;
        const auto it = logged.find(name);
        if (it == logged.end()) {
            std::printf("%s: not in the modules line (expected %s)\n", name.c_str(), mode.c_str());
            ok = false;
        } else if (it->second != mode) {
            std::printf("%s=%s in the modules line, expected %s\n", name.c_str(), it->second.c_str(), mode.c_str());
            ok = false;
        }
    }
    for (const auto& [module, mode] : logged) {
        if (!names.contains(module)) {
            std::printf("%s=%s in the modules line: neither a module of plugin.toml nor a profile\n", module.c_str(),
                        mode.c_str());
            ok = false;
        }
    }
    return ok;
}

// "1.28.0" as {1, 28, 0}; whatever follows the patch number (a pre-release) is ignored.
std::array<int, 3> Version(const std::string& text) {
    std::array<int, 3> out{};
    std::sscanf(text.c_str(), "%d.%d.%d", &out[0], &out[1], &out[2]);
    return out;
}

// The version in plugin.toml's `anvil = ">=x.y.z"`, or "" when the line has another form.
std::string AnvilRequirement(const fs::path& manifest) {
    std::ifstream in(manifest);
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with("[")) break;  // the top-level keys come first
        if (line.starts_with("anvil = \">=")) {
            const std::size_t end = line.find('"', 11);
            if (end != std::string::npos) return line.substr(11, end - 11);
        }
    }
    return "";
}

// "available": every module of plugin.toml, and every profile of Diagnostics, runs after the load. Prints the
// module line as a table, then each problem; returns the exit code.
int CheckAvailable(const fs::path& manifest) {
    std::lock_guard lock(g_mutex);
    std::vector<std::string> problems;
    std::vector<std::pair<std::string, std::string>> entries;
    for (const auto& line : g_loadLog) {
        if (!line.starts_with("modules: ")) continue;
        entries.clear();
        for (std::size_t start = 9; start < line.size();) {
            std::size_t end = line.find(", ", start);
            if (end == std::string::npos) end = line.size();
            const std::string entry = line.substr(start, end - start);
            const std::size_t eq = entry.find('=');
            entries.emplace_back(entry.substr(0, eq), eq == std::string::npos ? "" : entry.substr(eq + 1));
            start = end + 2;
        }
    }
    std::printf("\nhost: Anvil %s, AnvilHost of the pinned SDK (%zu bytes), every module turned on\n", SB_ANVIL_VERSION,
                sizeof(AnvilHost));
    if (entries.empty()) problems.push_back("no \"modules:\" line in the log");
    std::set<std::string> listed;
    for (const auto& [module, mode] : entries) {
        std::printf("  %-24s %s\n", module.c_str(), mode.c_str());
        listed.insert(module);
        if (mode == "off" || mode == "FAILED" || mode.empty()) problems.push_back(module + "=" + mode);
    }
    // Diagnostics has no entry of its own: its profiles show it, and it logs that it is on.
    bool diagnostics = false;
    for (const auto& line : g_loadLog) {
        if (line.starts_with("diagnostics on")) diagnostics = true;
        if (line.find("module off") != std::string::npos || line.find("needs Anvil") != std::string::npos) {
            problems.push_back("logged: " + line);
        }
    }
    std::printf("  %-24s %s\n", "diagnostics", diagnostics ? "on" : "off");
    if (!diagnostics) problems.push_back("diagnostics=off");
    for (const auto& id : g_manifestModules) {
        if (id != "diagnostics" && !listed.contains(id)) problems.push_back(id + ": not in the \"modules:\" line");
    }
    for (const auto& line : g_warnings) problems.push_back("warning: " + line);
    // Anvil refuses the whole plugin when plugin.toml asks for more than the host is.
    const std::string required = AnvilRequirement(manifest);
    if (required.empty()) {
        problems.push_back("plugin.toml: no anvil = \">=x.y.z\" requirement");
    } else if (Version(required) > Version(SB_ANVIL_VERSION)) {
        problems.push_back("plugin.toml needs Anvil " + required + ", the pinned SDK is " + SB_ANVIL_VERSION);
    }
    if (!problems.empty()) {
        std::printf("NOT ALL MODULES AVAILABLE against Anvil %s:\n", SB_ANVIL_VERSION);
        for (const auto& p : problems) std::printf("  %s\n", p.c_str());
        return 1;
    }
    std::printf("all modules available: %zu of plugin.toml (%zu entries in the module line), Anvil %s; plugin.toml "
                "needs >=%s\n",
                g_manifestModules.size(), entries.size(), SB_ANVIL_VERSION, required.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    assert(argc == 4);
    g_scenario = argv[3];
    g_pluginDir = fs::absolute(argv[2]).wstring();
    const std::vector<std::string> manifest = ManifestModuleList(fs::absolute(argv[2]) / "plugin.toml");
    g_manifestModules = std::set<std::string>(manifest.begin(), manifest.end());
    CheckModeSlots(manifest);
    const fs::path data = fs::temp_directory_path() / ("sb-load-test-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(data);
    fs::create_directories(data);
    g_dataDir = data.wstring();
    // A 0.7.0 file left in the data folder ("ok" only): 2.0 does not read it, but says so.
    if (g_scenario == "ok") std::ofstream(data / "config.toml", std::ios::binary) << "[modules]\nmetascript_subst = \"off\"\n";

    AnvilGameInfo game{};
    game.size = sizeof(game);
    game.build_id = "eu4-1.37.5-steam-win64";
    game.image_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    game.image_size = 0x1000;
    AnvilHost host{};
    host.size = sizeof(host);
    host.api_version = ANVIL_API_VERSION;
    host.anvil_version = SB_ANVIL_VERSION;
    host.game = &game;
    host.log = Log;
    host.plugin_dir = PluginDir;
    host.data_dir = DataDir;
    host.hook_function = HookFunction;
    host.mid_hook = MidHook;
    host.replace_block = ReplaceBlock;
    host.redirect_call = RedirectCall;
    host.patch_bytes = PatchBytes;
    host.swap_pointer = SwapPointer;
    host.replace_import = ReplaceImport;
    host.hook_function_at = HookFunctionAt;
    host.mid_hook_at = MidHookAt;
    host.remove = Remove;
    host.begin_group = WrongPhase;
    host.commit_group = WrongPhase;
    host.abort_group = NoGroup;
    host.address_of = AddressOf;
    host.symbol_value = SymbolValue;
    host.setting_bool = SettingBool;
    host.setting_int = SettingInt;
    host.setting_float = SettingFloat;
    host.setting_string = SettingString;
    host.subscribe_setting = SubscribeSetting;
    host.register_service = RegisterService;
    host.get_service = GetService;
    host.subscribe = Subscribe;
    host.publish = Publish;
    host.module = Module;
    host.hook_function_innermost = HookFunctionInnermost;  // the whole AnvilHost of the pinned SDK (Anvil 1.28.0)

    HMODULE dll = LoadLibraryW(fs::absolute(argv[1]).wstring().c_str());
    assert(dll != nullptr);
    const auto load = reinterpret_cast<AnvilResult (*)(const AnvilHost*, AnvilPlugin*)>(
        GetProcAddress(dll, "anvil_plugin_load"));
    assert(load != nullptr);
    g_owners[&host] = "bellows";
    g_loadThread = GetCurrentThreadId();
    g_loading = true;
    assert(load(&host, reinterpret_cast<AnvilPlugin*>(&host)) == ANVIL_OK);  // a failed module never fails the load
    g_loading = false;

    // config.toml is named in the log only when it is there, and left as it is.
    assert(Logged("anvil/data/bellows/config.toml (Bellows 0.7.0 and earlier) is no longer read") == (g_scenario == "ok"));
    assert(fs::exists(data / "config.toml") == (g_scenario == "ok") && !fs::exists(data / "settings.toml"));

    if (g_scenario == "available") {
        const int code = CheckAvailable(fs::absolute(argv[2]) / "plugin.toml");
        std::fflush(stdout);
        RemoveDataDir(data);
        // open_warmup's and ram_prefetch's threads may still run: leave without waiting for them.
        TerminateProcess(GetCurrentProcess(), code);
    }

    if (g_scenario == "nolisting") {
        // listing_lookup depends on verifypath_listing: with that module off it is off as well, not "FAILED",
        // in the log and in the benchmark's mode field, and its code did not run.
        assert(Logged("listing_lookup: needs verifypath_listing, which is off; module off"));
        std::string line;
        {
            std::lock_guard lock(g_mutex);
            for (const auto& l : g_log) {
                if (l.starts_with("modules: ")) line = l;
            }
        }
        assert(line.starts_with("modules: mimalloc=startup, open_warmup=off, ram_prefetch=off, verifypath_listing=off, "
                                "listing_lookup=off, exists_index=on"));
        // verifypath_session has nothing to keep answering without verifypath_listing, so it shows off too.
        assert(Logged("verifypath_session: needs verifypath_listing, which is off; module off"));
        assert(line.ends_with(", verifypath_session=off"));
        // listing_lookup's own blocks (realDir's stat, the directory archiver's openRead) were never requested.
        assert(!Live("replace_block " + std::to_string(SYM_REALDIR_STAT_CALL)));
        assert(!Live("replace_block " + std::to_string(SYM_DIR_OPENREAD_CALL)));
        assert(!Live("replace_block " + std::to_string(SYM_VERIFYPATH_STAT_CALL)));
        {
            std::lock_guard lock(g_mutex);
            assert(PackedMode("listing_lookup") == "off" && PackedMode("verifypath_listing") == "off");
            assert(PackedMode("verifypath_session") == "off");
        }
        std::printf("plugin load (%s) ok\n", g_scenario.c_str());
        std::fflush(stdout);
        RemoveDataDir(data);
        TerminateProcess(GetCurrentProcess(), 0);
    }

    if (const int bit = ChecksBit(); bit >= 0) {
        // With Diagnostics on, each feature runs as "verify" exactly when its own check is on.
        std::map<std::string, std::string> logged;
        {
            std::lock_guard lock(g_mutex);
            for (const auto& line : g_log) {
                if (!line.starts_with("modules: ")) continue;
                std::size_t start = 9;
                while (start < line.size()) {
                    std::size_t end = line.find(", ", start);
                    if (end == std::string::npos) end = line.size();
                    const std::string entry = line.substr(start, end - start);
                    const std::size_t eq = entry.find('=');
                    assert(eq != std::string::npos);
                    logged[entry.substr(0, eq)] = entry.substr(eq + 1);
                    start = end + 2;
                }
            }
        }
        for (std::size_t i = 0; i < std::size(kChecks); ++i) {
            const std::string module = kChecks[i].first;
            // The core keeps these two off in every scenario.
            const bool off = module == "ram_prefetch" || module == "metascript_subst";
            const std::string expected = off ? "off" : CheckOn(i, bit) ? "verify" : "on";
            std::printf("%s=%s (expected %s)\n", module.c_str(), logged[module].c_str(), expected.c_str());
            assert(logged.at(module) == expected);
        }
        std::printf("plugin load (%s) ok\n", g_scenario.c_str());
        std::fflush(stdout);
        RemoveDataDir(data);
        TerminateProcess(GetCurrentProcess(), 0);
    }

    const bool modules = g_scenario == "modules";
    // Diagnostics on: the profiles chosen in its settings run, and attr_cache's check makes it "verify".
    const std::string diag = modules ? "off" : "on";
    const bool refuse = g_scenario == "refuse";
    // Every module not named here starts "on" (ModulesAre).
    std::map<std::string, std::string> expected = {
        {"mimalloc", refuse ? "FAILED" : "startup"}, {"open_warmup", "off"}, {"ram_prefetch", "off"},
        {"trigger_intern", refuse ? "FAILED" : "on"}, {"metascript_subst", "off"},
        {"attr_cache", modules ? "on" : "verify"}, {"never_throttle", diag},
        {"province_modifier_heap", refuse ? "off" : "on"}, {"verifypath_session", modules ? "off" : "on"}};
    for (const char* profile : kProfiles) expected[profile] = diag;
    expected["token_dict_profile"] = "off";
    if (refuse) expected["monthly_probe"] = expected["alloc_probe"] = "FAILED";
    if (modules) expected["exists_index"] = "off";
    {
        // Every module of [[modules]] asked once, Diagnostics and verifypath_session included, none of the profiles.
        std::lock_guard lock(g_mutex);
        // The code asks for exactly plugin.toml's modules, each once.
        assert(g_moduleCalls.size() == g_manifestModules.size());
        const std::set<std::string> asked(g_moduleCalls.begin(), g_moduleCalls.end());
        assert(asked == g_manifestModules && asked.contains("mimalloc") && asked.contains("checksum_defer") &&
               asked.contains("diagnostics") && asked.contains("verifypath_session"));
        for (const char* d : kProfiles) {
            assert(!asked.contains(d));
        }
    }
    // The modules line: exists_index off in "modules"; mimalloc and trigger_intern FAILED in "refuse".
    assert(ModulesAre(expected));
    if (modules) {
        // exists_index turned off, never_throttle not turned on, Diagnostics off: their code did not run.
        assert(!Live("swap_pointer " + std::to_string(SYM_FS_EXISTS_SLOT)));
        assert(!Logged("diagnostics on"));
        // verifypath_session off: verifypath_listing stops answering at the ready event (no writer thread).
        assert(Live("replace_block " + std::to_string(SYM_VERIFYPATH_STAT_CALL)));
        assert(!Logged("verifypath_listing: also after the game is ready"));
        // The profiles' own hooks (the daily tick is also frame_pacing's and pops_pacing's).
        for (auto s : {SYM_ARMY_SEARCH, SYM_SCORE_MOVE, SYM_MONTHLY_TICK, SYM_COUNTRY_MONTH, SYM_RANGE_MIN_DISTANCE}) {
            assert(!Live("hook_function " + std::to_string(s)));
        }
        assert(!Live("swap_pointer " + std::to_string(SYM_ZIP_IO_READ_SLOT)));
    }
    // text_lexer starts on a host whose AnvilHost ends with hook_function_innermost (Anvil 1.28.0).
    assert(!Logged("text_lexer: needs Anvil 1.28.0 or newer (innermost hooks); module off"));
    assert(Live("hook_function_innermost " + std::to_string(SYM_TEXT_LEXER_GET_TOK)));
    // ets_lookup: innermost hooks of the slot lookup and of the country-modifier read.
    assert(Live("hook_function_innermost " + std::to_string(SYM_ETS_TABLE_LOOKUP)));
    assert(Live("hook_function_innermost " + std::to_string(SYM_COUNTRY_MODIFIERS_READ)));
    // country_flag_scan: an innermost hook of the country flag test.
    assert(Live("hook_function_innermost " + std::to_string(SYM_COUNTRY_FLAG_TEST)));
    // timed_modifier_skip: an innermost hook of the prune, hooks of the add and of the province member read.
    assert(Live("hook_function_innermost " + std::to_string(SYM_TIMED_MODIFIER_PRUNE)));
    assert(Live("hook_function " + std::to_string(SYM_TIMED_MODIFIER_ADD)));
    assert(Live("hook_function " + std::to_string(SYM_PROVINCE_READ_MEMBER)));
    // fleet_reach: an innermost hook of the loop body, a hook of the loop.
    assert(Live("hook_function_innermost " + std::to_string(SYM_FLEET_REACH_BODY)));
    assert(Live("hook_function " + std::to_string(SYM_FLEET_REACH_PARALLEL_FOR)));
    // favors_scan: an innermost hook of the favor update and a hook of its parallel loop.
    assert(Live("hook_function_innermost " + std::to_string(SYM_FAVORS_UPDATE)));
    assert(Live("hook_function " + std::to_string(SYM_FAVORS_PARALLEL_FOR)));
    // trade_power_skip: an innermost hook of the trade power, hooks of the two cache resets (the two
    // modifier recalculations are hooked by other modules too).
    assert(Live("hook_function_innermost " + std::to_string(SYM_TRADE_POWER_RECALC)));
    assert(Live("hook_function " + std::to_string(SYM_PROVINCE_CLEAR_CACHED)));
    assert(Live("hook_function " + std::to_string(SYM_COUNTRY_CLEAR_CACHED)));
    // same_federation: an innermost hook of the federation test.
    assert(Live("hook_function_innermost " + std::to_string(SYM_SAME_FEDERATION)));
    // cannon_merge: the country merge of the fleet cannon count redirected.
    assert(Live("redirect_call " + std::to_string(SYM_CANNON_COUNTRY_MERGE_CALL)));
    // save_parallel: the two loop starts, the inlined holder sites and the two holders; the mid hook at the end of
    // the game state, and its check's.
    for (auto s : {SYM_SAVE_PARALLEL_PROVINCES, SYM_SAVE_PARALLEL_COUNTRIES, SYM_SAVE_DATE_HOLDER_COOLDOWN_STORE,
                   SYM_SAVE_DATE_HOLDER_COOLDOWN_OBJECT, SYM_SAVE_DATE_HOLDER_COUNTRY_COOLDOWN,
                   SYM_SAVE_DATE_HOLDER_IDEA_DATES_STORE, SYM_SAVE_DATE_HOLDER_IDEA_DATES_OBJECT}) {
        assert(Live("replace_block " + std::to_string(s)));
    }
    assert(Live("mid_hook " + std::to_string(SYM_SAVE_PARALLEL_JOIN)));
    assert(Live("hook_function " + std::to_string(SYM_SAVE_DATE_HOLDER)));
    assert(Live("hook_function " + std::to_string(SYM_SAVE_STATUS_HOLDER)));
    // save_wake: the helper's update function and the tbb thread join.
    assert(Live("hook_function " + std::to_string(SYM_SAVE_UPDATE_FUNC)));
    assert(Live("replace_import ?join@tbb_thread_v3@internal@tbb@@QEAAXXZ"));
    // building_modifier_share: the five calls of 0x95DCC0 redirected.
    for (auto s : {SYM_BUILDING_MODIFIER_NEW_A, SYM_BUILDING_MODIFIER_COPY_A, SYM_BUILDING_MODIFIER_NEW_B,
                   SYM_BUILDING_MODIFIER_COPY_B, SYM_BUILDING_MODIFIER_MERGE, SYM_BUILDING_MODIFIER_ADD}) {
        assert(Live("redirect_call " + std::to_string(s)));
    }
    // rebel_pick_memo: the call of the rebel type pick redirected, the two loop effects it alone hooks.
    assert(Live("redirect_call " + std::to_string(SYM_REBEL_PICK_CALL)));
    assert(Live("hook_function " + std::to_string(SYM_TRADE_NODE_MEMBER_EFFECT)));
    assert(Live("hook_function " + std::to_string(SYM_REGION_EFFECT)));
    // unit_name_index: a hook of 0x2CE9D0 and its two unit walks replaced; with its check on, mid hooks at the
    // walks instead, so the game's own walks run.
    {
        bool check = false;
        for (std::size_t i = 0; i < std::size(kChecks); ++i) {
            if (std::string(kChecks[i].first) == "unit_name_index") check = ChecksBit() >= 0 && CheckOn(i, ChecksBit());
        }
        const std::string walk = check ? "mid_hook " : "replace_block ";
        const std::string other = check ? "replace_block " : "mid_hook ";
        assert(Live("hook_function " + std::to_string(SYM_UNIT_NAME_GENERATE)));
        assert(Live(walk + std::to_string(SYM_UNIT_NAME_WALK1)) && Live(walk + std::to_string(SYM_UNIT_NAME_WALK2)));
        assert(!Live(other + std::to_string(SYM_UNIT_NAME_WALK1)) && !Live(other + std::to_string(SYM_UNIT_NAME_WALK2)));
    }
    // modifier_add_calc_once: redirects of steps 1 and 3 of the add effect (the two recalculations are hooked by
    // other modules too).
    assert(Live("redirect_call " + std::to_string(SYM_MODIFIER_ADD_CALC_ONCE_ADD_CALL)));
    assert(Live("redirect_call " + std::to_string(SYM_MODIFIER_ADD_CALC_ONCE_RECALC_CALL)));
    if (!modules && g_scenario != "refuse") {
        assert(Logged("diagnostics on"));
        assert(Logged("verifypath_listing: also after the game is ready"));
        for (const char* f : {"HeapFree", "HeapReAlloc", "HeapSize", "HeapAlloc", "GetFileAttributesExW",
                              "GetFileAttributesA"}) {
            assert(Live(std::string("replace_import ") + f));
        }
        assert(Live("replace_block " + std::to_string(SYM_VERIFYPATH_STAT_CALL)));
        assert(Live("swap_pointer " + std::to_string(SYM_FS_EXISTS_SLOT)));
        assert(Live("swap_pointer " + std::to_string(SYM_ZIP_IO_READ_SLOT)));
        assert(Live("redirect_call " + std::to_string(SYM_TRIGGER_INTERN_CALL_A)));
        assert(Live("redirect_call " + std::to_string(SYM_TRIGGER_INTERN_CALL_B)));
        assert(Live("redirect_call " + std::to_string(SYM_TOKEN_LOOKUP_TOKENIZER_CALL)));
        assert(Live("redirect_call " + std::to_string(SYM_VARIABLE_OP_CHANGE_CALL)));
        assert(Live("redirect_call " + std::to_string(SYM_VARIABLE_OP_DIVIDE_CALL)));
        assert(Live("redirect_call " + std::to_string(SYM_METASCRIPT_BLOCKS_CALL)));
        assert(Live("hook_function " + std::to_string(SYM_RANGE_MIN_DISTANCE)));
        assert(Live("redirect_call " + std::to_string(SYM_RANGE_CHECK_CALL)));
        assert(Live("mid_hook " + std::to_string(SYM_NESTED_FRAME_COMPARE)));
        assert(Live("mid_hook " + std::to_string(SYM_NESTED_FRAME_RENDER)));
        assert(Live("hook_function " + std::to_string(SYM_DAILY_TICK)));
        assert(Live("hook_function " + std::to_string(SYM_NESTED_FRAME_CHECK)));
        assert(Live("hook_function " + std::to_string(SYM_AI_JOB)));
        assert(Live("hook_function " + std::to_string(SYM_AI_COUNTRY)));
        assert(Live("hook_function " + std::to_string(SYM_ARMY_SEARCH)));
        assert(Live("hook_function " + std::to_string(SYM_SCORE_MOVE)));
        assert(Live("hook_function " + std::to_string(SYM_SCORE_STRENGTH)));
        assert(Live("hook_function " + std::to_string(SYM_SCORE_TABLE)));
        assert(Live("hook_function " + std::to_string(SYM_MONTHLY_TICK)));
        assert(Live("hook_function " + std::to_string(SYM_COUNTRY_MONTH)));
        assert(Live("hook_function " + std::to_string(SYM_PROVINCE_MONTH)));
        assert(Live("hook_function " + std::to_string(SYM_UNITS_MONTH)));
        assert(Live("hook_function " + std::to_string(SYM_PORT_TABLE)));
        assert(Live("hook_function " + std::to_string(SYM_MODIFIER_MERGE)));
        assert(Live("hook_function " + std::to_string(SYM_GAME_RANDOM)));
        assert(Live("hook_function " + std::to_string(SYM_COUNTRY_DAY)));
        assert(Live("hook_function " + std::to_string(SYM_COUNTRY_MODIFIERS)));
        // A feature's changes belong to its own module's handle, a profile's to Diagnostics'.
        assert(OwnedBy("replace_block " + std::to_string(SYM_VERIFYPATH_STAT_CALL), "verifypath_listing"));
        assert(OwnedBy("swap_pointer " + std::to_string(SYM_FS_EXISTS_SLOT), "exists_index"));
        assert(OwnedBy("redirect_call " + std::to_string(SYM_TRIGGER_INTERN_CALL_A), "trigger_intern"));
        assert(OwnedBy("redirect_call " + std::to_string(SYM_METASCRIPT_BLOCKS_CALL), "metascript_blocks"));
        assert(OwnedBy("hook_function " + std::to_string(SYM_PORT_TABLE), "port_table"));
        assert(OwnedBy("hook_function " + std::to_string(SYM_MODIFIER_MERGE), "modifier_merge"));
        // The value lookup is a prototype behind modifier_value_scan, which the stand-in host leaves off.
        assert(!Live("hook_function " + std::to_string(SYM_MODIFIER_VALUE)));
        // The border distance pass is a prototype behind border_distance_pairs, off as well.
        assert(!Live("hook_function " + std::to_string(SYM_BORDER_DISTANCE_UPDATE)));
        // The fort test's route walk is a prototype behind army_route_walk, off as well.
        assert(!Live("mid_hook " + std::to_string(SYM_ROUTE_WALK)));
        assert(OwnedBy("swap_pointer " + std::to_string(SYM_ZIP_IO_READ_SLOT), "diagnostics"));
        for (auto s : {SYM_ARMY_SEARCH, SYM_SCORE_MOVE, SYM_MONTHLY_TICK, SYM_COUNTRY_MONTH, SYM_RANGE_MIN_DISTANCE}) {
            assert(OwnedBy("hook_function " + std::to_string(s), "diagnostics"));
        }
    } else if (!modules) {
        // HeapAlloc refused: the three heap imports mimalloc already had are removed. The
        // second trigger_intern site refused: the first one is removed. The rest stays.
        for (const char* f : {"HeapFree", "HeapReAlloc", "HeapSize", "HeapAlloc"}) {
            assert(!Live(std::string("replace_import ") + f));
        }
        assert(!Live("redirect_call " + std::to_string(SYM_TRIGGER_INTERN_CALL_A)));
        // monthly_probe's last hook refused: none of its hooks stays, the random draw's included (its
        // detour would call a null `next`).
        for (auto s : {SYM_GAME_RANDOM, SYM_MONTHLY_TICK, SYM_COUNTRY_MONTH, SYM_PROVINCE_MONTH, SYM_UNITS_MONTH,
                       SYM_COUNTRY_DAY, SYM_COUNTRY_DAY_ARMIES}) {
            assert(!Live("hook_function " + std::to_string(s)));
        }
        assert(Live("replace_import GetFileAttributesExW"));
        assert(Live("replace_block " + std::to_string(SYM_VERIFYPATH_STAT_CALL)));
    }

    // metascript_subst is off, so neither of its sites was requested.
    assert(!Live("redirect_call " + std::to_string(SYM_METASCRIPT_CALL_A)));

    // anvil-game's ready event: the modules stop and report on a thread of their own.
    assert(g_ready != nullptr);
    g_ready(ANVIL_GAME_EVENT_READY, nullptr, g_readyContext);
    for (int i = 0; i < 100 && !Logged("trigger_intern: map size"); ++i) Sleep(50);
    assert(Logged("trigger_intern: map size"));

    // mimalloc = "startup" returns freed pages at the ready event and at each session event.
    assert(g_session != nullptr);
    const AnvilGameSession started = {sizeof(AnvilGameSession), ANVIL_GAME_SESSION_STARTED, 0, 0};
    g_session(ANVIL_GAME_EVENT_SESSION, &started, g_sessionContext);
    const bool collects = g_scenario != "refuse";  // refuse: mimalloc failed
    assert(Logged("mimalloc: freed pages returned at ready") == collects);
    assert(Logged("mimalloc: freed pages returned at session start") == collects);
    // The frame handler (mimalloc = "startup" only) collects nothing while little was freed.
    assert(g_frame != nullptr);
    const AnvilGameFrame frame = {sizeof(AnvilGameFrame), 0, 1};
    g_frame(ANVIL_GAME_EVENT_FRAME, &frame, g_frameContext);
    assert(!Logged("mimalloc: freed pages returned at 64 MiB freed"));

    // The benchmark: fields declared in load(), every call one Anvil accepts, done() at the end of the report.
    if (g_scenario == "old") {
        assert(!Logged("benchmark"));  // Bellows runs as before; the log has nothing about the missing service
    } else {
        for (int i = 0; i < 100; ++i) {
            {
                std::lock_guard lock(g_mutex);
                if (g_dones != 0) break;
            }
            Sleep(50);
        }
        std::lock_guard lock(g_mutex);
        std::printf("benchmark: %zu fields declared, %zu set, %zu of %u free\n", g_fields.size(), g_values.size(),
                    ANVIL_BENCHMARK_MAX_FIELDS - g_fields.size(), ANVIL_BENCHMARK_MAX_FIELDS);
        assert(g_benchErrors.empty());
        assert(g_declares >= 1 && g_dones == 1);
        const bool ok = g_scenario == "ok" || g_scenario == "modules";
        std::map<std::string, std::string> modes = {
            {"mimalloc", ok ? "startup" : "failed"}, {"open_warmup", "off"}, {"ram_prefetch", "off"},
            {"verifypath_listing", "on"}, {"exists_index", "on"}, {"trigger_intern", ok ? "on" : "failed"},
            {"metascript_subst", "off"}, {"metascript_blocks", "on"}, {"attr_cache", modules ? "on" : "verify"},
            {"token_dict_cache", "on"}, {"loc_index", "on"},
            {"range_witness", "on"}, {"frame_pacing", "on"}, {"pops_pacing", "on"}, {"never_throttle", "on"}, {"modifier_merge", "on"}, {"port_table", "on"}, {"province_modifier_view", "on"}, {"army_search_memo", "on"}, {"save_compress", "on"}, {"transfer_skip", "on"}, {"history_add", "on"}, {"checksum_defer", "on"},
        };
        if (modules) modes["exists_index"] = modes["never_throttle"] = "off";
        // Modules that had no field before 3.0 (profile modules, prototypes, Diagnostics) have a slot now.
        modes["text_lexer"] = modes["province_flag_index"] = modes["timed_modifier_skip"] = "on";
        modes["verifypath_session"] = modes["diagnostics"] = modules ? "off" : "on";
        for (const auto& [module, mode] : modes) {
            if (PackedMode(module) != mode) std::printf("%s: packed %s, expected %s\n", module.c_str(), PackedMode(module).c_str(), mode.c_str());
            assert(PackedMode(module) == mode);
        }
        // The readable modes: only the three a player is likely to toggle, beside their slots.
        std::set<std::string> modeFields;
        for (const auto& [name, field] : g_fields) {
            if (name.ends_with(".mode")) modeFields.insert(name);
            if (name.starts_with("modes.")) assert(field.kind == ANVIL_BENCHMARK_INT);
        }
        assert((modeFields == std::set<std::string>{"frame_pacing.mode", "mimalloc.mode", "never_throttle.mode"}));
        for (const auto& f : modeFields) assert(g_values.at(f) == modes.at(f.substr(0, f.size() - 5)));
        for (std::size_t n = 0; n < sb::bench::kModeFieldCount; ++n) assert(g_values.contains("modes." + std::to_string(n)));
        assert(!g_fields.contains("modes." + std::to_string(sb::bench::kModeFieldCount)));
        // Bellows 2.x declared all 128 fields, 24 of them `.mode`; now 3 `.mode` and kModeFieldCount packed
        // ones. The line printed above shows the room left for new counters.
        std::printf("benchmark: %zu module mode fields (2.x: 24)\n", modeFields.size() + sb::bench::kModeFieldCount);
        for (const char* field : {"exists_index.requests", "exists_index.listings", "verifypath_listing.mismatches",
                                  "attr_cache.verifications", "token_dict_cache.entries", "range_profile.checks",
                                  "range_witness.answered"}) {
            // exists_index and Diagnostics (range_profile) are off in "modules": their fields stay null.
            const std::string f = field;
            assert(g_values.contains(field) == !(modules && (f.starts_with("exists_index.") || f.starts_with("range_profile."))));
        }
        // open_warmup and ram_prefetch are off: no open cost, no profile being built, their fields stay null.
        assert(!g_openCost && g_learning.empty());
        assert(g_fields.contains("open_warmup.opened") && !g_values.contains("open_warmup.opened"));
        assert(!g_values.contains("metascript_subst.requests"));
    }

    std::printf("plugin load (%s) ok\n", g_scenario.c_str());
    std::fflush(stdout);
    RemoveDataDir(data);
    // The plugin's writer threads never end; leave without running its static destructors.
    TerminateProcess(GetCurrentProcess(), 0);
}
