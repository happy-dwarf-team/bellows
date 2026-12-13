#pragma once

#include "../benchmark.hpp"
#include "../common.hpp"

#include "symbols.gen.hpp"  // sym::<name>, written by anvil gen from plugin/symbols.toml

#include <functional>
#include <optional>

namespace sb {

// Each Install* requests its changes through the Anvil host and logs the
// outcome. Anvil verified every symbol of plugin/symbols.toml before the DLL
// was loaded, and the changes are enabled together when load() returns.
// Returns true when the module is active. A refused change throws
// anvil::Error; the module's sb::Undo removes what it already requested, so a
// failed module leaves the game unchanged for that module only.
bool InstallMimalloc(anvil::Host& host, Mode mode);
bool InstallVerifyPathListing(anvil::Host& host, Mode mode);
bool InstallListingLookup(anvil::Host& host, Mode mode);  // prototype, after InstallVerifyPathListing
bool InstallExistsIndex(anvil::Host& host, Mode mode);
bool InstallTriggerIntern(anvil::Host& host, Mode mode);
bool InstallMetascriptSubst(anvil::Host& host, Mode mode);
bool InstallMetascriptBlocks(anvil::Host& host, Mode mode);
bool InstallOpenWarmup(anvil::Host& host, Mode mode);
bool InstallAttrCache(anvil::Host& host, Mode mode);
bool InstallRamPrefetch(anvil::Host& host, Mode mode);
void SetRamPrefetchBudget(std::uint64_t megabytes);  // before InstallRamPrefetch
bool InstallZipProfile(anvil::Host& host, Mode mode);  // diagnostic
bool InstallTokenDictProfile(anvil::Host& host, Mode mode);  // diagnostic
bool InstallTokenDictCache(anvil::Host& host, Mode mode);
bool TextLexerAvailable(anvil::Host& host);  // Anvil 1.28.0 or newer: innermost hooks
bool InstallTextLexer(anvil::Host& host, Mode mode);
bool InstallLocIndex(anvil::Host& host, Mode mode);
bool InstallRangeProfile(anvil::Host& host, Mode mode);  // diagnostic
bool InstallRangeWitness(anvil::Host& host, Mode mode);
void NoteRangeWitnessSession() noexcept;  // from anvil-game's session event (a save loaded or left)
void NoteArmySearchProfileSession() noexcept;  // the same; forgets the per-army keys (no-op when off)
bool InstallFramePacing(anvil::Host& host, Mode mode);
bool InstallModifierMerge(anvil::Host& host, Mode mode);
void SetModifierMergeDense(bool on);  // modifier_merge_dense: dense lists into dense lists eight entries at a time
void SetModifierLookup(bool on);  // modifier_value_scan: whether InstallModifierMerge also installs the value lookup
bool InstallModifierLookup(anvil::Host& host, Mode mode);  // by InstallModifierMerge
bool InstallPortTable(anvil::Host& host, Mode mode);
bool InstallTradeDownstream(anvil::Host& host, Mode mode);  // by InstallPortTable
void SetBorderScan(bool on);   // border_distance_scan: whether it also installs the daily calls' scan
void SetBorderPairs(bool on);  // border_distance_pairs: whether InstallPortTable also installs the border pass
bool InstallBorderPairs(anvil::Host& host, Mode mode);  // by InstallPortTable
void ReportBorderPairs();
bool InstallProvinceModifierView(anvil::Host& host, Mode mode);
bool InstallArmySearchMemo(anvil::Host& host, Mode mode);
bool InstallNavalBases(anvil::Host& host, Mode mode);  // from InstallArmySearchMemo, its switch
bool InstallRoughTravel(anvil::Host& host, Mode mode);  // from InstallArmySearchMemo, its switch
void SetRouteWalk(bool on);  // army_route_walk: whether InstallArmySearchMemo also installs the route walk
bool InstallRouteWalk(anvil::Host& host, Mode mode);  // from InstallArmySearchMemo, its switch
bool InstallConquerScan(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallDiploScan(anvil::Host& host, Mode mode);    // prototype, off by default
bool InstallVariableRead(anvil::Host& host, Mode mode);  // prototype, off by default
// The game's bucket walk of a string-keyed map (0x1FD1A0): out[1] = the node with the name or null.
using FindFn = void** (*)(void* map, void** out, const void* name, std::uint64_t hash);
extern FindFn g_variableIndexFind;  // variable_index's lookup while it is on, for variable_read; else null
bool InstallVariableIndex(anvil::Host& host, Mode mode);  // prototype, off by default
void NoteVariableIndexSession() noexcept;  // from anvil-game's session event: the index starts over
bool InstallEtsLookup(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
bool InstallParforTasks(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallParforPool(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallMainAffinity(anvil::Host& host, Mode mode);  // off by default, on in Default and mt3
void ReportEtsLookup();  // at exit: ets_lookup.tsv once more (verify only)
bool InstallCountryFlagScan(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportCountryFlagScan();  // at exit: country_flag_scan.tsv once more (verify only)
bool InstallTimedModifierSkip(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportTimedModifierSkip();  // at exit: timed_modifier_skip.tsv once more
void NoteTimedModifierSkipSession() noexcept;  // from anvil-game's session event: no memo of the old game is used
bool InstallFleetReach(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportFleetReach();  // at exit: fleet_reach.tsv once more
bool InstallFavorsScan(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportFavorsScan();  // at exit: favors_scan.tsv once more
bool InstallTradePowerSkip(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportTradePowerSkip();  // at exit: trade_power_skip.tsv once more
bool InstallBuildingModifierShare(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportBuildingModifierShare();  // at exit: building_modifier_share.tsv once more
void NoteBuildingModifierShareSession() noexcept;  // a save loaded or left: drop the cached copies
bool InstallUnitNameIndex(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportUnitNameIndex();  // at exit: unit_name_index.tsv once more
bool InstallVariableOp(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportVariableOp();  // at exit: variable_op.tsv once more
bool InstallSameFederation(anvil::Host& host, Mode mode);  // prototype, off by default; needs Anvil 1.28.0
void ReportSameFederation();  // at exit: same_federation.tsv once more
bool InstallCannonMerge(anvil::Host& host, Mode mode);  // off by default, in the Default profile
void ReportCannonMerge();  // at exit: cannon_merge.tsv and its counters
bool InstallModifierAddCalcOnce(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportModifierAddCalcOnce();  // at exit: modifier_add_calc_once.tsv once more
bool InstallRebelPickMemo(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportRebelPickMemo();  // at exit: rebel_pick_memo.tsv once more
void NoteRebelPickMemoSession() noexcept;  // from anvil-game's session event: spans and kept answers start again
bool InstallArmyPowerMemo(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportArmyPowerMemo();  // at exit: army_power_memo.tsv once more
void NoteTradePowerSkipSession() noexcept;  // from anvil-game's session event: no memo of the old game is used
void NoteDiploScanSession() noexcept;  // from anvil-game's session event: every country's next scan is the game's
bool InstallSeparatismEnd(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallLandMaintenance(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallCoreExpiry(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallTradeAccess(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallRelationMonth(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallMonthLoops(anvil::Host& host, Mode mode);     // prototype, off by default
bool InstallModifierResetOnce(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallModifierResetInPlace(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallReformValidate(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallGovnameSelect(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallTriggerSwitchCache(anvil::Host& host, Mode mode);  // prototype, off by default
void NoteTriggerSwitchCacheSession() noexcept;  // from anvil-game's session event: the kept objects are freed
bool InstallProvinceFlagIndex(anvil::Host& host, Mode mode);  // prototype, off by default
void NoteProvinceFlagIndexSession() noexcept;  // from anvil-game's session event: the index starts over
void SetProvinceFlagTest(bool on);  // province_flag_test: whether InstallProvinceFlagIndex also hooks the flag test
bool InstallIsNumber(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallSaveChecksum(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallSaveInflate(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallSaveWake(anvil::Host& host, Mode mode);  // off by default, in the Default and M&T 3.0 profiles
bool InstallTransferRead(anvil::Host& host, Mode mode);  // prototype, off by default
void ReportTransferRead();  // at exit: transfer_read.tsv once more
void SetSaveParallelAhead(bool on);  // the value save_parallel_ahead, before InstallSaveParallel
bool InstallSaveParallel(anvil::Host& host, Mode mode);  // prototype, off by default
// The private file of the run of items this thread is writing for save_parallel, null outside one: a write that does
// not fit it marks it bad, and save_parallel then writes the item again.
const void* SaveParallelRunFile() noexcept;
void NoteSaveParallelSession(bool active, bool multiplayer) noexcept;  // from anvil-game's session event
bool InstallProvinceModifierHeap(anvil::Host& host, Mode mode);  // prototype, off by default; needs mimalloc
bool InstallKnowledgeIndex(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallThreatTable(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallStageUnits(anvil::Host& host, Mode mode);  // prototype, off by default
bool InstallVariableWrite(anvil::Host& host, Mode mode);  // prototype, off by default
void SetVariableWriteThreads(bool on);  // the value variable_write_threads, before InstallVariableWrite
void NoteKnowledgeIndexSession() noexcept;  // from anvil-game's session event: the indexes are rebuilt
bool InstallPopsPacing(anvil::Host& host, Mode mode);
void NotePopsSession(bool multiplayer) noexcept;  // from anvil-game's session event
bool InstallNeverThrottle(anvil::Host& host, Mode mode);
bool InstallProvinceViewLeak(anvil::Host& host, Mode mode);
void NoteNeverThrottleSession(bool multiplayer) noexcept;  // from anvil-game's session event
bool InstallSaveCompress(anvil::Host& host, Mode mode);
bool InstallTransferSkip(anvil::Host& host, Mode mode);
bool InstallHistoryAdd(anvil::Host& host, Mode mode);
bool InstallFixedRead(anvil::Host& host, Mode mode);
bool InstallChecksumDefer(anvil::Host& host, Mode mode);  // prototype, lab #66
bool InstallTickProfile(anvil::Host& host, Mode mode);  // diagnostic
bool InstallArmySearchProfile(anvil::Host& host, Mode mode);  // diagnostic
bool InstallScoreProbe(anvil::Host& host, Mode mode);  // diagnostic
bool InstallMonthlyProbe(anvil::Host& host, Mode mode);  // diagnostic
bool InstallProvinceLoopProbe(anvil::Host& host, Mode mode);  // diagnostic
bool InstallAllocProbe(anvil::Host& host, Mode mode);  // diagnostic
bool InstallStatProbe(anvil::Host& host, Mode mode);  // diagnostic
bool InstallParforProbe(anvil::Host& host, Mode mode);  // diagnostic
// From anvil-game's session event: stat_probe's phase (a save loaded, or left). No-op when off.
void NoteStatProbeSession(bool ended) noexcept;

// The day class in progress for the probes (day_clock.cpp, day_kind.hpp). The first call hooks the daily tick
// (a refusal throws); every call may add a callback that runs on the main thread when a day starts, with its
// kind and day index. Call it from an Install*, before the game runs. False when the callback list is full.
bool InstallDayClock(anvil::Host& host, void (*on_day_start)(int kind, std::int64_t day));
int CurrentDayKind() noexcept;        // DayKind; kOutside while no daily tick runs
std::int64_t DaySerial() noexcept;    // +1 per daily tick
std::int64_t CurrentDay() noexcept;   // the entry day index of the last daily tick
DWORD DayThreadId() noexcept;         // the thread that ran the last daily tick, 0 before the first
// Ticks spent so far in the probes' day-start callbacks (province_loop_probe's flag sample): tick_profile's hook
// is outside the day clock's, so it leaves them out of its day times.
std::int64_t DayClockCallbackTicks() noexcept;
// Before InstallFramePacing; 0 ms = count only. draw_on_input: the game's interval while input waits.
void SetFramePacingInterval(std::int64_t milliseconds, bool draw_on_input);
// The same while the game runs (the overlay, any thread): the next check uses the values.
void ChangeFramePacing(std::int64_t milliseconds, bool draw_on_input);
// Before InstallFramePacing: the outer cadence's frames a second (0 = off, not installed), and count-only
// (Diagnostics' frame_pacing_check: decide and count, skip nothing).
void SetFramePacingOuter(double fps, bool count_only);
// Before InstallFramePacing: the HUD throttle's interval in frames without a new day (0 = off).
void SetFramePacingHud(double milliseconds);
void NoteFramePacingSession(bool multiplayer) noexcept;  // from anvil-game's session event
// Before InstallVerifyPathListing: verifypath_session.
void SetVerifyPathSession(bool on) noexcept;
// Before InstallSaveCompress: save_compress_parallel, 0 off, 1 on, 2 verify.
void SetSaveCompressParallel(int mode);

// mimalloc = "startup": returns the pages freed since the switch to Windows
// (on the main thread, at the game-ready and session events). Without
// allocations from mimalloc nothing else starts its delayed purge.
void CollectMimalloc(const char* reason);
// The same once 64 MiB of mimalloc blocks were freed since the last collect
// (on the main thread, at a frame); true when it collected.
bool CollectMimallocIfDue();
// mimalloc = "startup": code between EnterMimallocScope and LeaveMimallocScope on a thread keeps taking its new
// blocks from mimalloc after the switch (province_modifier_heap). EnableMimallocScopes, before the game starts,
// returns false when mimalloc is not installed in "startup" mode; with `check` the scopes count their
// allocations, reallocations and frees and check each freed block's slack bytes.
bool EnableMimallocScopes(bool check) noexcept;
void EnterMimallocScope() noexcept;
void LeaveMimallocScope() noexcept;
struct MimallocScopeCounts {
    LONG64 allocs, reallocs, frees, mismatches;
};
MimallocScopeCounts ReadMimallocScopeCounts() noexcept;

// Stops learning and saves the access profile (after the game-ready event).
void FinishOpenWarmup();

// Stops prefetching, frees unused buffers and saves the archive-member profile (after the game-ready event).
void FinishRamPrefetch();

// Writes the counters of every installed module to the log and sets its
// benchmark fields (benchmark.hpp).
void ReportMimalloc();
void ReportVerifyPathListing();
void ReportListingLookup();
void ReportExistsIndex();
void ReportTriggerIntern();
void ReportMetascriptSubst();
void ReportMetascriptBlocks();
void ReportOpenWarmup();
void ReportAttrCache();
void ReportRamPrefetch();
void ReportZipProfile();
void ReportTokenDictProfile();
void ReportTokenDictCache();
void ReportTextLexer();  // at ready and after each save read (the module stays on)
void LogTokenDictCache();  // the log lines only, after a save read (the benchmark report is done by then)
void ReportLocIndex();  // also frees the indexes
void ReportRangeProfile();
void ReportRangeWitness();
void ReportModifierMerge();
void ReportModifierLookup();
void ReportPortTable();
void ReportTradeDownstream();  // by ReportPortTable
void ReportProvinceModifierView();
void ReportArmySearchMemo();
void ReportNavalBases();  // from ReportArmySearchMemo
void ReportRoughTravel();  // from ReportArmySearchMemo
void ReportRouteWalk();  // from ReportArmySearchMemo
void ReportPopsPacing();
void ReportNeverThrottle();
void ReportProvinceViewLeak();
void ReportSaveCompress();
void ReportTransferSkip();
void ReportSaveWake();
void ReportSaveParallel();
void ReportHistoryAdd();
void ReportFixedRead();
void ReportFramePacing();

// The lab's in-process A/B switch (lab_ab.cpp, BELLOWS_LAB_AB): a module that can be switched off and on again while
// the game runs, at the start of a day on the main thread. Only "on" (never verify); true once the module is in the
// state asked for, an anvil::Error when Anvil refused a change.
bool SwitchParforPool(anvil::Host& host, bool on);
bool SwitchEtsLookup(anvil::Host& host, bool on);
bool SwitchSeparatismEnd(anvil::Host& host, bool on);
bool SwitchLandMaintenance(anvil::Host& host, bool on);
bool SwitchCoreExpiry(anvil::Host& host, bool on);
bool SwitchTradeAccess(anvil::Host& host, bool on);
bool SwitchModifierResetOnce(anvil::Host& host, bool on);
bool SwitchModifierResetFresh(anvil::Host& host, bool on);  // the first reset alone
bool SwitchRelationMonth(anvil::Host& host, bool on);
bool SwitchRelationProgress(anvil::Host& host, bool on);  // its third loop alone
// One installed module, as plugin.cpp's table knows it.
struct LabAbModule {
    std::optional<anvil::Host> handle;
    Mode mode = Mode::Off;
    bool active = false;
};
// After every module's Install, in load(): reads BELLOWS_LAB_AB and, when it names a switchable module that is on,
// switches it by blocks of days through the day clock (installed through `diagnostics`). `find` answers a module's
// state by its plugin.toml id. Logs why when the variable is set but refused.
void InstallLabAb(anvil::Host& diagnostics, const std::function<LabAbModule(const char*)>& find);
void NoteLabAbSession() noexcept;  // from anvil-game's session event: the day count starts again

}  // namespace sb
