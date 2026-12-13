// Bellows: the Anvil plugin (API 2, C++ wrapper anvil.hpp).
#include "benchmark.hpp"
#include "common.hpp"
#include "module_switch.hpp"
#include "modules/modules.hpp"
#include "settings.hpp"

#include <anvil/anvil_game.h>

#include "settings.gen.hpp"  // cfg::<name>, written by anvil gen from plugin/settings.toml

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

// A step that fails only stops that step. Nothing above FinishAfterReady catches, and an exception
// out of a thread ends the game; in load() it would cost the whole plugin for a note in the log.
template <class Step>
void Guarded(const char* name, Step&& step) noexcept {
    try {
        step();
    } catch (const std::exception& e) {
        sb::Log(ANVIL_LOG_WARNING, "%s: %s", name, e.what());
    } catch (...) {
        sb::Log(ANVIL_LOG_WARNING, "%s: failed", name);
    }
}

DWORD WINAPI FinishAfterReady(void*) {
    struct Step {
        const char* name;
        void (*run)();
    };
    static constexpr Step steps[] = {
        {"open_warmup finish", sb::FinishOpenWarmup},
        {"ram_prefetch finish", sb::FinishRamPrefetch},
        {"mimalloc report", sb::ReportMimalloc},
        {"verifypath_listing report", sb::ReportVerifyPathListing},
        {"listing_lookup report", sb::ReportListingLookup},
        {"exists_index report", sb::ReportExistsIndex},
        {"trigger_intern report", sb::ReportTriggerIntern},
        {"metascript_subst report", sb::ReportMetascriptSubst},
        {"metascript_blocks report", sb::ReportMetascriptBlocks},
        {"open_warmup report", sb::ReportOpenWarmup},
        {"attr_cache report", sb::ReportAttrCache},
        {"ram_prefetch report", sb::ReportRamPrefetch},
        {"zip_profile report", sb::ReportZipProfile},
        {"token_dict_profile report", sb::ReportTokenDictProfile},
        {"token_dict_cache report", sb::ReportTokenDictCache},
        {"text_lexer report", sb::ReportTextLexer},
        {"loc_index report", sb::ReportLocIndex},
        {"range_profile report", sb::ReportRangeProfile},
        {"range_witness report", sb::ReportRangeWitness},
        {"frame_pacing report", sb::ReportFramePacing},
        {"pops_pacing report", sb::ReportPopsPacing},
        {"never_throttle report", sb::ReportNeverThrottle},
        {"province_view_leak report", sb::ReportProvinceViewLeak},
        {"modifier_merge report", sb::ReportModifierMerge},
        {"port_table report", sb::ReportPortTable},
        {"province_modifier_view report", sb::ReportProvinceModifierView},
        {"army_search_memo report", sb::ReportArmySearchMemo},
        {"save_compress report", sb::ReportSaveCompress},
        {"transfer_skip report", sb::ReportTransferSkip},
        {"save_wake report", sb::ReportSaveWake},
        {"save_parallel report", sb::ReportSaveParallel},
        {"history_add report", sb::ReportHistoryAdd},
        {"fixed_read report", sb::ReportFixedRead},
        {"ets_lookup report", sb::ReportEtsLookup},
        {"country_flag_scan report", sb::ReportCountryFlagScan},
        {"timed_modifier_skip report", sb::ReportTimedModifierSkip},
        {"fleet_reach report", sb::ReportFleetReach},
        {"favors_scan report", sb::ReportFavorsScan},
        {"transfer_read report", sb::ReportTransferRead},
        {"trade_power_skip report", sb::ReportTradePowerSkip},
        {"building_modifier_share report", sb::ReportBuildingModifierShare},
        {"unit_name_index report", sb::ReportUnitNameIndex},
        {"variable_op report", sb::ReportVariableOp},
        {"same_federation report", sb::ReportSameFederation},
        {"cannon_merge report", sb::ReportCannonMerge},
        {"modifier_add_calc_once report", sb::ReportModifierAddCalcOnce},
        {"rebel_pick_memo report", sb::ReportRebelPickMemo},
        {"army_power_memo report", sb::ReportArmyPowerMemo},
        {"benchmark report", sb::bench::Done},  // the profiles are saved and the reports made
    };
    for (const Step& step : steps) Guarded(step.name, step.run);
    return 0;
}

// anvil-game publishes its ready event on the game's main thread. The modules
// stop at once; saving the profiles waits for the workers (up to seconds), so
// it runs on a thread of its own, as it did on Anvil's watcher thread before.
void OnGameReady() {
    if (InterlockedExchange(&sb::g_gameReady, 1) != 0) return;
    sb::CollectMimalloc("ready");  // on the main thread: mimalloc collects through a thread it knows
    HANDLE thread = CreateThread(nullptr, 0, &FinishAfterReady, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows ready report");
        CloseHandle(thread);
    } else {
        FinishAfterReady(nullptr);
    }
}

// One entry per feature module of plugin.toml's [[modules]] and per profile of the Diagnostics module.
struct Module {
    const char* name;  // the module's id in plugin.toml; a profile's setting in plugin/settings.toml
    bool (*install)(anvil::Host&, sb::Mode);
    const anvil::Setting<bool>* choice = nullptr;  // a feature's "Check: ..." or a profile's setting (Diagnostics)
    bool profile = false;               // a setting of the Diagnostics module, not a module of its own
    sb::Mode mode = sb::Mode::Off;
    std::optional<anvil::Host> handle;  // the module's host; for a profile, Diagnostics'
    bool active = false;                // installed (after the install loop)
};

Module Feature(const char* name, bool (*install)(anvil::Host&, sb::Mode), const anvil::Setting<bool>* check = nullptr) {
    return {name, install, check};
}
Module Profile(const char* name, bool (*install)(anvil::Host&, sb::Mode), const anvil::Setting<bool>& setting) {
    return {name, install, &setting, true};
}

// The handle of a module of [[modules]], or none when the core keeps it off. anvil = ">=1.28.0" means
// the host always has modules; an error (a plugin.toml out of step with plugin.cpp, which
// tests/test_module_switch.cpp checks) keeps the module off.
std::optional<anvil::Host> ModuleHandle(anvil::Host& host, const char* name) {
    try {
        return host.module(name);
    } catch (const anvil::Error& e) {
        sb::Log(ANVIL_LOG_WARNING, "%s: %s; module off", name, e.what());
        return std::nullopt;
    }
}

struct Bellows : anvil::Plugin {
    void load(anvil::Host& host) override {
        // 2.0 dropped the move from 0.7.0's file (#195): a player updating straight from it learns why the
        // settings are back to the defaults.
        Guarded("config.toml", [&] {
            std::error_code ec;
            if (std::filesystem::is_regular_file(host.data_dir() / "config.toml", ec)) {
                sb::Log(ANVIL_LOG_INFO, "anvil/data/bellows/config.toml (Bellows 0.7.0 and earlier) is no longer "
                                        "read; choose the settings again in Anvil Manager (settings.toml) and delete "
                                        "the old file");
            }
        });
        Module modules[] = {
            Feature("mimalloc", sb::InstallMimalloc),  // first: before the game's runtime allocates
            Feature("open_warmup", sb::InstallOpenWarmup),  // early: its threads must run ahead of the game
            Feature("ram_prefetch", sb::InstallRamPrefetch, &cfg::ram_prefetch_check),  // early as well
            Feature("verifypath_listing", sb::InstallVerifyPathListing, &cfg::verifypath_listing_check),
            Feature("listing_lookup", sb::InstallListingLookup, &cfg::listing_lookup_check),  // needs verifypath_listing
            Feature("exists_index", sb::InstallExistsIndex, &cfg::exists_index_check),
            Feature("trigger_intern", sb::InstallTriggerIntern, &cfg::trigger_intern_check),
            Feature("metascript_subst", sb::InstallMetascriptSubst, &cfg::metascript_subst_check),
            Feature("metascript_blocks", sb::InstallMetascriptBlocks, &cfg::metascript_blocks_check),
            Feature("attr_cache", sb::InstallAttrCache, &cfg::attr_cache_check),
            Profile("zip_profile", sb::InstallZipProfile, cfg::zip_profile),
            // token_dict_cache and token_dict_profile redirect the same call: both chain, the profile then counts
            // only the cache's misses.
            Feature("token_dict_cache", sb::InstallTokenDictCache, &cfg::token_dict_cache_check),
            Profile("token_dict_profile", sb::InstallTokenDictProfile, cfg::token_dict_profile),
            // the innermost hook of 0x170E700: other plugins' hooks there stay outside it; its keyword lookup goes
            // through the call site that token_dict_cache redirects.
            Feature("text_lexer", sb::InstallTextLexer, &cfg::text_lexer_check),
            Feature("loc_index", sb::InstallLocIndex, &cfg::loc_index_check),
            Profile("range_profile", sb::InstallRangeProfile, cfg::range_profile),
            // range_witness answers before 0x3526B0 runs: range_profile then sees only the walks it still makes.
            Feature("range_witness", sb::InstallRangeWitness, &cfg::range_witness_check),
            Feature("frame_pacing", sb::InstallFramePacing),
            Feature("pops_pacing", sb::InstallPopsPacing, &cfg::pops_pacing_check),
            Feature("never_throttle", sb::InstallNeverThrottle),
            // hooks the entries of 0x13483B0 and 0x163D9E0 and redirects two calls in 0x13483B0.
            Feature("province_view_leak", sb::InstallProvinceViewLeak, &cfg::province_view_leak_check),
            Feature("modifier_merge", sb::InstallModifierMerge, &cfg::modifier_merge_check),
            // hooks the entry of 0x350B80; monthly_probe's hook on it chains.
            Feature("port_table", sb::InstallPortTable, &cfg::port_table_check),
            Feature("province_modifier_view", sb::InstallProvinceModifierView, &cfg::province_modifier_view_check),
            // redirects the call of 0x1022B0 in 0xEAB50; army_search_profile hooks its entry, so both chain.
            Feature("army_search_memo", sb::InstallArmySearchMemo, &cfg::army_search_memo_check),
            // prototype, off by default: redirects the call of 0x191F30 in 0x187AD0.
            Feature("conquer_scan", sb::InstallConquerScan, &cfg::conquer_scan_check),
            // prototype, off by default: hooks the entries of 0x2EE070 and 0xF01DC0.
            Feature("diplo_scan", sb::InstallDiploScan, &cfg::diplo_scan_check),
            // prototype, off by default: runs both relation loops of 0x2F36C0 in its own copies
            // (block replacements at 0x2F3F20 and 0x2F40B4).
            Feature("relation_month", sb::InstallRelationMonth, &cfg::relation_month_check),
            // prototype, off by default: mid hooks at 0x2F73C5, 0x2F60F1, 0x75DD79 and after each loop.
            Feature("month_loops", sb::InstallMonthLoops, &cfg::month_loops_check),
            // prototype, off by default: redirects the reset calls at 0x327F96, 0x93D150 and 0x93D15B.
            Feature("modifier_reset_once", sb::InstallModifierResetOnce, &cfg::modifier_reset_once_check),
            // prototype, off by default: redirects the reset calls at 0x327F8A, 0x327F96, 0x93D150 and 0x93D15B;
            // its [[modules]] entry comes after modifier_reset_once's, so that module's redirects of three of them
            // stay the outer ones (Anvil chains the redirects of one call in plugin.toml's order).
            Feature("modifier_reset_in_place", sb::InstallModifierResetInPlace, &cfg::modifier_reset_in_place_check),
            // prototype, off by default: mid hooks at 0x7B29F4 (in 0x7B2940) and 0x7A5B8E (in 0x7A5AE0).
            Feature("reform_validate", sb::InstallReformValidate, &cfg::reform_validate_check),
            // prototype, off by default: mid hooks at 0x3165D0 and 0x316638 (in 0x316430).
            Feature("govname_select", sb::InstallGovnameSelect, &cfg::govname_select_check),
            // prototype, off by default: hooks the entries of 0x69EDF0 and 0x69EF60.
            Feature("trigger_switch_cache", sb::InstallTriggerSwitchCache, &cfg::trigger_switch_cache_check),
            // prototype, off by default: hooks the entries of 0x6367A0, 0xC1F860, 0x63FBC0, 0x7371F0, 0x737390, 0x76E450
            // and 0x74E660.
            Feature("province_flag_index", sb::InstallProvinceFlagIndex, &cfg::province_flag_index_check),
            // prototype, off by default: hooks the entry of 0x6A8C90.
            Feature("is_number", sb::InstallIsNumber, &cfg::is_number_check),
            // prototype, off by default; needs mimalloc in "startup" mode: hooks the entry of 0x9F9500.
            Feature("province_modifier_heap", sb::InstallProvinceModifierHeap, &cfg::province_modifier_heap_check),
            // prototype, off by default: hooks the entry of 0xD7CE90.
            Feature("variable_read", sb::InstallVariableRead, &cfg::variable_read_check),
            // prototype, off by default: redirects eleven calls of 0x1FD1A0 (0xD7C330, 0xD7C3B0, 0xD7C450, 0xD7CE90
            // and seven variable effects) and hooks the entry of 0x417110; variable_read's own lookups go through it.
            Feature("variable_index", sb::InstallVariableIndex, &cfg::variable_index_check),
            // prototype, off by default: redirects the calls of 0xD7C450 in 0x6636D0, 0x663C40, 0x6641B0 and
            // 0x664740.
            Feature("variable_op", sb::InstallVariableOp, &cfg::variable_op_check),
            // prototype, off by default: innermost hooks of 0xDF320 and 0x93D750.
            Feature("ets_lookup", sb::InstallEtsLookup, &cfg::ets_lookup_check),
            // prototype, off by default: an innermost hook of 0xC49DC0.
            Feature("country_flag_scan", sb::InstallCountryFlagScan, &cfg::country_flag_scan_check),
            // prototype, off by default: an innermost hook of 0x9F6FD0, hooks of 0x9F9DE0 and 0x9D8FC0.
            Feature("timed_modifier_skip", sb::InstallTimedModifierSkip, &cfg::timed_modifier_skip_check),
            // prototype, off by default: an innermost hook of 0x780770, a hook of 0x7802C0.
            Feature("fleet_reach", sb::InstallFleetReach, &cfg::fleet_reach_check),
            // prototype, off by default: hooks the entries of 0x1798A0, 0x17A070 and 0x179E90, and a byte patch
            // in 0x179E90's padding.
            Feature("parfor_tasks", sb::InstallParforTasks, &cfg::parfor_tasks_check),
            // prototype, off by default: hooks the entries of 0x1798A0 and 0x179E90; its own worker threads.
            Feature("parfor_pool", sb::InstallParforPool, &cfg::parfor_pool_check),
            // prototype, off by default: an innermost hook of 0x2F99E0 and a hook of its loop 0x77EE90.
            Feature("favors_scan", sb::InstallFavorsScan, &cfg::favors_scan_check),
            // prototype, off by default: an innermost hook of 0xA21650, hooks of 0x9F9500, 0x327DC0, 0xA2B850
            // and 0x329230.
            Feature("trade_power_skip", sb::InstallTradePowerSkip, &cfg::trade_power_skip_check),
            // prototype, off by default: an innermost hook of 0x373DC0.
            Feature("same_federation", sb::InstallSameFederation, &cfg::same_federation_check),
            // off by default: the call of 0x8EA420 at 0xD54700 redirected.
            Feature("cannon_merge", sb::InstallCannonMerge, &cfg::cannon_merge_check),
            // prototype, off by default: hooks of 0x93C790 and 0x75B0D0, a mid-hook at 0x75B1F3.
            Feature("army_power_memo", sb::InstallArmyPowerMemo, &cfg::army_power_memo_check),
            // prototype, off by default: six redirected call sites of 0x95DCC0.
            Feature("building_modifier_share", sb::InstallBuildingModifierShare, &cfg::building_modifier_share_check),
            // prototype, off by default: replaces eu4.exe's import of SetThreadAffinityMask (one call, 0x14C2DB4).
            Feature("main_affinity", sb::InstallMainAffinity, &cfg::main_affinity_check),
            // prototype, off by default: a hook of 0x2CE9D0 and its two unit walks replaced.
            Feature("unit_name_index", sb::InstallUnitNameIndex, &cfg::unit_name_index_check),
            // prototype, off by default: hooks of 0x9F9500 and 0x327DC0, redirects of the calls at 0x60C5B8 and
            // 0x60C5CD.
            Feature("modifier_add_calc_once", sb::InstallModifierAddCalcOnce, &cfg::modifier_add_calc_once_check),
            // prototype, off by default: a redirect of the call at 0xA257F0, hooks of six loop effects.
            Feature("rebel_pick_memo", sb::InstallRebelPickMemo, &cfg::rebel_pick_memo_check),
            // prototype, off by default: 0xA08C10 and a site in it, and the two sites that make a history entry for a change of tag.
            Feature("separatism_end", sb::InstallSeparatismEnd, &cfg::separatism_end_check),
            // prototype, off by default: a hook of 0x34AF20.
            Feature("land_maintenance", sb::InstallLandMaintenance, &cfg::land_maintenance_check),
            // prototype, off by default: a block of 0x302EE0 and, for its check, one or two sites of it.
            Feature("core_expiry", sb::InstallCoreExpiry, &cfg::core_expiry_check),
            // prototype, off by default: 0x38B070.
            Feature("trade_access", sb::InstallTradeAccess, &cfg::trade_access_check),
            // prototype, off by default: hooks the entries of 0x93FE30, 0xA15C60, 0xA00270 and 0x763B70, and
            // three sites in 0x93FE30.
            Feature("knowledge_index", sb::InstallKnowledgeIndex, &cfg::knowledge_index_check),
            // prototype, off by default: hooks the entries of 0x77D8A0, 0x1998F0 and 0x199500.
            Feature("threat_table", sb::InstallThreatTable, &cfg::threat_table_check),
            // prototype, off by default: hooks the entries of 0x77D8A0, 0x177DF0, 0xEDD00, 0xED7F0, 0x10D600 and
            // 0x971B60.
            Feature("stage_units", sb::InstallStageUnits, &cfg::stage_units_check),
            Feature("save_compress", sb::InstallSaveCompress, &cfg::save_compress_check),
            Feature("transfer_skip", sb::InstallTransferSkip, &cfg::transfer_skip_check),
            // prototype, off by default: hooks the entry of 0x171F3F0.
            Feature("save_checksum", sb::InstallSaveChecksum, &cfg::save_checksum_check),
            // prototype, off by default: hooks the entry of 0x153BCE0.
            Feature("save_inflate", sb::InstallSaveInflate, &cfg::save_inflate_check),
            // off by default: hooks the entry of 0x5C4460 and replaces the tbb thread join import; no check (it
            // changes only how long a helper thread sleeps).
            Feature("save_wake", sb::InstallSaveWake),
            // prototype, off by default: replaces a 64-byte block of 0x170B150 at 0x170B456.
            Feature("transfer_read", sb::InstallTransferRead, &cfg::transfer_read_check),
            // prototype, off by default: replaces the starts of the province and country loops of 0x74FF30 and
            // five sites of inlined value holders, hooks the entries of 0x15BF70 and 0x2C59B0.
            Feature("save_parallel", sb::InstallSaveParallel, &cfg::save_parallel_check),
            // prototype, off by default: hooks the entry of 0xD7C500.
            Feature("variable_write", sb::InstallVariableWrite, &cfg::variable_write_check),
            Feature("history_add", sb::InstallHistoryAdd, &cfg::history_add_check),
            // hooks the entry of 0x170F620 for the whole session.
            Feature("fixed_read", sb::InstallFixedRead, &cfg::fixed_read_check),
            Feature("checksum_defer", sb::InstallChecksumDefer, &cfg::checksum_defer_check),
            // its hook on 0x769EA0 sits at the entry, frame_pacing's inside the function.
            Profile("tick_profile", sb::InstallTickProfile, cfg::tick_profile),
            Profile("army_search_profile", sb::InstallArmySearchProfile, cfg::army_search_profile),
            Profile("score_probe", sb::InstallScoreProbe, cfg::score_probe),
            Profile("monthly_probe", sb::InstallMonthlyProbe, cfg::monthly_probe),
            Profile("province_loop_probe", sb::InstallProvinceLoopProbe, cfg::province_loop_probe),
            // its heap import links sit inside mimalloc's (Diagnostics comes after mimalloc in plugin.toml).
            Profile("alloc_probe", sb::InstallAllocProbe, cfg::alloc_probe),
            Profile("stat_probe", sb::InstallStatProbe, cfg::stat_probe),
            // hooks the entries of 0x1798A0 and 0x179E90 (the game's parallel loops) and only calls on.
            Profile("parfor_probe", sb::InstallParforProbe, cfg::parfor_probe),
        };
        Guarded("benchmark", [&] { sb::bench::Join(host); });  // the Benchmark tab, not the modules

        // What the core turned on (anvil.toml, the modules' `default`), and the values Anvil validated
        // (defaults, the player's file, ANVIL_BELLOWS_* overrides).
        const std::optional<anvil::Host> diagnostics = ModuleHandle(host, "diagnostics");
        for (auto& m : modules) {
            const bool chosen = m.choice != nullptr && m.choice->get();
            if (m.profile) {
                m.handle = diagnostics;
                m.mode = sb::ProfileMode(diagnostics.has_value(), chosen);
                continue;
            }
            m.handle = ModuleHandle(host, m.name);
            m.mode = &m == &modules[0]
                         ? sb::MimallocMode(m.handle.has_value(), cfg::mimalloc_scope.get() == cfg::mimalloc_scope.session)
                         : sb::FeatureMode(m.handle.has_value(), diagnostics.has_value(), chosen);
        }
        // listing_lookup answers from verifypath_listing's listings. With that module turned off it is off
        // too, not failed; a verifypath_listing that fails to install still leaves it "FAILED".
        const auto named = [&](std::string_view name) -> Module& {
            return *std::find_if(std::begin(modules), std::end(modules), [&](const Module& m) { return m.name == name; });
        };
        if (Module& lookup = named("listing_lookup");
            lookup.mode != sb::Mode::Off && named("verifypath_listing").mode == sb::Mode::Off) {
            sb::Log(ANVIL_LOG_INFO, "listing_lookup: needs verifypath_listing, which is off; module off");
            lookup.mode = sb::Mode::Off;
        }
        // province_modifier_heap allocates inside mimalloc's scopes, which exist only in its "startup" mode: with
        // mimalloc off or covering the whole session it is off, not failed.
        if (Module& heap = named("province_modifier_heap");
            heap.mode != sb::Mode::Off && named("mimalloc").mode != sb::Mode::Startup) {
            sb::Log(ANVIL_LOG_INFO, "province_modifier_heap: needs mimalloc in its \"startup\" scope; module off");
            heap.mode = sb::Mode::Off;
        }
        // text_lexer's hook must sit inside other plugins' hooks of the tokenizer: without Anvil's innermost
        // hooks (1.28.0) the module is off, not failed.
        if (Module& lexer = named("text_lexer"); lexer.mode != sb::Mode::Off && !sb::TextLexerAvailable(host)) {
            sb::Log(ANVIL_LOG_INFO, "text_lexer: needs Anvil 1.28.0 or newer (innermost hooks); module off");
            lexer.mode = sb::Mode::Off;
        }
        // The modules the core keeps off show as "=off" in the "modules:" line below.
        if (diagnostics) sb::Log(ANVIL_LOG_INFO, "diagnostics on: the checks and profiles chosen in its settings run");
        sb::SetRamPrefetchBudget(static_cast<std::uint64_t>(cfg::ram_prefetch_budget_mb.get()));
        sb::SetFramePacingInterval(cfg::frame_pacing_interval_ms.get(),
                                   cfg::frame_pacing_input.get() == cfg::frame_pacing_input.draw);
        sb::SetFramePacingOuter(static_cast<double>(cfg::frame_pacing_outer_fps.get()),
                                diagnostics.has_value() && cfg::frame_pacing_check.get());
        sb::SetFramePacingHud(static_cast<double>(cfg::frame_pacing_hud_ms.get()));
        // restart = false: a change in the overlay applies at the next check of 0x769EA0.
        Guarded("frame_pacing settings", [&] {
            const auto apply = [] {
                sb::ChangeFramePacing(cfg::frame_pacing_interval_ms.get(),
                                      cfg::frame_pacing_input.get() == cfg::frame_pacing_input.draw);
            };
            host.subscribe_setting(cfg::frame_pacing_interval_ms, apply);
            host.subscribe_setting(cfg::frame_pacing_input, apply);
        });
        // A module without code of its own: verifypath_listing's hooks keep answering after the main menu.
        // With verifypath_listing off it has nothing to keep answering, so it shows off, as listing_lookup does.
        bool verifyPathSession = ModuleHandle(host, "verifypath_session").has_value();
        if (verifyPathSession && named("verifypath_listing").mode == sb::Mode::Off) {
            sb::Log(ANVIL_LOG_INFO, "verifypath_session: needs verifypath_listing, which is off; module off");
            verifyPathSession = false;
        }
        sb::SetVerifyPathSession(verifyPathSession);
        sb::SetModifierLookup(cfg::modifier_value_scan.get());
        sb::SetModifierMergeDense(cfg::modifier_merge_dense.get());
        sb::SetBorderPairs(cfg::border_distance_pairs.get());
        sb::SetRouteWalk(cfg::army_route_walk.get());
        sb::SetProvinceFlagTest(cfg::province_flag_test.get());
        sb::SetBorderScan(cfg::border_distance_scan.get());
        sb::SetVariableWriteThreads(cfg::variable_write_threads.get());
        sb::SetSaveParallelAhead(cfg::save_parallel_ahead.get());
        // On several threads; save_compress's check decodes each member again before writing it.
        sb::SetSaveCompressParallel(!cfg::save_compress_threads.get() ? 0
                                    : diagnostics && cfg::save_compress_check.get() ? 2
                                                                                    : 1);

        std::string summary;
        bool mimallocActive = false;
        for (auto& m : modules) {
            bool active = false;
            // province_modifier_heap's scopes need mimalloc installed: off, not failed, when it is not.
            if (m.name == std::string_view("province_modifier_heap") && m.mode != sb::Mode::Off && !mimallocActive) {
                sb::Log(ANVIL_LOG_INFO, "province_modifier_heap: mimalloc is not installed; module off");
                m.mode = sb::Mode::Off;
            }
            try {
                // A module's changes belong to its handle; a profile's to the Diagnostics module.
                if (m.mode != sb::Mode::Off) active = m.install(*m.handle, m.mode);
            } catch (const std::exception& e) {
                // Mostly anvil::Error: Anvil refused a change (and logged why). The module's
                // sb::Undo removed its other changes; the other modules stay.
                sb::Log(ANVIL_LOG_WARNING, "%s: %s; module off", m.name, e.what());
            } catch (...) {
                // Anything else would leave load() and skip every later module.
                sb::Log(ANVIL_LOG_WARNING, "%s: failed; module off", m.name);
            }
            if (&m == &modules[0]) mimallocActive = active;
            m.active = active;
            const std::string mode = active ? sb::ModeName(m.mode) : (m.mode == sb::Mode::Off ? "off" : "failed");
            summary += std::string(summary.empty() ? "" : ", ") + m.name + "=" + (mode == "failed" ? "FAILED" : mode);
            sb::bench::SetMode(m.name, mode.c_str());
        }
        // A module without code of its own, so not in the table; its slot of the packed modes, as Diagnostics'.
        summary += std::string(", verifypath_session=") + (verifyPathSession ? "on" : "off");
        sb::bench::SetMode("verifypath_session", verifyPathSession ? "on" : "off");
        sb::bench::SetMode("diagnostics", diagnostics ? "on" : "off");
        sb::Log(ANVIL_LOG_INFO, "modules: %s", summary.c_str());
        // The lab's in-process A/B switch (BELLOWS_LAB_AB, lab_ab.cpp): only with Diagnostics on, like its other tools.
        if (diagnostics) {
            Guarded("lab_ab", [&] {
                anvil::Host diag = *diagnostics;
                sb::InstallLabAb(diag, [&](const char* name) {
                    sb::LabAbModule out;
                    for (const Module& m : modules) {
                        if (!m.profile && m.name == std::string_view(name)) out = {m.handle, m.mode, m.active};
                    }
                    return out;
                });
            });
        }

        // The plugin.toml dependency makes anvil-game load first (both are early).
        host.subscribe(ANVIL_GAME_EVENT_READY, [] { OnGameReady(); });
        // A save loaded or left frees most of what mimalloc still holds in "startup" mode, and ends what
        // range_witness knows about the old game's countries and army_search_profile about its armies.
        host.subscribe(ANVIL_GAME_EVENT_SESSION, [](const void* payload) {
            const auto* session = static_cast<const AnvilGameSession*>(payload);
            const bool ended = session != nullptr && session->change == ANVIL_GAME_SESSION_ENDED;
            sb::CollectMimalloc(ended ? "session end" : "session start");
            sb::NotePopsSession(session != nullptr && !ended && session->multiplayer != 0);
            sb::NoteNeverThrottleSession(session != nullptr && !ended && session->multiplayer != 0);
            sb::NoteFramePacingSession(session != nullptr && !ended && session->multiplayer != 0);
            sb::NoteSaveParallelSession(session != nullptr && !ended, session != nullptr && session->multiplayer != 0);
            sb::NoteRangeWitnessSession();
            sb::NoteArmySearchProfileSession();
            sb::NoteDiploScanSession();
            sb::NoteProvinceFlagIndexSession();
            sb::NoteVariableIndexSession();
            sb::NoteTriggerSwitchCacheSession();
            sb::NoteTimedModifierSkipSession();
            sb::NoteTradePowerSkipSession();
            sb::NoteRebelPickMemoSession();
            sb::NoteBuildingModifierShareSession();
            sb::NoteStatProbeSession(ended);
            sb::NoteKnowledgeIndexSession();
            sb::NoteLabAbSession();
            if (!ended) sb::ReportTextLexer();  // its counters so far, a save read
            if (!ended) sb::LogTokenDictCache();  // the module stays on: its counters so far, a save read
        });
        // A frame also collects once enough was freed (a counter read otherwise), for a load without a session
        // event: anvil-game published none for a save loaded from the in-game menu before Anvil 1.5.2.
        if (modules[0].mode == sb::Mode::Startup) {
            host.subscribe(ANVIL_GAME_EVENT_FRAME, [] { sb::CollectMimallocIfDue(); });
        }
        // A failed module only turns itself off: load() returns normally.
    }
};

}  // namespace

ANVIL_PLUGIN(Bellows)
