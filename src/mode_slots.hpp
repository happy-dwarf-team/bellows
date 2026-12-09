#pragma once

// The slots of the Benchmark report's packed module modes (src/benchmark.cpp, docs/design.md §6c).
//
// Every module of plugin.toml's [[modules]] has one slot here, and its mode is 3 bits of a field
// `modes.<n>`: slot i is bits 3 * (i % kModesPerField) and up of `modes.<i / kModesPerField>`, with the
// codes of kModeCodes. A field's value written in octal is one digit per module, the field's last slot
// first. An unset slot reads 0, "off".
//
// A field's name never changes its meaning (anvil_benchmark.h), so this list is append-only: a new
// module takes the next slot, whatever its place in plugin.toml, and a removed module keeps its slot,
// which then reads "off". tests/test_plugin_load.cpp pins the list against plugin.toml.

#include <cstddef>
#include <iterator>

namespace sb::bench {

// The value of each mode in a slot.
inline constexpr const char* kModeCodes[] = {"off", "on", "verify", "startup", "failed"};

// 17 slots of 3 bits (51 bits) keep a field below 2^53, so a JSON reader that parses numbers as
// doubles (JavaScript, Anvil's bench-receiver) reads it exactly.
inline constexpr std::size_t kModesPerField = 17;

inline constexpr const char* kModeSlots[] = {
    // 0-16
    "mimalloc", "open_warmup", "ram_prefetch", "verifypath_listing", "listing_lookup", "exists_index",
    "trigger_intern", "metascript_subst", "metascript_blocks", "attr_cache", "token_dict_cache", "text_lexer",
    "loc_index", "history_add", "fixed_read", "checksum_defer", "verifypath_session",
    // 17-33
    "range_witness", "frame_pacing", "pops_pacing", "never_throttle", "modifier_merge", "port_table",
    "province_modifier_view", "army_search_memo", "conquer_scan", "diplo_scan", "relation_month", "month_loops",
    "modifier_reset_once", "reform_validate", "govname_select", "trigger_switch_cache", "province_flag_index",
    // 34-50
    "is_number", "province_modifier_heap", "variable_read", "ets_lookup", "country_flag_scan",
    "timed_modifier_skip", "fleet_reach", "parfor_tasks", "parfor_pool", "favors_scan", "variable_op",
    "trade_power_skip", "same_federation", "building_modifier_share", "province_view_leak", "knowledge_index",
    "save_compress",
    // 51-
    "variable_write", "transfer_skip", "save_checksum", "save_inflate", "diagnostics", "modifier_reset_in_place", "main_affinity",
    "cannon_merge",
    "save_wake",
    "unit_name_index",
    "rebel_pick_memo",
    "transfer_read",
    "variable_index",
    "land_maintenance",
    "core_expiry",
    "save_parallel",
    "threat_table",
    "modifier_add_calc_once",
    "army_power_memo",
    "trade_access",
    "separatism_end",
    "stage_units",
    // A new module goes here, at the end.
};

inline constexpr std::size_t kModeFieldCount = (std::size(kModeSlots) + kModesPerField - 1) / kModesPerField;

}  // namespace sb::bench
