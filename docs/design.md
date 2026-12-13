# Bellows — design

Status: 1.0 (§2 lists every shipped module, §5 the tests, §7 the decided `mimalloc` question; what 1.0 was
checked against is [#90](https://github.com/happy-dwarf-team/bellows/issues/90)). Decisions marked **D** are
agreed; **Q** are open.
Background, measurements and reverse-engineering notes come from the private
research repository (`eu4-engine-lab`); this repository contains production
code only.

## 1. Goals

- Port the start-up optimizations proven in the lab to an Anvil plugin
  (`phase = "early"`, `affects_gameplay = false`).
- Same effect as the lab build: game state, logs and loaded content identical
  to vanilla; only time changes.
- No game file is modified; all changes are in-memory patches through the
  Anvil host API on symbols declared in `plugin/symbols.toml`, which Anvil
  verifies against the game before the plugin loads.
- Every module can be switched off individually; any failure turns that
  module off and the game continues.

## 2. Modules (D)

| Module | What it does | Lab result |
| --- | --- | --- |
| `ram_prefetch` | Reads the files the game will read (archives and loose files from a manifest) into RAM on worker threads; serves the game's zip/file reads from memory | 31 → ~24.8 s |
| `attr_cache` | Negative cache of `GetFileAttributesExW`/`A` for not-found paths during start-up (existing files always hit the real API) | part of the above |
| `exists_index` | Answers the modifier-picture verifier's "file exists" queries from directory listings | 24.6 → 19.6 s |
| `verifypath_listing` | Answers PhysFS `verifyPath` stats from directory listings | → 13.3 s |
| `mimalloc` | Replaces the game's CRT heap with mimalloc until the main menu or for the whole session (`mimalloc_scope = "menu"` or `"session"`; the log calls them `startup` and `on`); the M&T 3.0 profile uses `"session"` | 13.8 → 11.8 s |
| `trigger_intern` | Looks each trigger up in the game's trigger profile at the end of loading: at once for an empty profile map, through a linear index otherwise | tail −0.8 s |
| `metascript_subst` | Single-pass `$param$` substitution in scripted effects/triggers | −0.75 s |
| `metascript_blocks` | Single-pass resolution of the `[[param] ...]` blocks of scripted effects/triggers | Anbennar: 34.4 → 24.0 s; lab playset: no change |
| `frame_pacing` | Simulation, on by default since 0.15: at speed 5, frames drawn from inside the daily tick at most every 100 ms instead of 50 ms while no input waits, at once for a waiting press | year 1720: 23.4 → 20.8 s; key press 51.5 → 21 ms |
| `open_warmup` | Opens the files the game will need on parallel threads (learned list per mod set) so first-open costs after a reboot or antivirus update are paid off the critical path | cold start 61 → 15 s (lab build; not measured with the plugin) |
| `token_dict_cache` | Caches the script tokenizer's keyword lookups during start-up | −0.4 s |
| `loc_index` | Start-up: a localisation key defined again finds its entry in the table's load-order array through an index instead of a walk from the start | Europa Expanded: Renewed 62.4 → 40.9 s |
| `range_witness` | Simulation: answers the country range check from the province that was in range last time (§6a) | year 1720: 27.6 → 20.6 s |
| `modifier_merge` | Simulation: adds large modifier lists with an index instead of a scan per entry (§6a) | year 1720: 20.64 → 19.45 s |
| `port_table` | Simulation, on by default since 1.4: the country's nearest-port table from one list of its ports (§6a) | measured with the three below, [measurements](measurements.md#a-year-at-speed-5) |
| `province_modifier_view` | Simulation, on by default since 1.4: reads one value of a province's modifiers without copying the list (§6a) | measured with `port_table`, `army_search_memo` and `pops_pacing`, [measurements](measurements.md#a-year-at-speed-5) |
| `never_throttle` | Simulation, off by default, on in the Default and M&T 3.0 profiles: sets the application's never-throttle flag while a single-player game runs at speed 5, so a minimized game skips its 100 ms frame wait (§6a) | minimized year: vanilla 84.0 → 32.5 s, Anbennar 107.7 → 67.2 s (flag set from outside, lab) |
| `save_compress` | Saving: the game's own zlib with a faster CRC-32 (the game's bytes); optionally in parallel (§6a) | autosave 0.873 → 0.831 s; parallel 0.612 s |
| `transfer_skip` | Loading in single player: no level 9 copy of a text save for a transfer nobody receives (§6a) | "Continue" of a 64.5 MB save 10.91 → 8.95 s |
| `save_wake` | Saving and loading, off by default, on in the Default and M&T 3.0 profiles: the helper thread that keeps the loading screen alive is woken when the main thread joins it, instead of finishing its 50 ms sleep (§6a) | monthly autosave stop: M&T 3.0 1,642 → 1,600 ms, base game 625 → 593 ms (series, PR #370) |
| `transfer_read` | Loading in multiplayer, prototype, off by default, on in the Default and M&T 3.0 profiles: a joining player's read of each received save chunk joins the chunk's text without copying everything read so far at every 510-character token (§6a) | ten joins of a 1795 save, six with the module: no text cut, 1.15 GB not copied, the join not slower (§6a) |
| `save_parallel` | Saving, off by default, on in the Default and M&T 3.0 profiles (with `save_parallel_ahead`): the gamestate's province and country blocks written on several threads into private copies of the save's file, while the main thread writes the rest, and appended in order; single player, text saves (§6a) | monthly autosave stop: base game 559 → 272 ms, Anbennar 1,052 → 408 ms, Ante Bellum 832 → 297 ms, Meiou and Taxes 1,589 → 1,111 ms ([measurements](measurements.md#saving-and-continue)) |
| `listing_lookup` | Start-up, on by default since 2.1: the stat after `verifyPath` in `getRealDir` and the opens of names that are not there answered from `verifypath_listing`'s listings; existing files opened by the game (§6a) | Anbennar 22.08 → 18.86 s to the menu; base game: in the noise |
| `conquer_scan` | Simulation, prototype, off by default: the AI's conquest list from the land provinces only, on the calling thread or the game's pool, whichever is cheaper (§6a) | check: 0 differences (Anbennar, Ante Bellum, M&T, base game); with the per-call tests Anbennar 291 → 181 µs a list against the module without them, about 0.55 s a game year by module clocks; days/s within the runs' spread |
| `diplo_scan` | Simulation, prototype, off by default: the daily diplomacy-change scan only for countries whose "diplomacy changed" byte is set (§6a) | see §6a |
| `relation_month` | Simulation, prototype, off by default: its own copies of the two relation loops of the monthly country update, which leave out the calls that write nothing (§6a) | see §6a |
| `month_loops` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: three loops of the monthly updates that do nothing on most calls are answered with what they would leave (§6a) | see §6a |
| `modifier_reset_once` | Simulation, prototype, off by default: leaves out the second reset of a country's modifier object in one recalculation when nothing reset it in between (§6a) | see §6a |
| `modifier_reset_in_place` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: resets a country's modifier object in place, keeping its heap blocks, instead of freeing it and building it again (§6a) | see §6a |
| `reform_validate` | Simulation, prototype, off by default: leaves out the second evaluation of a government reform's `potential` block when the game takes out the reforms a country no longer qualifies for (§6a) | see §6a |
| `govname_select` | Simulation, prototype, off by default: the walk that picks a country's government name leaves out the entries one of whose cheap top-level tests fails, each distinct test evaluated once per call, in the game's order (§6a) | see §6a |
| `trigger_switch_cache` | Simulation, prototype, off by default, on in the M&T 3.0 profile: a `trigger_switch` effect chooses its case from trigger objects the game parsed once per effect and session, instead of parsing every case it passes on every execution (§6a) | see §6a |
| `province_flag_index` | Simulation, prototype, off by default: `every_province` / `any_province` walks and `random_province`'s list whose limit starts with a static `has_province_flag` visit only the provinces that may hold the flag, in the game's order; with the setting `province_flag_test` (on in the M&T 3.0 profile), any static province flag test answers false from a clear bit (§6a) | see §6a |
| `is_number` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: `export_to_variable`'s number test with one pass over the text instead of a regular expression built on every call (§6a) | see §6a |
| `province_modifier_heap` | Simulation, prototype, off by default, in the M&T 3.0 profile, which since 6 December 2026 keeps mimalloc for the whole session, so there it stays off unless the player sets `menu`; needs `mimalloc` in its `menu` scope: a province's modifier recalculation `0x9F9500` takes its heap blocks from mimalloc after the main menu too, with the game's own code and bytes (§6a) | see §6a |
| `parfor_tasks` | Simulation, prototype, off by default: a parallel loop of the game's template queues at most items - 1 tasks instead of the machine's threads - 1, and its caller's final spin pauses (§6a) | see §6a |
| `parfor_pool` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: the daily tick's parallel loops of the game's template run on Bellows' own thread pool: chunks sized by each call site's measured item cost, inline when a loop costs less than a wake-up, no allocation per loop, the caller back as soon as the last item ends (§6a) | see §6a |
| `main_affinity` | Simulation, off by default, on in the Default and `mt3` profiles: on a process mask with more than one CPU class (hybrid CPUs) or last-level cache size (a stacked-cache die), the game's main-thread pin goes to a top-class CPU of the largest cache by the game's own rule (§6a) | on 8 + 16 cores with the game on every CPU: the tick's work about 40 % less (AI on one thread); 0 where the game's pin is already on a performance core ([measurements](measurements.md)) |
| `province_view_leak` | Simulation (interface), off by default: deletes the hidden modifier items the province view's update builds and drops every update, whose windows otherwise stay in the interface for good (§6a) | see §6a |
| `knowledge_index` | Simulation, prototype, off by default: the four bits of a country's knowledge refresh from its core and claim lists, a culture-group index and the neighbours of its provinces instead of a walk over every province of the other country; the pair update skipped where every branch of it is shut (§6a) | see §6a |
| `same_federation` | Simulation, prototype, off by default: the same-federation test `0x373DC0` compares the two countries' federation objects without copying their shared pointers (§6a) | see §6a |
| `cannon_merge` | Simulation, off by default, proposed for the Default profile: a fleet's cannon count (`0xD54600`, the monthly ranking's diplomatic score) adds only the 8 country modifier ids the ship's cannon read uses, not the whole country list (§6a) | measurements in the PR |
| `checksum_defer` | Loading, off by default, on in the Default and M&T 3.0 profiles: the game's checksum task waits until the databases are loaded, so the two no longer take turns on the file system locks; the same files and checksum (§6a) | Databases −0.23 s (base game), −0.64 s (Anbennar), −0.38 s (Ante Bellum), none on M&T 3.0; to the menu −0.23 s (base game), −0.20 s (Anbennar) |
| `building_modifier_share` | Simulation, off by default, on in the M&T 3.0 profile: one shared copy of each building's modifier per thread | see §6a |
| `unit_name_index` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: from the second candidate of a new unit's name on, the name is checked against a set of the country's unit names, built once per call, instead of a walk over every unit per candidate | Russia 1719: the serial province loop −72 %, the whole tick −9 % (§6a) |
| `separatism_end` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: the day a province's separatism ends, without the search of its owner's history that cannot change it (§6a) | see §6a |
| `land_maintenance` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: a country's army maintenance asks the game for the base cost once per regiment type and reads the one modifier value it needs, instead of building a modifier list per regiment (§6a) | see §6a |
| `core_expiry` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: the monthly check of cores on foreign provinces leaves out the walk over a province's history when a cheaper date already keeps the core (§6a) | see §6a |
| `variable_op` | Simulation, prototype, off by default, on in the M&T 3.0 profile: the script effects that change, subtract, multiply and divide a variable write the entry they found, without the store's second lookup (§6a) | M&T 1570: the stores −27.5 % or more; the whole tick not slower |
| `trade_access` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: a country's list of trade nodes, made with one pass over its agreements instead of a search for every country in every node (§6a) | see §6a |
| `variable_index` | Simulation, prototype, off by default and in every profile: a province's script variables found through an index instead of the game's hash and bucket walk; slower in the game (§6a) | M&T 1512: the year +3.7 % or more (slower) |
| `rebel_pick_memo` | Simulation, prototype, off by default and in every profile: a province's most likely rebel type kept across a script loop over provinces whose body writes only variables and province modifiers, while the province's variables and modifiers that the rebel types' triggers read are unchanged and every other trigger kind in them is on an audited list (fail closed) (§6a) | not measured yet |
| `army_power_memo` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: the serial daily country phase's army strength sums (`0x93C790`) computed on Bellows' threads before its loop and answered from the inputs they were read from, compared word by word (§6a) | see §6a |
| `modifier_add_calc_once` | Simulation, prototype, off by default, on in the Default and M&T 3.0 profiles: the add-province-modifier effect `0x60C230` leaves out its second recalculation of the province's modifiers when it repeats the one just done (§6a) | M&T 1512: the ticks of 1 and 2 January −4.0 %; elsewhere not slower |

The table's start-up modules are in the order they were ported; §6a has the
results per module and release.

Diagnostics, off by default and meant for the lab (`zip_profile`,
`token_dict_profile`, `range_profile`, `tick_profile`, `army_search_profile`,
`score_probe`, `monthly_probe`, `province_loop_probe`, `alloc_probe`, `stat_probe`, `parfor_probe`), are shipped as settings; their output files
and counters may change in any release. The lab's deeper tools (`file_trace`,
deep API counters, heap sampling) are not shipped.

## 3. Changes needed when moving from the lab (D)

- The lab build patched a copy of `eu4.exe` (added import, miniz call sites)
  and ran it from a folder of junctions. In the plugin every executable change
  becomes a runtime change through the Anvil host (plugin API 2: call
  redirects, import replacements, pointer swaps, function hooks and one block
  replacement); Anvil owns the stubs.
- Configuration: Anvil settings (`plugin/settings.toml`; the player's values
  in `anvil/data/bellows/settings.toml`, `ANVIL_BELLOWS_<NAME>` overrides for
  the lab harness). Up to 0.7.0 it was `anvil/data/bellows/config.toml` and
  `EU4SB_<NAME>` (§6b).
- Writable data lives in `anvil/data/bellows/`. The prefetch
  manifest and the warm-up list become one **access profile** (see §3a)
  instead of a lab-generated manifest.
- Readiness comes from the `anvil-game` plugin (`anvil-game.ready`); modules
  stop their start-up behaviour at that point as in the lab.
- Build identity: `build` of `plugin/symbols.toml`; every address and expected
  byte is declared there once, so a future port touches that file.

## 3a. Access profiles: shipped base layer + learning per mod set (D)

`ram_prefetch` must know which files and archive ranges the game will read;
`open_warmup` which files it will open. Both are the same knowledge, kept as
an access profile: entries (source, path or archive entry, first-use order,
bytes read), each attributed to its **source** — the base game or a specific
mod.

1. **Base layer, shipped with the plugin per game build**: generated in the
   lab from a start without mods; contains only paths, sizes and order (no game
   content). Works from the very first start on any machine.
2. **Per-mod-set profile, learned**: key = enabled mods (from `dlc_load.json`
   in the game's user folder: `-userdir`, then `userdir.txt`, then Documents;
   a `-userdir` folder that does not exist yet is an empty mod set, and that
   start learns no profile) + game build. Every start records what the game actually opened/read and
   merges it into the profile: this start's entries in first-use order, then
   the earlier entries it did not open, since a later start may open them,
   unless the file or ZIP member is gone. A file that exists and is no longer
   opened stays. First start of a new mod set: base layer + definitions-only
   "all" list of the mods' folders (filtered as in the lab warm-up), then
   refined by learning.
3. **Per-mod layers (later, same format)**: because each entry records its
   source, layers per mod (key: mod id + version/update time) can be extracted
   and composed for a new mod set made of known mods — base layer minus files
   the mods override, plus each mod's layer — without a learning start. A mod
   update changes its key; the old layer is used, validated by file size and
   time, until the new one is learned.
4. Memory budget for prefetch (default 1 GB, setting `ram_prefetch_budget_mb`; the lab used 2 GB) and prefetch order
   = first-use order.

Start with 1 and 2; keep the source attribution from day one so 3 needs no
format change.

## 4. Correctness safeguards (D)

- Modules that replace a game computation keep the lab's modes: `verify`
  (compute both, keep the game's result, count mismatches) and on (sampled
  comparison every 256th call, disable on mismatch).
- Startup caches answer only what is provably identical and fall back to the
  original otherwise; all switch off when the game is ready (`anvil-game.ready`),
  except `verifypath_listing` while `verifypath_session` is on (its default).
- Counters per module are written to the plugin's section of `anvil.log` once
  the game is ready (requests, hits, fallbacks, mismatches).
- Same answers do not mean the same heap. Two AI decisions of EU4 1.37.5 sort
  (score, object pointer) pairs with a comparator that breaks equal scores by
  the pointer: `0xB3450` picks leaders for armies (`assign_leader`) and
  `0x137AC0` (`ai_foreignminister.cpp`) ranks countries (#79, a scan of the
  whole `.text` in the lab; virtual calls not followed). mimalloc `startup`
  moves the game's pre-ready blocks off the process heap by design, and
  Bellows' own allocations share that heap, so objects of a save loaded after
  ready sit elsewhere than without Bellows and such a tie can go the other
  way. On the lab's 1640 save the first difference was one `assign_leader`
  between two leaders with the same pips (28 March 1640), repeatable per
  configuration. A separate arena for Bellows' allocations would not bring the
  vanilla choice back (mimalloc `startup` changes the heap on purpose), so the
  behaviour is documented instead ([measurements](measurements.md#ai-ties-and-multiplayer), which
  also has a divergence on a 1444 save that these ties do not explain). In MP
  the host's AI decides and its commands go to every player: in the lab's MP
  test (host with 0.17.0 defaults, client without Bellows, 233 days) the
  client received 21,011 commands from `server.cpp`, including 73
  `assign_leader`, and the game's default out-of-sync check (random-number
  count and seed, without `-hardoos`) reported nothing; a lab plugin that draws
  one extra random number on the host made the client go out of sync within 2
  days. The code every machine runs (daily tick, command execution) showed no
  address ordering that changes game state. For determinism pairs the lab
  breaks these ties by object id with a lab-only plugin.

## 5. Testing (D)

- Native unit tests in `tests/` (one program per test, run by `ctest`): the
  cores of the modules that compute something (access profiles, path rules,
  the ZIP reader, mimalloc heap, trigger profile lookup, metascript substitution and
  blocks, token dictionary cache, range witness and its statistics, frame
  pacing, modifier merge, province modifier view, save compression, the
  diagnostics' cores), settings and their migration, the rename from EU4
  Startup Boost, `bellows.dll` loaded against a stand-in host
  (`test_plugin_load`, with the benchmark service) and `anvil check plugin`
  (`symbols_lock`). `verifypath_listing` and `exists_index` are tested on real
  folders (with a junction), apart from their hooks. `open_warmup` is tested on
  real folders too (the list a start chooses, the opens it learns, the open
  ahead of the game), and `ram_prefetch` without the game (the budget with
  waiting workers, a member's states when the game opens it first, reads served
  from a buffer, DEFLATE members with zlib in place of the game's `tinfl`).
  `attr_cache`, off by default, has its path rules tested, not its hooks.
- In-game validation with the lab harness: start-up series against vanilla,
  game logs compared, save loading checked, and `"verify"` sessions for the
  modules that replace a game computation (start-up and simulation). What
  every release runs before its draft is published, and the budgets, are in
  [release-gate.md](release-gate.md).

## 6. Stages

1. Skeleton plugin on Anvil stage 1 (manifest, config, logging, counters).
2. Port modules in order of independence: `mimalloc`, `verifypath_listing`,
   `exists_index`, `trigger_intern`, `metascript_subst`, `open_warmup`,
   `attr_cache`, `ram_prefetch` (largest; depends on miniz call-site patches).
3. Measure against the lab build; release candidate.

## 6a. Results of stage 2, first slice (0.1.0)

Modules ported: `mimalloc`, `verifypath_listing`, `exists_index`,
`trigger_intern`, `metascript_subst` (`src/modules/`, addresses only in
`src/build.hpp`). Patches go through Anvil: IAT slots and the vtable slot via
`patch_bytes` (expected pointer values), the verifyPath site via
`patch_bytes` + a stub in `alloc_near_image`, the trigger and metascript
sites via `redirect_call`. Plugin: 10 patches, loaded in ~42 ms at the entry
point.

Findings while porting (both also apply to the lab build):

- **`trigger_profile.txt`**: the game ships it in its root folder (332 KB);
  at start-up `0xB9B5A0` reads it and fills the trigger profile map (6870
  entries, each a trigger shape and a number). The lab's junction copies listed root files explicitly and missed
  it, so every lab measurement ran with an empty map. With the real file the
  module takes its hash-consing path for all 2.35 M calls; verify run: 0
  differences.
- **Write directory**: `verifypath_listing` in verify mode found 2 differences
  per start, both `logs/error.log` / `logs/error_old.log` in the PhysFS write
  directory (Documents\…\Europa Universalis IV), which the game renames during
  start-up after the listing was read. Both listing-based modules now never
  answer for the write directory or anything inside it (`PHYSFS_getWriteDir`);
  after the change: 0 differences. The comparison (`src/modules/write_root.hpp`)
  takes `/` and `\` as one separator and a run of separators as one, since the
  mounted root and the write directory come from different calls and a
  `-userdir` the player typed may use either.

Verify start (`verify` for all four modules that have it): verifypath
932,405, exists_index 16,074, trigger_intern 2,347,067, metascript_subst
320,905 comparisons, 0 mismatches.

Timing (lab smoke harness `scripts/anvil-smoke.ps1`, junction copy with the
original `eu4.exe`, loading screens pre-opened, 3 interleaved starts):
Anvil without plugins 34.96 / 35.50 / 34.70 s (median 34.96 s); with the
plugin 15.65 / 15.38 / 15.40 s (median 15.40 s). `setup.log`, `error.log`,
`system.log` identical between the two.

### Per-module contribution (0.2.0 work)

Leave-one-out series `sb-loo1` (all modules on, then each off; 2 interleaved
starts each; ±1–2 s run-to-run noise): all 16.69 s; without
`verifypath_listing` 25.04 s; without `mimalloc` 18.29 s; without
`exists_index` 16.58 s; without `metascript_subst` 16.71 s; without
`trigger_intern` 15.92 s.

Direct cost measurement in one start (verify mode times our code and the
game's original separately): `trigger_intern` — original 682 ms for 2.35 M
calls, ours ~1263 ms, i.e. **slower** with the real (non-empty) map;
`metascript_subst` — original 860 ms, ours ~64 ms. `trigger_intern` was
therefore **off by default** (kept with its verify mode; a cheaper
canonicalization could revisit it, but at most ~0.7 s is available).

Cheaper index (on by default since this change; a `config.toml` written by
an earlier version keeps its `"off"`): the structure table holds only
the map keys and their substructures (arena + open addressing, built with the
index); a node's shape is only looked up, and a miss marks it "foreign"
(answer 0, and its parents are foreign too), since a key consists solely of
key substructures. Inner nodes are memoized in a flat pointer table presized
from the registry's two set sizes (+0x10, +0x50); leaves skip the memo.
Measured in the game (lab junction copy, warm starts): verify 0 mismatches
over 2,347,067 calls; our part ~487 ms against 628 ms for the original; in
on mode 417–436 ms summed per call. An interleaved on/off series of start-ups
(5 vs 7 starts) gave 12.25 ± 0.50 s vs 12.37 ± 0.36 s to `Running
application`: consistent with ~0.2 s, but within the noise.

Hook overhead: timing every call (two QPC reads and a locked add) and the
interlocked hot-path counters cost ~0.1–0.2 s offline. A locked instruction
waits for the walk's outstanding cache misses, and a timed call cannot overlap
its misses with its neighbours', so per-call timing also inflated the result.
The hook now counts with plain updates (the game looks the triggers up from one thread
under its own mutex) and logs the span from the first to the last call
(QPC at every 16th entry; the game's loop overhead included). Offline 474 →
360 ms; in the game the span is 381–395 ms (verify: 0 mismatches). The index
is released at the ready report.

### open_warmup and access profiles

Ported with the learned profile per mod set
(`anvil/data/bellows/profiles/<build>-<dlc_load hash>.txt`), the
shipped base layer `plugin/profiles/eu4-1.37.5-steam-win64.txt` (10 695 game
files, generated from a learned profile by keeping only `@\` game-folder
entries — an approximation of a start without mods, because the lab's mod set
was not changed) and the filtered "all" list for mods. Learning uses the
game's `CreateFileW` import through Anvil `replace_import` and saves at the
game-ready event. Warm starts: first start without a profile — "all" list
13 619 entries in 1.86 s; with the base layer — 11 413 entries in 78 ms;
learned profile — 11 503 entries in 76 ms; start ~15.1 s in each case. The
cold-start effect (lab: 61 → 15 s) still has to be measured with the plugin
after a reboot.

### token_dict_cache

The script tokenizer (`0x170E700`) looks every word token up in a global
case-insensitive ternary search tree (`0x2326720`, `0x6E4880`): one CRT
`tolower` and one node per character. `token_dict_profile` (diagnostic)
measured ~8.7 M lookups per start, 16.7 nodes per successful lookup and a
215 k-node tree that grows during loading (get-or-add appends to the run-time
token vector `0x242B8A0`). The tokenizer's call site is redirected to a
per-thread open-addressing cache keyed by the token with ASCII letters
lowercased; hits stay valid until the tree is rebuilt, misses only for the
run-time token count read before the lookup. On by default and kept out of the
written `config.toml`, so existing files get it too.

Since the session-wide change the module also hooks the get-or-add
(`0x170D410`, the only code besides the token teardown that writes the
run-time vector) and logs the hash of each lowered word after the call
returns. A miss is marked with the log's length, read before its lookup while
no get-or-add call is in flight, and is kept while no call is in flight and no
word logged after its mark has the key's hash (a word with a byte ≥ 0x80
matches every key); otherwise the tree is asked again. The game's token count,
read without the game's lock, plays no part in a miss: a read across the
vector's reallocation (old begin, new end) only empties the cache. The token
teardown (`0x170D910`: on the first start without a language, after its
language screen, and at exit) deletes the run-time tokens, empties the tree
and clears the initialised flag (`0x2357B30`); the next lexer inserts the
static tokens again outside the get-or-add and sets the flag after them. The
module starts again instead of turning off: once the teardown returns, a
generation is raised and each thread's cache is emptied at its next call;
calls during the teardown go to the tree and store nothing; a miss gets a mark
only while the flag is set. Menu returns and further save loads do not call
the teardown. The module no longer stops at the ready marker: save reads go through the same
tokenizer. The log starts at the ready marker: until then the hook only counts
calls in flight, and a miss is kept while the run-time token count is the one
read before its lookup, as before (logging every word added during start-up
made the M&T start ~1.5 % slower). A full thread cache (2^20 entries) starts again small; the log
holds at most 2^23 words, after which misses are no longer kept.

Lab: verify start 0 mismatches over 8,447,519 cache answers; offline on the
real keys 261–304 vs 704–723 ms (shuffled) and 137–142 vs 233–246 ms (runs);
two interleaved start-up series −0.43 s (8/8 pairs) and −0.32 s (5/8), −0.38 s
over 16 pairs (Anvil ready time); game logs identical in all starts.

### range_profile (diagnostic, simulation)

The first module aimed at the simulation, not the start. In the lab's profile
of a year at speed 5 (1720, Russia 1719 save) 17% of the main thread was one
chain: the province day (`0x9F52E0`) checks whether a country can still reach
a province (`0x3532C0` → `0x3520D0`), and `0x3526B0` takes the minimum
distance from the country's flagged provinces to the target, calling the
province distance `0x2D2520` for each, with an early exit below the threshold.

`range_profile` (off by default, not in the written `config.toml`) hooks
`0x3526B0` and `0x2D2520` through Anvil `hook_function` only to observe: every
check is recorded with its country, province, value, in-range answer, the
distance calls inside it, its time and its caller. The game is usually closed
without a clean exit, so a thread writes `range_profile*.tsv` to the data
folder every 5 s: a summary, per game day, the 5000 busiest (country,
province) pairs and the callers.

Lab, `sim-range-8-a` trial 2 (only `range_profile` on, 8 workers per pool):
the year 1720 took 27.73 s, of which 5.07 s (18.3%) inside the checks; 143,482
checks (393 per day), 12.5 M distance calls (87 per check, up to 1497); every
check came from `0x3520D0`. Over the whole session (655 game days) 1597 pairs
of 85 countries were checked, each about once a day; their values changed only
65 times (52 pairs) and the in-range answer twice. A memo per pair would
answer almost every check if it can tell when the inputs change: the country's
province list, the province flags and lists the check reads, the range
modifier and the range bonus.

### range_witness (simulation)

`range_profile` showed what dominated the check: 97.5% of the distance calls
went into walks that ended "in range", after 92.6 provinces on average, and the
walk usually ended at the same province day after day. The answer 0x3520D0
uses is only `value <= threshold`, and the walk stops at the first province
below the threshold; so any province below the threshold gives the same answer.

`range_witness` redirects the call at `0x35214C` (in `0x3520D0`). Per
(country, target province, threshold) it keeps the province that ended the last
walk (the witness), from the country's own list or from a related country (the
second walk over the relation records at `+0x1510`, parallel to the country
array at `root+0x1CE8`, qualified through the record's list at `+0x128` and the
flag `+0x11F`, with the related country's own bonus through `+0x1420` and
`0x7ACEC0`). A check first evaluates only the witness with the game's own
functions and formula: still in the list, bit `0x10` at `+0x958`, the country in
the province's list at `+0x490`, `min(0x2D2520, straight line) * 1000 / (1000 +
bonus) < threshold`. Then it writes the value the original would write when
stopping there. Otherwise the original walk runs and a new witness is looked
up; when none exists (the answer came from a value exactly at the threshold),
the lookup waits 30 game days. Nothing is kept across loads beyond what the
session builds: the witnesses are forgotten on anvil-game's session event (a
save loaded, also from the in-game menu, or left) and when the date goes back
(for a load without the event); `resets` in `range_witness.tsv` counts both.
`verify` always runs the original and compares.

Counters go to `range_witness.tsv` in the data folder every 5 s. In `verify`
the first 32 cases of each kind of mismatch (`verify_disagree`: a valid witness
but the original says out of range; `verify_value_differs`: the original
stopped at the witness and wrote another value) are also kept: copied into a
fixed array inside the check when detected (no allocation; later cases are only
counted), and appended to `range_witness_mismatches.tsv` by the same writer
thread. The file is started with only its header when the module installs in
`verify`, so an empty table means no mismatch in the session; `on` neither
creates it nor keeps anything. One row per case:

| Column | Meaning |
| --- | --- |
| `kind` | `disagree` or `value_differs` |
| `day`, `date` | game day (days since 1.1.0, 365-day years) and the same as `year.month.day` |
| `country`, `country_id` | the checked country's pointer and its id (bits 32–47 of `+0x20`, the index into the country array) |
| `target`, `threshold` | target province id and the threshold of the key |
| `witness_related`, `witness_owner_id`, `witness_province` | the witness: `-1` for the country's own list, else the index of the relation record, and the id of the country whose list holds it |
| `witness_value` | the module's value at the witness, before the original's rounding to thousands |
| `original_value` | the value the original wrote (`-1` when it returned null) |
| `first_below_related`, `first_below_province` | where the walk stops by the module's formula, evaluated after the original (for `value_differs` this is the witness by definition) |

The country tag is not written: no offset for it is validated in
`symbols.toml`. The province at which the original itself stopped is not
observable from its result; `first_below_*` is the module's reconstruction.

Lab (EU4 1.37.5, Russia 1719 save, 8 workers per pool, only this module on,
Tongs-driven year 1720 at speed 5; lab `docs/simulation-profile.md`):

- `verify`, two full sessions with the first walk only: 361,622 witness
  answers, all equal to the original's, and in 359,338 of them the original
  stopped at the witness and wrote the same value; 0 differences. With the
  second walk (one session, ~200 game days): 72,233 answers, 0 differences,
  72,042 same values.
- `on`: 92% of the checks answered from the witness (236,981 of 258,100 in a
  session, 56,197 from a related country); time inside the checks 1.2 s per
  session instead of ~9 s.
- Interleaved series (ABBA, one launch per trial): `on` 20.68, 20.48, 21.02,
  20.05 s for the year, `off` 27.29, 27.58, 27.91 s (one `off` trial rejected
  on an event pause): −7.0 s (−25.5%), no overlap. Main-thread CPU 19.1 s
  instead of 25.5 s per year.

- `verify`, one session from 17 March 1719 to 1 January 1727 (both walks, the
  game driven year by year at speed 5, two event pauses resumed): 1,106,039
  checks, 1,021,812 witness answers, 0 disagreements; in 1,016,682 the
  original stopped at the witness and wrote the same value, 0 different.

On by default since then, like `token_dict_cache` (kept out of the written
`config.toml`, so existing files get it too). Still open: other saves, mod
sets and much later dates.

### frame_pacing (simulation)

On by default since 0.15 (off and experimental in 0.12–0.14). At speed 5 the lab's profile of year 1720 put about 16% of the
main thread's samples inside frames the game draws from within the daily tick
(lab `docs/simulation-profile.md`, "Klatki rysowane w trakcie ticku").
`0x769EA0` is called about 40 times between the stages of the tick and draws a
frame (`0x14C25A0` with `outer` = 0) when the time since the last one exceeds
base `[0x245B070]` (1.0) times the table `0x1C33E18` indexed by the speed at
`+0x1E08` (0.02 for speeds 1-4, 0.05 for speed 5; the index is the speed minus
one, checked in the game).

A mid hook after the clock read (`0x769F78`) replaces the threshold in xmm6 at
speed 5 with `frame_pacing_interval_ms` (100 ms by default, chosen from the
series below; never with a
shorter one than the game's own); the game still
decides with its own clock and last-frame time. A second mid hook on the
drawing branch (`0x769F9A`) counts the frames per speed into
`frame_pacing.tsv`. `frame_pacing_interval_ms = 0` keeps the game's threshold
and only counts. The simulation does not read these frames; what changes is how
often the screen and input are handled inside long days.

The interval and `frame_pacing_input` are `restart = false`: a change in the
overlay reaches the module through `Host::subscribe_setting`, on the thread
that made it, which stores them in atomics the hook reads at every check; the
next check uses them. The log says so, and `frame_pacing.tsv` counts the
changes (`changes`). The module `frame_pacing` itself applies at the next
start, so `off` still means no hooks at all; an interval of 0 turns the effect off until
another value is set, since the hook reads the interval at every check.

With `frame_pacing_input = "draw"` (the default since 0.13) frames are skipped
only while no input waits. A waiting key press, click or wheel turn gets a
frame at the next check, whatever the game's threshold (at most one every
10 ms; the frame takes the input out of the queue), so the game reacts sooner
than without the module; mouse motion gets the game's own threshold, so moving
the mouse costs no more frames than the game draws itself. Input waits either
in the main thread's Windows queue (`GetQueueStatus` with `QS_KEY`,
`QS_MOUSEBUTTON` and `QS_MOUSEMOVE`; SDL reads that queue only when a frame
pumps events, and the check runs on the main thread, which owns the window) or
in SDL's own queue (`SDL_PeepEvents` of the statically linked SDL 2.0.4 at
`0x17467A0` with no buffer and `SDL_PEEKEVENT` counts the events of a type
range; events pushed by another plugin, such as Tongs, are there). The queues
are probed at most every 2 ms of the game's clock (checks in between reuse the
answer), with one `SDL_PeepEvents` over keys, buttons and motion and a second
one only when something waits. A first version that kept only the
game's threshold while input waited was no faster than `"wait"`: input almost
always arrived when the time since the last frame was still below 50 ms, so
the game's own rule would not have drawn either, and the outer frame between
days handled it. `"wait"` keeps the 0.12.0 behaviour: the longer interval also
while input waits. `frame_pacing.tsv` counts the probes (`input_probes`), the
frames drawn for a press (`input_press`) and the checks with mouse motion
waiting (`input_motion`).

Lab measurement of `"draw"` (lab `docs/bellows-frame-pacing.md`, "Reakcja na
wejście"; EU4 1.37.5, Russia 1719 save, Bellows defaults plus this module):

- Input latency at speed 5 (Tongs `pause`, 60 presses per session, normal
  Process Lasso rule): median 21 ms (p90 82 ms) against 51.5 ms (p90 92 ms)
  without the module, 120 presses each, sessions ACCA with the final build;
  an earlier ABCCBA series gave 21 / 50.5 / 72.5 ms for `"draw"`, without the
  module and `"wait"`.
- Year 1720 at speed 5 (SIMULATION, 8 workers per pool, interleaved): 20.8 s
  (4 trials, 19.1–21.4) against 23.4 s without the module (6 trials,
  21.1–33.9), -10.9%, permutation p = 0.09; `"wait"` 19.4 s (7 trials). In
  the same series `"draw"` and `"wait"` differed by +2.3% (p = 0.94): the
  probes cost no measurable time.
- Real key presses (Space through `SendInput` to the game window, 53 presses
  each, sessions ABBA, the 0.13.0 release build): median 21.6 ms (p90 66 ms)
  against 56.8 ms (p90 114 ms) without the module; the module drew 27-33
  frames per session for the presses it found in the Windows queue.
- Frame rate at speed 5 with no input (Tongs `frames`, 30 s windows, Russia
  1719 and a 1 January 1821 save): 16.4 and 15.8 frames a second against 22.5
  and 22.7 without the module. The frames between days stay (one per day);
  the frames inside the tick drop from 8.5-9.4 to 1.5-2.6 a second, and the
  longest gap between frames stays the same (575 against 585 ms in 1719).

Lab (EU4 1.37.5, Russia 1719 save, 8 workers per pool, Bellows defaults plus
this module, year 1720 at speed 5 through Tongs; lab `docs/bellows-frame-pacing.md`):

- Live check at 250 ms: 5 frames inside the tick in ~10 s at speed 5 instead
  of ~13 per second in an earlier check without the module; frames between
  days were 20 per second (9 in that check), so the screen still updates about
  20 times a second.
- Two interleaved series (one launch per trial, both arms with the hooks
  installed; the control arm keeps the game's threshold): 250 ms median
  19.23 s for the year (n = 8, 18.72-25.23; seven of eight at 18.72-19.68),
  the game's threshold 21.19 s (n = 7, 19.98-25.05): -1.96 s (-9.2%,
  permutation test of the medians p = 0.049); main-thread CPU -7.8%. The
  second series alone: -6.9% (p = 0.11). Six trials were rejected on event
  pauses, in both arms. About 22 frames inside the tick per session at speed 5
  instead of 210-340.
- Input latency at speed 5 (Tongs `pause`: Space pushed into the game's SDL
  queue until the pause flag is set, 10 ms polling; normal CPU affinity; ABBA
  sessions, 120 presses per arm): 250 ms median 76 ms, p90 189 ms, max 401 ms;
  the game's threshold median 52 ms, p90 89 ms, max 183 ms. Input is handled
  later, mostly in the tail: with 250 ms it waits for the frames between
  days. While paused there is no difference.
- Shorter intervals (one more series each, few valid trials): 100 ms -8.5%
  (n = 2) and 150 ms -9.1% (n = 3) for the year against the pooled control,
  as 250 ms; key press median 72.5 and 78.5 ms, p90 135 and 159 ms. The median
  cost stays (input waits for the frames between days whatever the
  interval); the tail shrinks with the interval.
- 100 ms, interleaved series of its own (ACCAACCAACCA): 20.17 s for the year
  (n = 4, 19.35-21.91) against 22.80 s with the game's threshold (n = 5,
  22.53-23.94): -11.6%, p = 0.024, no overlap; main-thread CPU -10.3%. Hence
  the default of 100 ms: the gain of 250 ms with the shortest latency tail.
- Not measured: time until the reaction is on screen, other saves and dates.
  This series is from 0.12–0.14, when the module was off by default for that
  median cost; it is on by default since 0.15 (see above).

#### The outer cadence (`frame_pacing_outer_fps`, since 3.0, off by default)

At speed 5 one outer frame (`0x14C25A0` with `outer` = 1, from `0x8137C0`)
runs one game day: the day is posted by `0x757AD0` inside the frame, and the
frame then refreshes the HUD and draws. With `frame_pacing_outer_fps` above 0,
an outer frame skips the screen and the HUD while nobody uses the game: the
render (`0x8183B0`), the alerts (`0xDF5860`), the top bar (`0x1435530`), the
outliner (`0x128CD30`) and the membership buttons (`0x80C9F0`) return at once.
The day itself, the commands and the frames inside the tick run as before; the
simulation reads none of the skipped calls (the change is checked with the
repeatability pair and `verify`, see the PR).

A frame is decided at its start and draws when any of these holds: the game is
in multiplayer, not at speed 5, or ran no day in the last frame (paused, a
menu, a load); the game window is not the foreground window; input waits in
the Windows or SDL queue, or the session saw input (`GetLastInputInfo`) less
than 400 ms ago; the token bucket owes a frame. The bucket earns
`frame_pacing_outer_fps` tokens a second, holds at most two, and every drawn
frame takes one, so the screen is drawn at most that often on average, with no
run of skipped frames longer than the cadence needs (at 15 FPS on 50 ms days:
three frames of four). Frames slower than the cadence all draw.

An autosave also draws: when the render of a frame decided as a skip finds the
game's autosave request or its AUTOSAVING text flag set (the in-game screen
object's two bytes that `0x826B00` writes, read from its code per build), that
frame draws after all, so the player sees the text as without the cadence. The
HUD refreshes of that frame that ran before the render stay skipped. Counted as
`outer_draw_autosave`, also in `frame_pacing_check`.

`frame_pacing_check` (Diagnostics) decides the same way but draws every frame,
and counts what it would skip. `frame_pacing.tsv` gets `outer_fps`,
`outer_mode` and a counter per reason (`outer_frames`, `outer_would_skip`,
`outer_skipped`, `outer_draw_bucket`, `outer_draw_input`, …) and per skipped
call (`render_skipped`, `alerts_skipped`, `topbar_skipped`,
`outliner_skipped`, `membership_skipped`).

#### The HUD throttle (`frame_pacing_hud_ms`, since 3.0, off by default)

The same four HUD refreshes run in every frame, also in frames that bring no
new game day: paused, between the days of speeds 1–4, and the frames drawn
from inside the daily tick. Paused, they are about 7 ms of an 18 ms frame in
the lab (the alerts alone 4.8 ms, the top bar 1.3 ms, the outliner 0.8 ms).
With `frame_pacing_hud_ms` above 0, each of them runs at most every
`frame_pacing_hud_ms` and at once when a game day ran since its last call, when
input waits or the session saw input less than 400 ms ago (the outer cadence's
probe), or in multiplayer; otherwise it returns at once. Its content changes
with a day, the player's input or a command, so anything that arrives without
input (a console command, a change of the played country) shows at most
`frame_pacing_hud_ms` late. At speed 5 every outer frame has a new day, so the
throttle changes nothing there; the outer cadence decides first, and a frame it
skips is not counted again.

`frame_pacing_check` decides the same way (100 ms when no interval is set) and
counts without skipping. `frame_pacing.tsv` gets `hud_ms`, `hud_mode`,
`hud_checks`, `hud_would_skip`, `hud_skipped`, a counter per reason to refresh
(`hud_call_first`, `hud_call_new_day`, `hud_call_input`, `hud_call_multiplayer`,
`hud_call_interval`) and per refresh skipped (`hud_alerts_skipped`, …).

### pops_pacing (simulation)

The main loop calls `POPS_RunCallbacks` (`pops_api.dll`, Paradox's online services) twice a frame:
from `0x14C5810` and from `CPopsWrapper::Update` (`0x14ADA90`). When no socket is ready the library
ends that call in `Sleep(1)` on the main thread. At the fastest speed a frame follows every game day,
so these sleeps add up to a few percent of a year in which the main thread does nothing.

The module replaces the import of `POPS_RunCallbacks` in `eu4.exe` (no game address, no change to
`pops_api.dll`). A hook on the daily tick notes the time of the last game day and the speed the game
ran it at. A call of the pump waits when all of this holds: single player (anvil-game's session
event), speed index 4, a game day less than 1 s ago, and that context was pumped less than 500 ms ago.
Every other call goes to the game's function as it came, so the menus, a paused game and the
slower speeds keep the game's rate. Each of the two contexts gets its own clock: both also run
the library's work behind the callbacks (HTTP transfers), which only comes later, never not at all.

The simulation is the same because only the moment the callbacks run changes, and nothing in the
daily tick waits for them. `"verify"` calls the game's function every time and counts what `"on"` would
leave out; `pops_pacing.tsv` has the calls, what was left out and the time in the pump.

On by default since 1.4. What can come later is what the pump delivers: `eu4.exe` imports 49 of the
library's functions (48 on GOG, without the Steam ticket), for the Paradox account, the social part (friends, chat, presence), file storage,
the news feed and telemetry, and none of `POPS_Mods*` or `POPS_Achievements*`, in either build.
Achievements go through Steam or GOG Galaxy, and `SteamAPI_RunCallbacks` is another import and
keeps its rate. A callback waits at most
500 ms longer than the game's own frame would have made it wait, and only while game days run at the
fastest speed in single player. The library's HTTP transfers run inside the pump, so one that is in
progress at that speed moves on at two pumps a second until the game pauses or slows down; a
multiplayer session is noticed in the next frame (anvil-game's session event) and goes back to the
game's rate. Not tried: a live chat message or a file transfer at speed 5, which needs a second account.

### never_throttle (simulation)

Off by default; on in the Default and `mt3` profiles since 5 December 2026: a minimized single-player game
at speed 5 runs at full speed, for the same processor time per game day ([measurements](measurements.md)).

With the window minimized the game runs a year at speed 5 two to four times slower than with the window
visible. Windows is not the cause (opting out of power throttling changes nothing); the game throttles its
own main loop. The frame function (`0x14C25A0`) waits in `SDL_Delay`:

- 50 ms and no frame while the application's in-background flag (`+0x2F9`) is set;
- 100 ms before a frame it would draw while the graphics device is not usable (`+0x530` of the graphics
  object), which is the case while the window is minimized; 0 ms otherwise.

One flag of the application object, `+0x32B`, skips both waits. The game writes it only in the console's
timing switch (`0xB7AD50`, `timer start` / `timer restart` set it, `timer stop` clears it); that is also
where `plugin/symbols.toml` takes the global of the application object (`0x242BF50`) and the offset from.

The module hooks the daily tick to note the speed and the time of the last game day, as `pops_pacing` does,
and decides once a frame (anvil-game's frame event, on the main thread) whether the flag should be set: a
single-player game (anvil-game's session event) that ran a day at speed index 4 less than 1 s ago. It writes
the flag only when that changes, and clears only a flag it set, so `timer start` keeps working. There is no
`"verify"`: the flag changes only how long the main loop waits, not what it computes, and no game answer is
replaced. `never_throttle.tsv` has the frames, the frames with the flag set, the sets and clears, and the
time the flag was set.

Costs: a minimized game at speed 5 uses more processor time per second, since the same year takes less wall
time (lab, flag set from outside: 0.49 → 1.17 cores on vanilla, 0.74 → 1.14 on Anbennar; about the same
processor time per game year). A paused or slower game keeps the game's waits. Not tried: a window covered
but not minimized, full screen with alt-tab (a lost device may need the 100 ms wait while it resets),
laptops on battery.

### port_table (simulation)

On by default since 1.4. `0x350B80` rebuilds a country's table of the nearest port when
the country's flag `+0x2887` is set: for each province of the map it walks the
country's provinces, then its row of relations and the provinces of each friend,
and calls the distance function for the ports it finds. On the 1821 save the
months with these rebuilds cost 575-651 ms against 235-305 ms for the others, and
the table takes 295-362 ms of that, half of it for one large country.

None of the walks depends on the province being filled in, so `port_table`
collects the ports once and goes over only that list. The ports keep the game's
order and the comparison stays strict, so a tie ends on the same port. The
distance (`0x2D2520`) and the range (`0x350A20`) are the game's own functions;
the distance calls stay, so what is saved is the walks. A first build of the
table and a country that has nothing to fill in go to the game's function.
`"verify"` runs the game's function on the real table and `Fill` on a copy and
compares every cell; `"on"` does that for every 32nd rebuild and goes back to
the game's function for good after a mismatch. `port_table.tsv` has the counters.

**Trade-node downstream test (prototype, draft).** `port_table`'s switch also
hooks `0xB5BD90`, which answers whether trade node B is node A or lies
downstream of it (callers: the AI's merchant placement and the best trade
capital). The game walks A's outgoing links depth first with no visited set,
so a node reachable along several paths is walked once per path: under the
lab's CPU emulator one call on the base game's graph (80 nodes, 159 links)
takes ~130,000 instructions on average over all ordered pairs and up to
~4.4 million. `trade_downstream_core.hpp` walks the same links of the live
graph in the same order (manager `+0x18`, count `+0x24`, node stride `0x138`,
definition `+0xA8`, outgoing records `+0x98..+0xA0` of `0x78` bytes, target
index at `+0x30 -> +0xD8`) but enters each node once, with per-thread stamps:
a node it finished holds neither B nor a way out of the walk, so walking it
again, as the game does, returns false as well. Nothing is kept between calls,
so no change of the graph can leave it stale; a random New World, for one,
rewrites the links of the base game's definitions in place (`0x8BD6D0`). It
leaves to the game's function a link back to a node on the walk's path (a
cycle: the game's walk would not end), a link to an index outside
`1..count-1` met before B (the null node, whose links it does not read), a
node without a definition or with a broken record vector, and A outside the
array. On the base game's graph it takes ~230 ns a call against ~4.7 µs for
the game's walk written out in C++ (`test_trade_downstream` with the corpus).
The function's bytes are the same in all three builds. `"verify"` runs the
game's function on every call the walk answers and compares; `"on"` compares
every 1024th such call of a thread and goes back to the game's function for
good after a difference. `trade_downstream.tsv` has the counters. It shares
the switch rather than adding a module because of Anvil's limit of 32
modules.

**Border distances once per pair** (`border_distance_pairs`, a prototype under this
module, off by default). `0x2D0B30` recomputes a country's two rows of border
distances (`+0x2398`, `+0x23B0`, one uint16 per tag): for every other index of the
game state's country list (`+0x1CE8`) the least distance between the two
countries' border provinces, or 64000, written into both countries' rows. The
all-country pass `0x7760B0` (a save's load, the game data setup after it, a
multiplayer resync) calls it for every country in list order, so each pair {i, j}
is worked out at turn i and again at turn j, and turn j writes last. Nothing in
between reads the cells (`0x2D0B30` reads its rows only for their size, the
`0x329230` call before each turn resets other fields), and turn j's value depends
on the borders, which turn i refreshed for i. So turn i >= 1 can stop at index i:
a mid hook at the store of the inner loop's count (`0x2D1188`) lowers r15 to i.
Turn 0 stays whole, since the inner loop starts at index 1. The hook on the entry
knows a call of the pass by its return address and its turn by the list's order;
other calls (a country's daily update after a border change, a new country) run
whole. It shares the module's switch and check: `"verify"` runs each pass so,
then the game's function once more for every country in order, and compares both
rows of every country; the game's rows stay. `"on"` does that for every 16th pass
and runs later passes whole after a difference. `border_pairs.tsv` has the
counters. `test_border_pairs` checks the order rule on a model of the pass with
stale borders, repeated tags and countries that do not count.

**Border distance scan** (`border_distance_scan`, a prototype under this module,
off by default, on in the Default and M&T 3.0 profiles). Every call of `0x2D0B30`, the daily ones after a border change
too, walks for each other country every pair (p, q) of its own province list (its
border list, its extra list and its flagged subjects' provinces, built before the
loop) and the other's: per pair a probe of q's neighbour set (template `+0x180`)
for p, the overseas test `0x9FABE0` of q from the other's capital and of p from
its own, and the map distance `0x88A1A0` (a square root) unless the pair is
neighbours or the same id. The value of a pair is distance / 1000; the first cell
is the least over pairs where neither province is overseas, the second the least
over all pairs, each from 64000. The overseas tests read only the province, the
capital and the map, so the scan runs them once per province; a probe finds only
keys of the set, so only the ids of q's set that are in the own list can be
neighbours (the scan confirms each with the game's probe, and leaves a full set
whose probe would not end to the game); and the conversion of the quick distance
(`0x88A230`, kind 0: `int(float(sqrt(q)) * 1000 + 0.5)`) never falls as q grows,
so the least value is the conversion of the least quick distance, one call per
cell. The same mid hook at `0x2D1188` works out the cells of [1, r15) (after
`border_distance_pairs` lowered it), writes them through `0x2D2120` in the loop's
order and sets r15 to 1. A province id out of range or not its province's own id,
another distance kind, a repeated tag or a probe that would not end leaves the
call to the game. `"verify"` works the cells out for every call, lets the game's
loop run and compares the four cells per country it wrote; `"on"` does that for
every 64th call and leaves every later call to the game after a difference.
`border_scan.tsv` has the counters. Nearly all its work is in the all-country passes
of a load and of a multiplayer resync; its few calls a day are under 0.1 % of a
year. The profiles took it on the load series of [measurements](measurements.md)
(the pass faster, the whole load not slower on the base game, Anbennar, Ante Bellum
and Meiou and Taxes 3.0) and a multiplayer game under `-hardoos`: a guest with the
scan against a host without it stayed in sync for three months. `test_border_scan` compares the scan with the
loop written out as decompiled on random maps: wrapped x, neighbour sets with holes
and none, duplicate and shared ids, overseas provinces on both sides, empty lists.

### modifier_merge (simulation)

On by default. `0x8EA420` adds the (id, value) entries of one modifier list
to another: into a dense list (static ids `0..0x285` at their own index) a
static id goes in place; every other id is looked up by a linear scan of the
whole destination and appended when missing, doubling the capacity; at the end
the source is recorded in the destination's vector at `+0x38`. The monthly
unit update adds each country's dense list (about 700 entries) to every unit's
sparse list, about 44,000 compared entries a call, 4,850 calls a month.

`0x8EA730`, its twin, subtracts one list from another with the same loop: the
value read from the source is negated (a 32-bit negation, so `INT_MIN` stays
`INT_MIN`) before it is added in place or appended. Its direct callers are the
AI's great-project choice (`0x11D140`) and a building tooltip (`0x9F0140`).

The module hooks both, `0x8EA730` only in `"verify"`: in the saves measured it
was called 24 times, each with an empty source, so `"on"` leaves it to the game
until a save proves it. A call whose scans would compare at least 4,096 entries
(counting the entries appended during the call) merges with an index of the
destination's ids (a stamped array per thread); every other call, and a large
one the index does not cover (ids outside `0..65535`, a dense list with a
dynamic id in a static slot), runs `MergeScan`: the game's loop with its
first-match scan eight entries per SSE2 step, started at slot `0x286` of a
dense destination whose static slots hold no dynamic id (checked once, and only
for a call that scans more than once). Both then record the source the way the
game does. The result is the same entries in the same order with the same
values, count and capacity; the buffer grows at the same points with the game's
operator new and the list's own release call. A null list, a null source
buffer, a negative source id (into a dense list the game writes before the
buffer), a dense destination whose buffer is shorter than the static slots and
the source being the destination go to the game's function. A null list is the
caller's fault and faults in the game's function too, so the crash report names
the game's code, not Bellows. `modifier_merge_core.hpp` has the game's loop
written out (`MergeReference`, with `kSub` for the subtraction); the test
compares it with `MergeFast` on 4,000 random merges of every shape, with
`MergeScan` on 20,000 small ones (adding and subtracting), and the subtracting
`MergeFast` and `MergeDense` on 3,000 more. `"verify"` runs the game's function
and compares a copy merged by the module; `"on"` does that for every 1,024th
call of a thread and goes back to the game's functions for good after a
mismatch.

Until this change the hook left every call under 4,096 compared entries to the
game: in the lab's counters that was 99% of the calls (about 16.7 million of
16.8 million in a 60-day M&T series, 4.4 of 4.5 million on the base game),
each of which paid the hook's own pass over the source and two shared counter
increments before the game's loop ran. The per-call counters are now per thread
and flushed every 4,096 calls. Counters, the time of the index path and a
sampled time of the small path (every 1,024th call of a thread, against the
game's time on the checked calls): `modifier_merge.tsv` every 5 s.

Lab (normal Process Lasso rule; lab `docs/simulation-profile.md`, "Tick
miesięczny"): Russia 1719 to 1730, 822,919 merges compared in `"verify"`, 0
mismatches, 8.26 s in the game's function; in `"on"` 815,897 merges took
0.89 s (10.1 µs a call against 1.08 µs), about 0.68 s a game year of ~23 s.
The 1821 autosave in observe mode, 300 s: 697,631 compared, 0 mismatches,
7.44 s against 0.78 s.

SIMULATION (lab, ABBA x3 per series, the same build in both arms, defaults
against defaults plus `modifier_merge`): the year 1720 took 19.45 s instead of
20.64 s (medians, 5 and 6 valid runs, -5.7%, permutation p = 0.02); the year
from 1 March 1821 took 26.25 s instead of 30.17 s (6 and 6, -13%, p = 0.40, the
late-game years vary by ±3 s between runs, so not conclusive). The module gives
the game's own lists and checks itself against the game's merge in the running
game, so it is on by default.

**Value lookup (prototype, draft).** The same switch and check also cover `0x8E6BD0`, which reads one value
from a list: a dense list answers an id up to `0x286` by index; every other list (and a dense one for a
higher id) is scanned in order for the first entry with the id, 0 when none has it, one compare and branch
per entry; the value then goes through the id's value object in the definitions table, when there is one,
or is written out. It has some 460 direct callers. `modifier_lookup_core.hpp` scans eight entries per step
with SSE2 and walks a step with a hit in order, so the first entry still wins, and reads exactly the
`count` entries; the value object is called as the game calls it. It shares the module's switch rather
than taking one of Anvil's 32 module slots. `"verify"` runs the game's function on every call without a
value object and compares; `"on"` does that for every 1,024th such call of a thread and goes back to the
game's function for good after a difference. Per-call counters are per thread (the function runs millions
of times a day on every simulation thread); `modifier_lookup.tsv` has them, with the scanned lengths in
`"verify"`.

It is off by default (`modifier_value_scan`, under the modifier merge module) until an in-game `"verify"`
run has shown it gives the game's values.

Lab, offline: the game's function under a CPU emulator on 6,054 generated lists (edge cases, random
lists of 0 to 700 entries, fuzz with duplicate ids, negative counts and any dense byte), 0 differences;
`test_modifier_lookup` runs that corpus (`BELLOWS_MODIFIER_VALUE_CORPUS`) and, in CI, 300,000 random lists
against the game's loop written out. A lab-only harness (not in this repository) ran the game's own bytes
natively on 200,000 random lists, 0 differences: the game spends 6 instructions per scanned entry, an
absent id in a list of 256 entries took 125 ns in the game's code and 39 ns with the scan (an E-core, warm
cache), lists up to 4 entries the same. What the game's lists hold, and so the gain in a year, is what the
in-game `"verify"` run measures.

**Dense into dense (prototype, draft).** A country's full modifier calculation (`0x327DC0`, through its pass
`0x93D130` and the contributor at `0x932EA0`) adds every owned province's whole modifier list to the
country's at `0x932F35`: both lists are dense, so each call walks the source's 0x286 static slots (each
holding its own id or the placeholder `0x286`) with a compare and a branch per slot, plus any dynamic ids
after them. In the lab's sampled profiles of the base game this call site was about 40% of the time in
`0x327DC0`, and the module's own scan-work count added another pass over the source to each of these
calls. With `modifier_merge_dense` on, the hook sends every call with a dense source of at least 0x286
entries, no negative id and a dense destination whose buffer holds the static slots to
`MergeDense` (`modifier_merge_core.hpp`): eight source entries per SSE2 step when each of their ids is its
own slot or the placeholder (in-place adds and id writes, as the game does them), and the game's loop body,
in order, for any other entry. A scan for a dynamic id is the game's first-match scan, eight entries per
step, and starts at slot 0x286 once the destination has at least 0x286 entries and no dynamic id in a
static slot (from then on in-place writes store static ids and appends land past 0x286). Same entries,
order, values, count, capacity and growth sequence; the test compares it with `MergeReference` on 6,000
random dense merges (placeholders, stray ids in static slots, dynamic tails, short destinations, full
buffers, wrapping values). It shares the module's switch, check and counters (`dense*` columns of
`modifier_merge.tsv`).

Lab, offline: 400 province-like sources into one country-like list, warm cache, `MergeReference` against
`MergeDense`: 2.0–2.7x faster when 95% of the slots are placeholders and 0–4 ids are dynamic, 4.9–6.4x with
30–70% of the slots set or 20 dynamic ids. It is off by default until an in-game `"verify"` run and a timing series.

### army_search_memo (simulation)

`0xD45250` asks `0xD40AE0(army, 0xE0, 0)` for every move it checks, and `0x1A6800` asks `0xD40790(army, 0xFB)` for every
province it prices. Both build a modifier list from the army's regiments each time, and neither answer depends
on the move. The module keeps each answer for one scope on one thread: an AI army search (`0x1022B0`), a path search
(`0x96C520`) or the listing of a unit's moves from a province (`0x195750`, on the main thread in the daily update). A scope
entered inside another starts empty. Outside a scope every call goes to the game. `"verify"` runs the game's function for
every call and compares; `"on"` does that for every 1024th answer and goes back to the game for good after a mismatch.

### province_modifier_view (simulation)

On by default since 1.4. `0x2FFC60` (country, out, province, culture) copies the
province's modifier list (`+0x998`) into a sparse list: every entry in order
except the placeholders with id `0x286`, growing the buffer from 8 entries by
doubling, plus the list's vector of sources with its reference counts. It then
calls `0x3003B0`, which takes the country's modifiers and, through `0x300720`,
reads one value from the copy: the first entry with id `0x266` or `0x267`
(which one depends on the culture), or nothing when the country accepts the
culture. `0x300720` hands the copy on only to the value object of that modifier
(registry `+0xE680` / `+0xE6E0`) when one is set. The daily knowledge refresh
of a country (`0x93FE30` > `0x93FB80`, `country_knowledge.cpp`) calls
`0x2FFC60` for every province the country owns; AI code calls it as well.

Filtering out id `0x286` keeps the order, so for any other id the first entry
of the copy is the first entry of the province's own list. The hook calls the
game's `0x3003B0` itself with a sparse view of the province's entries (dense
flag 0, the province's entry pointer and count, the rest zero) instead of the
copy, while both value objects are unset; with either set, and for calls
without a province, the game's function runs. Nothing the game keeps changes:
the copy only lived for the call. `province_modifier_view_core.hpp` has the
copy and the read written out; the test compares the value read from the copy
and from the view on 4,000 random lists of both shapes. `"verify"` runs the
game's function and compares the value read through the view; `"on"` does that
for every 1,024th call and goes back to the game's function for good after a
mismatch. Counters and the time of both paths: `province_modifier_view.tsv`
every 5 s.

Lab (lab `docs/simulation-profile.md`, the section on `CCountry::RefreshKnowledge`): `0x93FE30` is about
9% of the tick without frames in 1720 and 1821; in the samples of the 1821
autosave `0x2FFC60` is 2.2% of the main thread (0.7% in 1720), mostly its copy
loop and the allocations.

Lab, game sessions (normal Process Lasso rule, 300 s each, lab
`results/province-modifier-view-verify.csv`): 12,168,481 values compared with
the game's function, 0 mismatches; the value objects of `0x266` and `0x267`
were unset in every call. The game's function took 0.83 µs a call on the 1719
save and 0.80 µs on the 1821 autosave, the view 0.11 µs and 0.07 µs. With about
0.59 million calls a game year in 1720 and 1.37 million in 1821 that is about
0.4 s and 1.0 s less a game year (by the module's clocks, over all threads;
some calls may run on the AI pool's threads). The SIMULATION series of 7 November
2026 measured it only together with `port_table`, `army_search_memo` and
`pops_pacing` ([measurements](measurements.md#a-year-at-speed-5)).

Without the copy the hot path allocates less, which changes the heap layout the way
mimalloc and `range_witness` do, and AI ties broken by address (#79, section 4) can
then go another way in single player, every answer still being correct. A
determinism pair on 0.18.0 with `-randomlog`, with and without the module (two runs
each, without the lab's tie-break plugin), had the same random draws and commands on
all 67 days it compared. That save shows no address tie in that window, and later series
found the AI's order differing between runs of one setup anyway ([measurements](measurements.md#ai-ties-and-multiplayer)), so the pair says less about this than was asked of it when the condition
was written here.

### army_search_memo (simulation)

On by default since 1.4. The AI searches the province graph once a day for every army
(`0x1022B0`, called only from `0xEAB50` in `ai_army.cpp`; the lab's
`army_search_profile` session counted one search per AI army a day, about half
of the AI's time). For each move it considers, the scoring functor's method
`0x96F860` ends in `0xD45250`, which checks whether a fort's zone of control
blocks the move. Its first step is `0xD40AE0(army, 0xE0, 0)`: whether modifier
`0xE0` applies to the army. That looks at the leader's modifiers, a second
modifier list of the army, a modifier list `0xD4C6E0` builds for the call from
the army's regiments (`0xD4CA70`: a loop over the regiments, a merge and a
scale into a temporary list that is freed again), the country's cached
modifiers (`0x93D750`, `kraj+0x28C0`) and, through a callback, each
sub-unit. None of it depends on the move; all of it is the same army's state.

The module redirects the call of `0x1022B0` (`0xEBB5F`) to mark a search on the
current thread and the call of `0xD40AE0` in `0xD45250` (`0xD45291`). Inside a
search the first call runs the game's function and later calls for the same
army get its answer; a search entered inside another one gets its own memo, and
calls outside a search (`0xD45250` has two more callers) always run the game's
function. Why the answer cannot change during a search: the search runs in the
AI's daily task (`0x77D8A0`, in parallel on the pool threads, where the game
also forbids random draws), which reads game state and hands its decisions on
as commands; `0xD40AE0` and the functions it calls only read (the country
getter writes a log line if the modifiers are being recalculated, and returns
the same empty list then). That is a statement about the code, so `"verify"`
runs the game's function for every call and compares it with the memo, and
`"on"` does that for every 1,024th answer and goes back to the game's function
for good after a mismatch. `army_search_memo_core.hpp` holds the memo; its test
covers the scope (outside a search, another army, nested searches). Counters,
calls of the game's function and their time: `army_search_memo.tsv` every 5 s.

Lab, statically and from samples (lab `docs/simulation-profile.md`, "AI army
search: the zone-of-control flag"): the path `0x96F860 > 0xD45250 > 0xD40AE0`
held 22.9% of the samples inside the search in the lab's 1720 sampler session,
and the search about half of the AI's daily work.

Lab, game sessions (normal Process Lasso rule, 300 s at speed 5 each, the 1719
save and the 1821 autosave in observe mode): 183.3 million answers of the memo
compared with the game's function (`verify` and the samples of `"on"`), 0
mismatches. A search makes 375 (1720) to 670 (1821) calls, of which the memo
answered 99.6% and 99.8% in `"on"`; one call of the game's function took about
0.2 µs (with two clock reads). That is about 2.2 s of thread time per game year,
roughly 6–7% of the AI's work; the year itself (bounded by the slowest country's
AI) is not measured yet, so the module stays off until a SIMULATION series.
`0xD45250` also gets 42–104 million calls per session from outside the search
(`0xD4A9E0`, `0xD4B270`), which the module leaves alone.

**Naval-base distance loop (prototype, draft).** `army_search_memo`'s switch also
hooks a loop of `0x2E3E10`, the AI's rating of naval bases (caller `0xD1AA0`).
For a candidate province P it walks the country's provinces Q and adds 100 when
Q is P and otherwise `100 - d` when `d < 100`, where `d2 = 0x88A390(pixel P,
pixel Q)` and `d = cvttss2si(float(sqrt(double(d2))) * 1000.0f + 0.5f) / 1000`.
For a flat map (type byte `+0x31` = 0) `0x88A390` is `dy^2 + dx^2` of the int16
differences of the two pixels (dword `+0x7C` of the province record, map
`+0x6C0`, stride `0x230`), `dx` the short way round past half the width
(`+0x28`). `naval_bases_core.hpp` writes the loop out with integers: the float
steps give `d = isqrt(d2)` for `d2 < 10000` and are monotone, so the score is a
table of 10,000 bytes below that and nothing above it. A mid hook at `0x2E4309`
computes the loop and jumps past it, leaving r14, rdi, rsi, rbx, the three stack
slots the loop writes and MXCSR's precision flag as the loop would (the other
registers it changes are written again before they are read). It leaves the
loop to the game for another map type, other constants in xmm6/xmm7/xmm8, an
MXCSR other than round-to-nearest with every exception masked, an id whose
int16 is negative, and a `d2` below 0 (int32 overflow). The lab checked the
game's float tail for every `d2` below 2^20 and the whole loop on 30,000
generated cases under its CPU emulator, 0 differences; `test_naval_bases` runs
the tail natively and, with `BELLOWS_NAVAL_BASES_CORPUS`, the lab's cases. The
loop's bytes and the flat path of `0x88A390` are pinned in all three builds.
`"verify"` lets the game run every loop and compares r14 and the stack slots at
its end (a second mid hook, `0x2E43DE`); `"on"` does that for every 1024th loop
of a thread and goes back to the game's loop for good after a difference.
`naval_bases.tsv` has the counters and, in `"verify"`, the time of the game's
loops and of the integers. Lab samples: the loop is ~0.9% of the main thread in
the base game (55 of 6,234), none on Anbennar. It shares the switch rather than
adding a module because of Anvil's limit of 32 modules (before Anvil 1.28).

**Travel-time estimate (prototype, draft).** `army_search_memo`'s switch also
replaces `0x96C400`, the path search's estimate between two provinces (called by
the search `0x96C520` for every node it opens, and by the AI's invasion-army
search `0x14E3D0`). The game takes `d = dy^2 + dx^2` of the int16 differences of
the two pixels (dword `+0x7C` of the province's record `+0x28`), `dx` the short
way round past half the map width (`+0x28` of the map), then Newton's integer
square root of `d` from `d / 2` with one `idiv` per step, then `r * 1000 * 1000 /
3000` through two magic-number divisions. `rough_travel_core.hpp` takes the root
with one double `sqrt` (for `d < 2^31` its truncation is `floor(sqrt(d))`, where
Newton's loop stops) and the tail as `int32(r * 1000) / 3`. The hook puts
MXCSR's precision flag back when the `sqrt` set it, since the game's integers
leave MXCSR alone, and leaves the call to the game with the precision exception
unmasked. The lab ran the game's Newton loop for every `d` below 2^20 and around
every square up to 2^31 (1,193,889 values) and the whole function on 50,000
generated pixel pairs and widths under its CPU emulator, 0 differences;
`test_rough_travel` checks the root and the tail against the game's steps written
out and, with `BELLOWS_ROUGH_TRAVEL_CORPUS`, the lab's cases. The function's 275
bytes are pinned per build (its load of the map global is the value the hook
reads). `"verify"` runs the game's function on every call and compares; `"on"`
does that for every 1024th call of a thread and goes back to the game's function
for good after a difference. `rough_travel.tsv` has the counters and the time of
the compared calls in both. Lab samples: the function is ~0.45% of the main
thread in the base game (28 of 6,234, 19 of them on the `idiv`), none on
Anbennar.

**Route walk of the fort test (prototype, off by default).** The setting
`army_route_walk` (on in the M&T 3.0 profile) lets `army_search_memo`'s switch also
replace a block of `0xD45250` (`0xD4533A..0xD45482`), the part that runs when
its fourth argument is set. The block copies the army's route (a list of
province ids at `army+0x100`) into a new list with `0x1BEBA0`, a node per id on
the heap; puts the army's locked location (`army+0xE8`, its id at `+0x20`) in
front of the copy when the army's virtual `+0x118` says so and the copy does not
already start with it; walks the copy from its last node to its first; and frees
every node. From the army's `+0xF0` and `+0xF8` the walk keeps in r13 the first
province other than the move's source, and in r12 the first land province
(template `+0x28`, flag byte `+0x228` bit 3) for which `0xA275D0(province,
country)` is null, where it stops. The copy is only read, so walking the route
itself (by its next links, the links `0x1BEBA0` copies from) backwards and
visiting the locked location last visits the same ids in the same order, with
the same calls of the virtual and of `0xA275D0` and the same arguments, without
the heap. A mid hook at `0xD4533A` does that (`route_walk_core.hpp`) and leaves
r12, r13, r15, rbx and the copy's stack slots as the block leaves them before it
jumps to `0xD45482` (rsi and the other volatile registers are written again
before they are read). A route of more than 512 ids is the game's block.
`test_route_walk` runs the block written out step by step (copy, front, walk
from the tail by the previous links, free) and the hook's walk on 200,000
random routes, land flags, fort answers, sources and locked locations, and
compares the two results, whether the province table was stored and the
sequence of calls. The block (328 bytes), `0x1BEBA0` and `0xA275D0` are pinned
in all three builds. `"verify"` walks, lets the game run the block and compares
r12 and r13 at `0xD45482` (a second mid hook; the walk's calls only read, so
running them twice changes nothing); `"on"` does that for every 1024th walk of a
thread and goes back to the game's block for good after a difference.
`route_walk.tsv` has the counters.

On the base game (Russia 1719, 94 days from 17 March, the AI stage in parallel)
`"verify"` found 0 differences in 3.19 M walks, and a fixed-seed pair had the
same draw count. The days per second, main against main plus the walk, gave an
inconclusive interval of −2.91..+2.18 % (bellows#382): the copy it saves is a few
heap nodes per call, below the spread of the whole tick. So a lab build timed
the walk itself (December 2026): on the Russia save, 184 days, 4 games, a coin
per walk gave it to the game's block or to the hook, and only that side was
timed with the processor's clock. The hook took 0.351 of the block's time
(0.344..0.359), a saving of about 0.4 % of the AI threads' time. `"verify"`
then found 0 differences on Anbennar 1444 (816,262 walks), Ante Bellum 1444
(784,030) and Meiou and Taxes 3.0 1360 (1,457,593).

It is on in the M&T 3.0 profile since 13 December 2026: there the whole tick,
with the profile's own modules against the same plus the walk, separate
processes, threaded AI, 14 / 14 games of 1360-1362, went from 7.185 to 7.317
days per second, at most 0.50 % faster (the interval below 0). Default leaves
it off: on Ante Bellum 1444, 16 / 16 games of 1444-1447, its interval reached
3.92 % slower (16.149 against 16.275 days per second), so a tick at most 2 %
slower was not shown.

### conquer_scan (simulation, prototype)

Off by default, for 2.2.0; not measured under SIMULATION conditions yet.

The AI's conquest list (`0x187AD0`) fills a buffer of (province index, value)
pairs in a parallel loop (`0x191F30`) on the pool: the item (`0x194400`) calls
the province's conquest value (`0x187C00`) for every province of the map and appends the
pair with an atomic counter when the value is above 0. The function then sorts the
buffer by index (the indices are unique, so the order of the pool does not matter) and
adds the entries in that order. The lab's samples of a year at speed 5 put up to about
4.5 s a game year on Anbennar into this loop. For a province whose template is not land
(`+0x28`, then `+0x228` bit 3) the value function returns 0 before it reads anything that
changes during a game, so the module builds the list of land provinces once per province
array. The value function's next tests also return 0 before it writes anything, and the
module makes them itself for each call, on the calling thread, before it hands out any
item (the conquer_value note in `plugin/symbols.toml` covers the 368 bytes they are in):

- a province without a controller area (`+0x338` null);
- a province of the strategy's own country (the tag index of the owner, `+0x468` bits
  32–47, is the strategy's, `+0x1C` bits 32–47);
- a province hidden from the strategy (bit 4 of `+0x959`), for a valid tag of a type other
  than 7, whose discovery bitset (32-bit words at `[+0x5E0]`) lacks the tag index.

The whole list stays empty, without a loop, for a strategy whose country is a free city
(`0x40A790`) and that is not militarist (`0x99E40`), when the game state's per-tag array
(`+0x1D48`…`+0x1D50`) is not empty and 0 for the strategy's tag: then every province that
passes the tests above returns 0 at the free-city test. With that array empty or not 0 for
the tag, a DLC test before it can give some provinces 200, and the module runs the loop.
The militarist test only reads; the free-city test's only write is the game's empty government,
which it creates once, for the first country without a government it is asked about, as the
game's own items would. It runs the game's item for the
provinces left, one of two ways:

- **serial:** a loop on the calling thread, in index order, with a software prefetch of
  the next provinces' first checks (the controller area `+0x338`, the owner `+0x468`, the
  template). The game's parallel loop hands the items to its worker pool and the calling
  thread takes items too while it waits, so a loop in index order on the calling thread
  is one of the schedules the game's own pool can produce; each item writes only its own
  result. The loop runs inside a scope that does what the parallel loop does around its
  items (`serial_loop.cpp`): it sets the global "in a parallel loop" byte and, when the
  thread's random log is on, its collecting bit, and collects the log afterwards as the
  game does.
- **pool:** the game's own parallel loop on an array of the provinces left. The
  function reads only the array's begin and end, and the item writes the position in the
  array it was given, which the module maps back to the province index afterwards; the
  mapping keeps the order, so the game's sort gives the same list.

The serial loop wins where the items are cheap and handing them out costs more than they
do (Anbennar's many small countries); the pool wins where the items are dear (the base
game, whose few big countries rebuild the list). The module keeps a moving average of
each way's time per call, takes the cheaper and tries the other every 16th call
(`WayChooser`). It redirects the conquest list's call of the parallel loop
(`0x187B84`). Its check runs the game's loop into the game's buffer and both ways into
scratch buffers, in turn which runs first, compares the sorted lists, checks that every
province left out of the land list is still not land (the per-call tests and the empty
list are checked by the comparison itself: a province they left out with a value above 0
would be in the game's list only), and keeps each loop's time by whether it ran first
(a later loop finds the memory in the cache). In `"on"` it does that for every 256th
call and goes back to the game's loop for good after a mismatch. `conquer_scan.tsv`
every 5 s; its `prefiltered` column counts the land provinces the per-call tests left out
of the unchecked calls, and `empty_lists` the unchecked calls answered without a loop;
`checked_prefiltered` and `checked_empty_lists` count the same in the checked calls.
`serial_loop_core.hpp` holds what does not touch the game; its test is
`tests/test_serial_loop.cpp`.

Lab, game sessions with the check on (22.11.2026, one marked run each, normal Process Lasso rule, observe mode:
the 1719 save to 18.6.1719, an Anbennar save from 11.11.1444 to 2.3.1445 and the 1821 save to 2.4.1821). The times
are the module's clocks of the loop that ran first in a checked call, per call:

| | Calls | Differences (serial, pool) | Game's pool | Serial | Pool on land |
| --- | --- | --- | --- | --- | --- |
| 1719 | 30 | 0, 0 | 712 µs | 1,142 µs | 593 µs |
| Anbennar | 2,956 | 0, 0 | 521 µs | 256 µs | 471 µs |
| 1821 | 60 | 0, 0 | 716 µs | 1,597 µs | 740 µs |

Both ways give the game's answers in every call compared. On Anbennar, which rebuilds the lists about 90 times as
often as the base game, the serial loop takes about half the game's time (about 2.6 s a game year by these
clocks); on the base game the pool way is about as fast as the game's pool (−17% and +3%, with 10 and 20 calls per
cell), and the base game rebuilds the list about 100–250 times a year.

In `"on"` without the check (the same saves and dates, Diagnostics off) the module took the pool for 27 of the
1719 save's 29 calls (592 µs a call on average) and the serial loop for 2,777 of Anbennar's 2,963 (228 µs a call,
against 457 µs for the 175 calls of the pool's exploration); the 11 calls it checked on Anbennar had 0
differences.

A longer `"on"` session on Anbennar (the same build and save, 11.11.1444 to 2.3.1447, 840 days) rebuilt the list
12,293 times, about 5,300 a year instead of the first months' 9,800: 11,101 serial calls (276 µs on average) and
1,192 on the pool (494 µs), 297 µs a call in all, and 48 checked calls with 0 differences, whose game loop took
493 µs when it ran first or later. By these clocks the module saves about 1 s a game year over that span, and
2.6 s a year's rate only in the first months.

Lab, the per-call tests and the empty list (29.11.2026, Steam 1.37.5, normal Process Lasso rule, not SIMULATION
conditions; the lab's native drive at speed 5, no input in the measured span). With every call checked: 0
differences in 6,086 lists on Anbennar (11.11.1444 to 11.1.1446), 2,086 on Ante Bellum (11.11.1444 to 11.11.1445)
and 135 on the base game (17.3.1719 to 17.3.1720); again on 30.11 with the tests counted in the checked calls
(they left out 81–93% of the land candidates on the mod sets and 25% on the base game): 0 differences in 1,843
lists on M&T (1.1.1360 to 1.1.1361), 6,067 on Anbennar, 2,055 on Ante Bellum and 130 on the base game. Interleaved against the module without them (before, after,
after, before, before, after; one game year each, 3 runs an arm, 2 for the base game's "after"), medians:

| | Loop a list, before → after | Loop a game year | Land candidates left out | Empty lists a year | Days/s before (range) | Days/s after (range) |
| --- | --- | --- | --- | --- | --- | --- |
| Anbennar | 291 → 181 µs | 1.51 → 0.96 s | 92% | 67–76 | 6.52 (5.62–7.39) | 7.02 (6.97–7.54) |
| Ante Bellum | 281 → 222 µs | 0.58 → 0.46 s | 84% | 28–37 | 12.67 (11.88–13.49) | 11.42 (10.15–13.25) |
| Base game | 724 → 736 µs | 0.10 → 0.09 s | 25% | 4 | 3.88 (3.48–4.47) | 3.98 (3.95–4.01) |
| M&T (30.11) | 409 → 266 µs | 0.63 → 0.27 s | 80% | 33–44 | 5.25 (5.22–5.54) | 5.48 (5.43–5.67) |

By the module's clocks the tests save about 0.55 s a game year on Anbennar, 0.37 s on M&T and 0.13 s on Ante Bellum; the base
game's few lists go deep and keep their time. The days/s ranges overlap or touch on every set: the game reseeds its AI at
load, so runs of one arm play different years (their list counts differ by up to 15%), and the spread between them
is ten or more times the saving. With most candidates left out, the chooser moved from the serial loop (before:
4,870 of Anbennar's 5,175 lists) to the pool on the short array (after: 5,493 of 5,836). Not measured: SIMULATION
conditions.

The same one-thread loop for the opinion row of the country's opinion cache update (`0x38B1F0`, item `0x432E70`) was
tried in the same sessions and dropped: the same values (9,771 rows, 0 differences), faster on the base game
(63 µs a row against 110 µs) but slower on Anbennar (329 µs against 195 µs, about 4 s more a year), whose opinion
items cost more than handing them to the pool.

### diplo_scan (simulation, prototype)

The daily diplomacy-change check of a country (`0x2EE070`) runs for every living country every day in the
serial country update. It reads the change bit (bit 2 of the flags byte `+0x46`) of each 72-byte relation row of
the country, one row per tag, and clears the set ones while the game state has no save
loader (`+0x74C8`); with a loader it refreshes the trade routes instead. On Anbennar (about 1,900 tags) that is
about 134 KB a country and 125 MB a day, read to find almost nothing.

Writers of the bit, from a scan of every instruction of `eu4.exe` that touches a byte at `+0x46` and of the
functions that own the hits (22.11.2026):

- set: an inlined "set changed" (`if (no loader) row.flags |= 4; countries[row.owner]+0x2884 = 1`) in 26
  setters of a relation row (alliance, royal marriage, …, `0xA6FE20`), 8 of a country's diplomacy (war,
  dependency, opinion added and removed, casus belli, …), the change of a country's ruler and the end of old
  royal marriages; the move of relations from another country copies the flags of another row and then, on its
  only path to its only return, does the same "set changed";
- from a file: the reader of a relation in a load, which builds new countries;
- cleared: the scan itself, the clear of a row, a new row (the flags masked with `0x80`).

The other writes of the byte change other bits (the expiry check bit 3, the succession claim bit 0,
`0xA6FE20`'s second write bit 1), and no code outside these copies rows. The owner's byte `+0x2884` is read and
cleared only by the diplomacy view's update (`0xF01DC0`), for the country the view shows, and a new country
starts with it set (the country's constructor).

So, while no save is loading, a country whose `+0x2884` is 0 had no bit set since that byte was last cleared.
The module clears it only right after the game's scan of that country, which cleared every bit; it then holds
the byte and gives it back to the country right before the view's update reads it. The view's update clears the
byte too, without touching the rows, so the next scan of the country the view showed is the game's. The module
skips the scan of a country whose byte is 0 and that the view has not updated since its last scan, and runs the
game's otherwise. The view reads the value the game would have, and no row differs. `"verify"` counts the set bits of every skipped country and times the game's scan of it as well;
`"on"` counts them for every 256th skipped country and, after a set bit, gives back every held byte and leaves
every scan to the game. `diplo_scan.tsv` every 5 s; `diplo_scan_core.hpp` and its test hold what does not touch
the game.

Lab check (22.11.2026, Steam 1.37.5, observer sessions at speed 5 in a test profile, `"verify"`):

| Save | Scans | Skipped | Set bits in skipped | Game's scan of the skipped |
| --- | ---: | ---: | ---: | ---: |
| 1719 (base game) | 8,463 | 8,016 | 0 | 28 ms |
| Anbennar 1444 to 1445.3.1 | 103,192 | 63,306 | 0 | 279 ms |
| 1821 (base game) | 7,735 | 7,081 | 0 | 25 ms |

The skipped scans read their rows cold, as the game does, so their cost is the saving: about 0.9 s a game year on
Anbennar and 0.1 s on the base game, small beside `conquer_scan`. The view's hook did not run in these sessions
(no diplomacy view open), so nothing was given back. A first session with a country's diplomacy view open found
one country with 5 set bits and a clear byte, cleared by the view: the reason the view's country is scanned by
the game next. With that, a 1719 session with the view open on Poland for 61 days and on France for 60 more:
12,194 scans, 11,353 skipped and checked, 0 set bits, 136 view updates, 11 bytes given back.

### relation_month (simulation, prototype)

The monthly update of a country (`0x2F36C0`) runs in the serial country loop for every country once a month. A
living country first walks every country (loop 1, `0x2F3F20` to `0x2F40A5`) and calls, per target, either the
expirations of the row (`0xA6BEE0`, with "alive" = the target owns provinces or is of type 7) or, for a target that
tracks discovery and has not discovered it, the casus belli expirations (`0xA6BCF0`). Then it walks its own
relation rows (loop 2, `0x2F40B4` to `0x2F4217`; 72 bytes, one per tag: about 1,900 on Anbennar) and for each row
calls the truce update (`0xA675B0`), the spy network decay (`0xA67550`) and, while the count read at its start is
above 0, the expiry of the timed opinions in the list `0xA70000` returns. That is about 3.5 million targets and as
many rows a month on Anbennar. Around each callee the loops call small helpers: up to ten per target in loop 1
(iterator compare and dereference, the tag tests `0xCFFF0` and `0x985B0`, the row accessor `0xC9CC0`, the
discovery tests `0x985C0`, `0x985D0`, `0x985E0`, `0xC62E0`, the increment) and four row accessors, the list getter
and the size call `0x190C90` per row in loop 2.

What each callee writes, from its code (Steam and both GOG builds, compared instruction by instruction):

- truce update: with bit 0 of `+0x45` clear it writes only when the last war (`+0x34`) lies after the start date
  (game state `+0x1DD4`) and not after today (`+0x1DD0`), and today is not the unset date: then it may set the
  truce's end and its bit, the "changed" bit and the owner's `+0x2884`. With the bit set it may end the truce;
- spy decay: returns at once when bit 3 of `+0x46` is set (a network being built) or the network (`int16 +0x18`)
  is 0 or less;
- expirations with "alive" = 0: searches the diplomacy's 16-byte list of war reparations (`+0x98`, count
  `+0xA4`) for the target, makes two virtual calls on the first match's object if it has one, and returns
  (`0xA6F395`). With no match, or a match without an object, it writes nothing. With "alive" = 1 it does much more
  and is always called;
- casus belli expirations: return at once (`0xA6BED1`) when the lookup `0x28CAE0` finds no casus belli on the
  target: an FNV-1a hash of the target's index, its bucket in the map at diplomacy `+0x338`, a walk of the bucket,
  and the node's list count `+0x28` above 0.

The module replaces the first instructions of each loop (`replace_block` on `0x2F3F20` and `0x2F40B4`, once per
country and loop) with its own copy of the loop (`relation_month_core.hpp`) and resumes where the game's loop ends,
with the registers and frame slots the game's loop leaves. The copy makes every call of the game's loop in the
game's order, with the helpers inlined and each row fetched again before every call as the game does, and leaves
out only:

- the truce update when its tests above return, and the spy decay when its do;
- the casus belli expirations when the lookup would find no casus belli, answered from marks;
- the expirations with "alive" = 0 when the first reparations entry for the target has no object, from marks.

The marks are arrays by country index stamped with an epoch: one walk of the casus belli map's node list, or of
the reparations list, answers every target of the country at once, as the game's searches would (of equal keys the
lookup finds the last in list order, the search the first entry). They are forgotten at every entry and after
every call of the game the copy makes in loop 1, so no claim about what those calls write is needed: `0xA6BEE0`
makes virtual calls whose targets are not known statically, and any call may change either list. The timed-opinion
loop and its removals (`0xA6FFE0`) run as in the game. `symbols.toml` pins both loops whole, every helper the copy
inlines, the first tests of each callee and the returns they reach, per build with SHA-256.

`"verify"` makes every call the game makes, the left-out ones too, in the same place, and checks each left-out one:
the game must write nothing the module can see (the row's 72 bytes, both countries' `+0x2884`, the reparations list
and the casus belli map of the row's diplomacy), and the marks must give the game's own answers (`0x28CAE0` and the
reparations search). It also calls every helper the copy inlines and goes on with the helper's answer, counting each
difference. `"on"` checks every 256th left-out call of each kind the same way and, after a difference, makes every
call from then on and leaves both loops to the game from the next country. `relation_month.tsv` every 5 s.

**The relations' monthly progress.** Before those two loops the same update calls `0x28AB40` for every country, also
one that no longer exists. For each of its relation rows (72 bytes, one per tag) it goes through the row's
diplomacy (`+0`) to that diplomacy's lists of relations (`+0x38`, 24 bytes per tag), takes the list of the row's
target (`+0x10`) and calls slot `+0x70` of each relation in it. Nearly every list is empty. The module's hook of
`0x28AB40` reads the count of each list in order and a row only for a list that is not empty (`Progress`). What it
relies on, and what it reads:

| Field | Use |
| --- | --- |
| the rows `+0x18`, `+0x20` | how many there are, read once as in the game |
| the lists `+0x38`, their number `+0x44` | read again for every row, since a relation's call may change anything; fewer lists than rows leaves the call to the game |
| a list's count `+0x14` | 0: nothing to call, in the game as well |
| a row's diplomacy `+0` and target `+0x10` | not read for an empty list: row i is its diplomacy's and names country i |

The last line is the one assumption. Rows are made in one place (`0x28A670`, pinned whole), which writes the diplomacy
and the tag of country i into row i; the diplomacy's field has no writer after that and the target has no setter.
`"verify"` checks it for every row of every call, and `"on"` at every 256th call, where the game's function then runs; a
row out of place gives the loops back to the game for good. `relation_month.tsv` has the calls, the checks and the
time of `0x28AB40` (in `"verify"` the game's, with the module's pass over the lists next to it as `progress_scan`).
The unit test compares the calls and their order with the game's loop written out on 4,000 random diplomacies, with
lists that move or change during a call.

The lab's in-process switch (`lab_ab.cpp`) can turn the module off and on: the marks are forgotten at every entry, so
there is nothing to forget.

Offline, `tests/test_relation_month.cpp` reads a corpus made by running the game's own code under an emulator (the
lab's `relation_month_corpus.py`, outside this repository): the game's loop 1 and loop 2 on synthetic countries,
rows and timed-opinion lists, with stubs for the five callees that record each call and make writes of their own
(the removal of a timed opinion, fields the loop reads next, a moved row array); the copies must make the same
calls with the same arguments in the same order and leave the same registers and frame slots. Each rule is checked
against the real callee on synthetic input: the truce update and the spy decay must change no byte, the casus belli
lookup on synthetic maps with the game's bucket layout must give the marks' answers, and the expirations with
"alive" = 0 must make no virtual call. Without the corpus (CI) that part is skipped.

In the game (Steam 1.37.5, 30 November 2026): `"verify"` over 14 months each of Anbennar, Ante Bellum and the base
game found 0 differences in 326 million checked left-out calls, 0 helper differences and no mark fallback. In an
interleaved off/on series of 3 + 3 runs on Anbennar (one year at speed 5), the 1st of the month took a median of
640 ms with the module and 663 ms without it (−3.5 %, every on run below every off run). Over the year days/s did
not change measurably (6.753 against 6.744, within the runs' spread). Ante Bellum and the base game were not
measured for speed.

The trust update of a pair (`0x2F9C50`, called for every country of the container from the same monthly update)
was read for a no-op exit too and has none cheaper than itself: every test it makes reads the trust of the row of
this country in the other country's relations, a column walk through about 260 MB on Anbennar, which is where its
time goes. It is left as it is.

The first version of the module (bellows#277 before the copies) kept the game's loops and answered at four call
sites. It was exact (0 differences in about 157 million checked calls) but not faster: a left-out row still took
the jump to the module, the accessor, the list getter and the game's index store and size call, so it removed five
of a row's eight calls and added about as much, and the first loop's exits removed only the callee's call.

### month_loops (simulation, prototype)

Three loops of the monthly updates do nothing on most calls (`month_loops_core.hpp`):

- **n6** (`0x2F73C5`..`0x2F75C8` in the monthly country update `0x2F36C0`): for every element of the country
  vector `[rbp-0x10]`, the find `0x289A10` looks the element's tag up in the country's list at `+0x14F8` (items at
  `+0x98`, count at `+0xA4`). With a count of 0 it returns null and the body never runs: the loop only walks the
  vector with the leaf helpers `0xC9720`, `0xC3050`, `0xC9A20`, `0x9A010` and `0xC9A30`.
- **n7** (`0x2F60F1`..`0x2F614F` in the same function, the branch with `bl` = 0): for every element of the same
  vector the game calls `0x2C6F10([r13], tag)`, which scans the list at `+0x17A0` (count `+0x17AC`) of the country
  with the tag `[r13]` and adds a rate to the item it finds. With a count of 0 it returns at once.
- **post** (`0x75DD87`..`0x75DE0F` in the monthly game update `0x75D690`): for every pair of countries of two
  vectors (`r15+0x1CE8` and the game state's `+0x1CE8`), the second country's tag index picks an entry of the first
  country's table (`+0x1800`, 24 bytes each, count `+0x180C`), and every object the entry lists gets its byte
  `+0x25` set to its `+0x24`. That reads the second country's tag through two pointers for every pair.

A mid hook at the start of each loop answers it. n6 and n7, when the list is empty: the module writes what the
loop leaves (its iterators in their stack slots, `[rbp-0x70]` = null after a find, `rsi`, `rdi`, `rbx`, and `rax`,
`rcx`, `rdx`, `r8` to `r10` as the last helper call leaves them) and resumes after the loop. post: the module reads
the second vector's tag indices once and makes the same copies; a copy reads only `+0x24` and writes only `+0x25`,
so their order does not matter. It sets `rbx`, `rdi` and `r9` to `r11` as the loop leaves them and resumes after
it: `rax`, `rcx`, `rdx` and `r8` are dead there, since the next code calls methods that take only `this` before it
reads them. A negative item count, on which the game's loop would not end, leaves the call to the game.

`month_loops_check` (`"verify"`) lets the game run every loop the module would answer and compares at the loop's
end: for n6 and n7 every register and stack slot the module would write; for post the module's set of copied
objects against a copy of the game's loop as it is (`PostAsGame`), and against the game itself: before the game's
loop the module sets byte `+0x25` of each object of its set to something other than `+0x24`, and afterwards each
must hold `+0x24` again (an object the game did not copy gets its old byte back and counts as a mismatch); the
tag indices read once must not change while the loop runs. `"on"` checks every 256th n6 and n7 call it would answer
and every 12th post call the same way and, after a mismatch, leaves all three loops to the game.
`month_loops.tsv` every 5 s: calls, answered, checked, mismatches and the time in the module per loop.

Offline, `tests/test_month_loops.cpp` checks what the n6 and n7 walks leave on stand-ins with the game's layout,
and the post loop's copies (as a set, and as the bytes they leave) against `PostAsGame` on 200 random worlds with
negative tag indices, tables shorter and longer than the vector, shared objects and empty vectors.

### modifier_reset_once (simulation, prototype)

**What the game does.** `0x327DC0`, a country's modifier recalculation, resets the modifier object at
`country + 0x28C8`: the destructor `0x93AE10` (it frees the object's heap blocks) and the constructor `0x939EF0` (a
0x6DF8-byte object, an 0x287-entry value array and about a dozen more heap blocks, names through the localisation).
Then it runs the country's faction update `0x37B300` (only while no leading faction is set), the modifier function
`0x1ABA90` of each advisor that asks for it, and the emperor's princes modifier `0x7055A0`, and calls `0x93D130`
(its only caller, `0x328062`). `0x93D130` starts by resetting the same object again (`0x93D150`, `0x93D15B`) and then
adds every contribution. Calls that leave `0x327DC0` before `0x93D130` reset the object once.

**Why the second reset can go.** In the direct call graph of the three functions between the two resets nothing
addresses the object (no operand in `country + 0x28C0 … + 0x96C0`) or calls the object's own functions, with one
exception: when the leading faction changes, `0x37B300` calls `0x327DC0` for the same country, and that nested
recalculation resets and fills the object. Calls through vtables in between (trigger evaluations, the advisors'
and the static modifiers' slots) are not followed by that reading; the check covers them.

**Why the first reset can go for a dead country.** `0x327DC0` resets the object before it looks at the country, and
returns right after the reset for one without provinces (`+0x1344`) and for the special tags. Such a country's object
is therefore reset every month although nothing has touched it since the last time. At the first reset's destructor
(`0x327F8A`, a fourth redirect) the module asks whether the object already is what the constructor leaves, and
leaves both calls out when it is:

| What is read | Why |
| --- | --- |
| the state (`+0x0`) | 0 as built; `0x93D130` sets it, so nearly every living country ends here, after one read |
| the parent (`+0x6DF0`) | the constructor's argument, `[country + 0x28C0]` |
| the object's other own fields and all 109 sub-objects | compared, as the game reads them (flags, names, lists, entries, descriptive fields), with an object the constructor built on that thread (the pattern, kept) |
| the value array, 0x287 entries | the same, whole |

The comparison is `modifier_reset_in_place`'s, which names every field of the 0x6DF8 bytes. What it leaves out is heap
addresses, capacities, padding and the unused part of inline buffers, which the game does not read either. So a
contribution added to a dead country's object by anything, anywhere, makes the module run the game's reset. The
object keeps its heap blocks instead of new ones with the same contents.

**How.** Four call redirects. After the first reset's constructor (`0x327F96`) the thread remembers the object. At
the second reset's destructor (`0x93D150`) the mark is consumed: if it names this object, the destructor and the
following constructor (`0x93D15B`) are left out; otherwise (a nested recalculation used the mark, or none was set)
both run. The object then keeps the heap blocks of its first reset instead of new ones with the same contents.

**Check.** For a first reset it would leave out, `verify` builds a second object with the game's constructor there and
then, compares the two and runs the game's reset; `on` does the same for every 64th and, after a difference, runs the
game's reset for good. `verify` also times the module's comparisons (`compare_ms`, all first resets) and the game's
resets they would save (`fresh_reset_ms`). For the second:
at the first reset the module copies the object (all 0x6DF8 bytes, the value array's pointer included)
and its value array; at the second reset it compares both. `verify` copies and compares every time and always runs
the game's reset; `on` compares every 64th and runs the game's reset for good after a difference. The counters
(second resets, left out, run after another reset, comparisons, differences) go to `modifier_reset_once.tsv` every
5 s. Not compared: the contents of the small name blocks, which the object's own bytes point to.

**Size.** On the base game the second reset ran about 4,600 times a year (16 % of the recalculations), at about
25,000 instructions and two dozen heap calls each: well under 0.1 % of a year. It is in Bellows because the work
is redundant, not for its share; the redirects cost a few ns per recalculation. The first reset's share grows with the
dead countries: hundreds on a late save or a mod with many tags, once a month each.

The lab's in-process switch (`lab_ab.cpp`) can turn the module off and on, unless `modifier_reset_in_place` is on (it
redirects the same calls, and a switch would change their order): the mark is set again by every first reset, so
there is nothing to forget.

### modifier_reset_in_place (simulation, prototype)

**What the game does.** Each reset of the modifier object (above: `0x327F8A`/`0x327F96` in `0x327DC0`, and
`0x93D150`/`0x93D15B` in `0x93D130`) frees every heap block of the object with the destructor `0x93AE10` and
allocates them again with the constructor `0x939EF0`. On mods whose events add and remove country modifiers in
bulk every month, each of those changes runs a full recalculation, and in a profile of an M&T 3.0 monthly tick
the destructor and constructor took about a quarter of the time inside `0x327DC0`.

**Layout.** Apart from five fields of its own (a state word at `+0x0`, a list of pointers at `+0x6440`, a byte at
`+0x6458`, a 4-byte value at `+0x645C`, the parent at `+0x6DF0`), the object is 70 modifier sub-objects of 0xC0
bytes and 39 of 0x178 bytes (the same 0xC0 bytes followed by descriptive fields:
`src/modules/modifier_reset_in_place_core.hpp` lists them). The constructor leaves each sub-object empty with its
three flags clear, gives the 0x178-byte ones fixed names or none, and at the end sets the first flag of the
sub-object at `+0x8` (the value array) and empties it with `0x8E6190`. `0x8E6190`, the sub-object's own emptying
function, sets the entry count to 0, sizes the value array again to its 0x287 entries when the flag is set, and
empties the list of added modifiers and the list of owned sub-modifiers (destroying those), keeping every heap block.

**What a recalculation writes besides entries.** `0x8E6190` leaves names and descriptive fields as they are, and
the recalculation table that `0x93D130` runs (`0x1CCC340`, 120 entries) writes them: it copies static modifiers,
with their names, lists and strings, into 0x178-byte sub-objects with the static modifier's assignment `0x329EE0`
(`0x933C30` into `+0x4268`, `0x930410` into `+0xD70`, `0x92D9F0` into `+0x62C8`, `0x933D10` into `+0x43E0` and
`+0x4558`), and modifiers with their names into 0xC0-byte sub-objects with the modifier's assignment `0x8EA2D0`
(`+0x2488`, `+0x26C8`, `+0x2788`, `+0x2848` and the ones after it, `+0x6460`, ...). `0x8EA2D0` assigns the name, sets
the entry count to 0, assigns the owned list and, when the destination's first flag is set, copies the entries;
`0x329EE0` runs it (through `0x1E5130`) and then assigns the descriptive flag, the list at `+0xC8`, the string lists
at `+0xE0` and `+0xF8`, the strings at `+0x110`, `+0x130` and `+0x158` and the bytes at `+0x150`. Both reuse the
destination's heap blocks.

**How.** Four call redirects. At a reset's destructor call the thread remembers the object and leaves the call
out; at the constructor call that follows, for the same object, the module writes the own fields as the
constructor does (the list at `+0x6440` is empty already, below); clears each sub-object's flags (first, so an assignment copies no entries), assigns it back from
the pattern (`0x329EE0` for every 0x178-byte sub-object, `0x8EA2D0` for a 0xC0-byte one whose name differs from the
pattern's) and calls `0x8E6190` on it; and last marks and empties the value array, as the constructor ends. The
pattern is an object the game's constructor built on that thread at its first reset, kept for the process's life
(one per thread that resets). The check below compares the result with a built object.
An object whose list at `+0x6440` is not empty is left to the game's destructor and constructor. The list holds
the modifiers the country's subjects give it, and the destructor frees the list but leaks them. Hamweard hooks
`0x93AE10` and deletes them first, so leaving that call out would bring the leak back for a player with both
plugins; the counter file's `with_subjects` counts those resets (7 to 8 % of them on Meiou and Taxes 3.0).

**Profiles.** On in Default and `mt3` since 13 December 2026. It was on in `mt3` after the series of 6 December 2026,
and off from 10 December, when the series repeated with the resets above left to the game did not show that the
tick's work is not slower; on Anbennar the separate processes (about ±2 %) never resolved it either. The in-process
switch, which compares the module's days with the game's inside one game, resolves it on every save: the whole
recalculation `0x327DC0` faster on the base game 1719 (−22.7..−17.6 %), Anbennar 1700 (−10.2..−6.4 %), Ante Bellum
1710 (−19.2..−18.1 %) and M&T 1570 (−12.8..−11.6 %), 0 differences in the check, and the tick's work not slower on
the same four (8 games each, at most +0.14 / +0.09 / +0.19 / +0.64 %) and on the base game in separate processes
(24 games per arm, at most +0.42 %) ([measurements](measurements.md#simulation)).

`modifier_reset_once` redirects three of the same calls; its `[[modules]]` entry comes first in `plugin.toml`, and
Anvil chains the redirects of one call in that order (the earliest outermost), so its redirects are the outer ones:
when it leaves the second reset out, the calls never reach this module.

**Check.** After the reset in place the module builds a second object beside it with the game's constructor and
compares the two as the game reads them: each sub-object's vtable, token, flags, name, the length and contents of
its lists, its entries up to the count, and the descriptive fields; not heap addresses or capacities. `verify`
does that on every reset and then runs the game's destructor and constructor on the object, so the game goes on
with its own reset; `on` compares every 64th and runs the game's reset for good after a difference. The counters
(resets, in place, comparisons, differences, the first difference's sub-object and field) go to
`modifier_reset_in_place.tsv` every 5 s.

### reform_validate (simulation, prototype)

**What the game does.** `0x7B2940` takes out the government reforms a country no longer qualifies for. It runs
from the daily estate update (`0x37C730`) and after changes of culture, religion, capital, estates, tags and
reforms. For each reform of the country (but those with the byte at `+0x58` set) it calls `0x7A5880`, which builds
a country scope on its stack and evaluates the reform's `potential` block (the triggers at `+0x1B8`, count at
`+0x1C4`, each through slot `+0x30`) as an AND. When that answers true it calls `0x7A5AE0`, which builds the same
scope again, evaluates the same `potential` block, and then the `valid` block (`+0x230`, count `+0x23C`). A reform
that fails either is replaced (`0x7B0270`).

**Why the second `potential` evaluation can go.** Between the two evaluations nothing runs but `0x7B2940`'s
register moves (`0x7B29F0` to `0x7B29FA`) and `0x7A5AE0`'s prologue, which writes only its own frame; the scope it
builds holds the same values as `0x7A5880`'s (the same vtable, kind, country and empty lists). So the second
evaluation calls the same triggers in the same order with an identical scope on the state the first left, and
answers true again unless evaluating the block changed something the block reads. Triggers are read-only by
design (the same blocks run from the interface and from AI threads), but a mod's scripted trigger is not proven
to be; the check covers that. Leaving the evaluation out does change whatever it would itself write: a block that
writes an error.log line per evaluation writes it once instead of twice.

**How.** Two mid hooks. At `0x7B29F4` (the first evaluation answered true, the call of `0x7A5AE0` follows) the
thread marks the reform in `r12`. At `0x7A5B8E`, where `0x7A5AE0`'s scope is built and its `potential` walk starts,
a mark for this reform is consumed and the game resumes at `0x7A5BCE`, the `valid` walk. Every other caller of
`0x7A5AE0` (commands, the reform view, the war declaration) finds no mark and runs the game's code; so does a
nested call, since the mark is consumed before the `valid` walk.

**Check.** `verify` runs the second evaluation itself, with the game's triggers in the game's order on
`0x7A5AE0`'s scope, and lets the game's walk run for a reform it answers false for; for such a reform it also
evaluates `valid`, which tells whether the set of reforms taken out would differ (the module would keep a reform
whose `valid` holds). `on` leaves the evaluation out and checks every 256th call on the thread the same way; after a
false answer it runs the game's code for good. The counters (calls, left out, checks, false answers, reforms the
module would have kept) go to `reform_validate.tsv` every 5 s.

**Size.** Lab profiles (main-thread samples, late saves): `0x7B2940` is about 2.7 % of the main thread on
Anbennar, 0.9 % on Ante Bellum and 0.5 % on Meiou and Taxes, about a quarter of it in `0x7A5AE0`. The saving is
the `potential` part of that quarter.

### govname_select (simulation, prototype)

**What the game does.** `0x316430` sets a country's government name entry (country `+0x2720`). It stores the
"null" entry, builds one country scope on its stack (`rsp + 0x30`) and walks the government name entries in the
order they were loaded (the vector of the database `0x79B620` returns, `+0x10` to `+0x18`): for each entry it calls
slot `+0x40` (a constant true for these entries), then evaluates the entry's triggers (`+0xE0`, count `+0xEC`) as an
AND through slot `+0x30`, and stores the first entry that holds. On Meiou and Taxes 3.0 that is 1,370 entries per
country; most fail, and 331 of them first evaluate an OR of a country modifier and a country flag (one of six
`title_N` pairs) before the `tag` test that rules them out.

**Why entries can be left out.** An entry's trigger list is an AND, so a top-level test (or a test inside a top-level
AND block, or an OR made only of tests) that answers false makes the entry fail in the game as well. The module
indexes, once, the tests of ten classes whose evaluation reads only the scope's country, the game's databases and the
test's own fields: `tag`, `government`, `primary_culture`, `culture`, `culture_group`, `religion` (all categories),
`religion_group`, `has_reform`, `has_country_flag`, `has_country_modifier` (their vtables come from their factories,
the sizes are what the factories allocate). Two such tests of one class with equal parameter bytes (the common
fields at `+0x48..+0x56` and `+0x60`, the class's fields from `+0x68` to its size; not the child array, the second
vtable or the ranking counter at `+0x58`) are one test. In a call, each test the walk needs is evaluated once, with
the game's own evaluation of one of the equal objects on the call's scope, and its answer serves every entry. Every
entry without a false test gets slot `+0x40` and the game's evaluation of its whole trigger list, in order, and the
first that holds is stored, as in the game.

This gives the game's answer if evaluating a test changes nothing a test reads, the same hypothesis as for the
other trigger modules: the same blocks run from the interface and on AI worker threads. What differs is how often
a test runs: tests the game would not have reached run once per call, and repeated equal tests run once. A test that
wrote an error.log line would write it a different number of times; these tests log only when the scope is not a
country, and this scope always is.

**How.** A mid hook at `0x3165D0`, where the walk starts (`r13` = the country): the module picks the entry, stores it
as the game does when one holds, and resumes at `0x316638`, after the walk. The index is built on the first call
and again when the entry vector moves; published indexes are kept, since another thread may be reading one. A test
answer is valid for one call (a per-thread stamp).

**Check.** A second mid hook at `0x316638`. `verify` picks the entry, lets the game's walk run and counts a call where
the game stored another entry. `on` does the same on every 256th call of the thread and runs the game's walk for good
after a difference. The counters (calls, calls answered, checks, differences, entries left out, entries walked,
tests run and reused, and the index's size) go to `govname_select.tsv` every 5 s.

**Size.** Lab profiles (main-thread samples, late Meiou and Taxes 1512): `0x316430` is about 1.5 % of the main
thread and 7.3 % of the 2nd of each month, 0.6 % on Ante Bellum and 0.2 % on Anbennar.

### trigger_switch_cache (simulation, prototype)

**What the game does.** `0x69EF60` runs a `trigger_switch` effect. The effect holds one trigger object (`+0x38`,
made when the script was read by the game's trigger factory `0xB8BA90` from the `on_trigger` key), its cases as
0x208-byte tokens (`+0x40` to `+0x48`) and one effect per case (`+0x58`). For each case in order the function
assigns the case's token to the trigger object (slot `+0x38`), validates it (slot `+0x68`) and evaluates it with
the effect's scope (slot `+0x30`); the first case that answers true runs its effect (slot `+0x78`) and the walk
ends. So every execution parses every case it passes again: key lookups, string copies and heap calls, which are
most of the function's time in the lab's profiles.

**What the module does.** The effect's reader `0x69EDF0` is hooked to note, per effect, the trigger key the game
passes to its factory (the reader's current key at `+0x440` when the read key is `on_trigger`, `0x3325`). At an
execution on the game's main thread, for an effect with a noted key, the module makes one trigger object per case
with the same factory and key, and parses it with the game's two slots: case k's object gets the cases 0..k in
order, the sequence the game's shared object goes through on its way to case k in one execution, so an assignment
that leaves part of the object as an earlier case set it leaves it the same way. It then evaluates the kept objects
in order with the game's scope and runs the first matching case's effect with the game's scope and flags. The
objects are kept per effect while the effect's trigger pointer, case array and effect array are the ones they were
made from, and are freed by the main thread at its first execution after a session change (an assignment may have
resolved a name, such as a tag, against the old session). Executions on other threads, effects read before the
module was in place and effects whose objects the factory could not make run the game's function.

**What can differ.** The answer differs only if an assignment depends on game state that changes within a session
(an object parsed once would then answer otherwise than one parsed at the execution), or if a case's evaluation has
side effects that the kept object would see differently. The shared object's contents after the call differ (the
game's object holds the last case it reached; the module leaves it as the last walk of the game left it), but its
two readers, the tooltip `0x69F020` and `0x69EF60` itself, assign a case before they evaluate. A validation that
writes an error.log line writes it once per parse instead of once per execution.

**Check.** `verify` runs the game's walk on the effect's own object (its four slots, in its order) and then the
module's choice, counts differing choices, and runs the game's choice. `on` makes the same check on every 256th
execution and runs the game's function for good after a difference. The counters (executions, from the kept objects,
objects made, left to the game, checks, differences, other threads, effects without a key, executions without a
matching case) go to `trigger_switch_cache.tsv` every 5 s.

**Size.** Lab profiles (main-thread samples) put `0x69EF60` at about 0.4 % of the main thread on Meiou and Taxes,
1.2 % on 2 January, with 5 of its 6 samples in the assignment and validation; the base game, Anbennar and Ante
Bellum showed none.

### province_flag_index (simulation, prototype)

`every_province` (the effect, `0x6367A0`) and `any_province` (the trigger, `0xC1F860`) walk the game state's
province list (`+0x1CD8`, its count at `+0x1CE4`) in its order. For each entry they skip the province when bit 3
of its template's byte `+0x228` is clear (`any_province` also when bit 3 of `+0x229` is set), point the scope
at it (province id at the scope's `+0x28`, the tag at `+0x2C` set to `---`), and evaluate the limit's children
(the effect) or the trigger's children in order, stopping at the first false one. The effect then runs its
effects, whose count it reads once per province; the trigger returns true at the first province whose children
are all true. `random_province` builds its list in `0x63FBC0` (slot `0x98` of its effect, called by `0x63F6A0`
before it draws from the list) with the same walk: the same template test, scope stores and limit children, and
for a province whose children are all true the province id appended to an int array (data `+8`, capacity
`+0x10`, count `+0x14`; when full, new data of max(2 × capacity, count + 1) entries from `operator new`, moved
in by `0xCF9F0`).

The flag test (`0xC4DB60`, vtable `rip_relative` from `0xBA89A0`) returns false for a scope without a province,
asks its own virtual (`0xC49790`) for the flag id, which is the word at `+0x68` when the dynamic name at `+0x80`
is empty, and scans two vectors of 16-bit ids in the province: `+0x1C8..+0x1D0` and `+0x208..+0x210` (each vector
of a flag object at `+0x1B8` and `+0x1F8`, `+0x10` into it; dates in a second vector at `+0x28`). A scan of every
call that grows either vector of a flag object (`rel32` calls of the two vector growers of `eu4.exe`) finds two
writers: set (`0x7371F0`, 57 callers; the variant by name tail-calls it) and the reader of a flag block in a save
(`0x737390`, called through a vtable). Nothing copies a flag object or a province as a whole. Clears need no
hook (see below).

So the module keeps, for each flag id the walks ask for, a bitset over the list's positions with every position
whose province may hold the flag:

- built when a walk first asks for the flag, from both vectors of every listed province, after the bitset is
  published (a set during the build is then either seen by the scan or sets the bit itself);
- the hooks after set and after the save reader set the bit of every id they leave in the object (only when that
  flag has a bitset, and only for objects inside a listed province);
- a set bit whose province no longer has the flag is cleared when the walk reaches it ("healed"), after another
  look at the vectors, and set again if the flag is there; positions whose entry has no province id (`<= 0`) are
  always set, because the game visits them too.

The bitset is a superset of the provinces that hold the flag. A walk whose first child is the game's flag test
with a static name visits the set positions only, in order, taking the next set position from the live bitset
after each visit: a province given the flag by an earlier province's body is visited if it comes later in the
list, as in the game, and one that lost it is healed and skipped. Each visit is the game's own code for one
province (the template bytes, the scope, every child in order, the effects counted once, or the append with the
game's own growth of the array), so the effects, their order, the list and the result are the game's; the skipped positions are those where the game's first child returns
false and nothing else runs. Other walks (a dynamic flag name, another first child, another thread than the
main one) go to the game's function. The layout of the list (its pointer, count and the province array, and the
ids at each position) is rebuilt when one of them changes, and dropped at every new session and after each of
the two functions that refill the list in place (`0x76E450`, called by the game state's clear, the random map and
the `map_random` console command; `0x74E660`, at setup). Both set the count to 0 and append, keeping the buffer
when it is big enough, so the pointer and count may come out the same with other provinces at the positions. A
scan of every `disp32` store to `+0x1CD8` and `+0x1CE4` finds no other writer but the game state's destructor.
Old layouts and bitsets are kept until the plugin unloads, so a walk on another thread never reads freed memory.

`"verify"` visits every position as the game does and counts the provinces with the flag whose bit is clear,
and the positions whose province id differs from the layout's; `"on"` does that for every 64th walk and gives
every walk back to the game after a miss. `province_flag_index.tsv` every 5 s; `province_flag_index_core.hpp` and
its test hold what does not touch the game. The test compares the indexed walk with the full walk on 20,000
random worlds (with stale bits, flags set and cleared by the body, entries without a province, a second child)
and, with `SB_PROVINCE_WALK_CORPUS`, with the game's own walks: the lab runs `0x6367A0`, `0xC1F860` and `0x63FBC0`
with the game's flag test under a CPU emulator on generated province lists, with the list's appends placed among
the other children's calls by its count at each call (20,000 cases, 5,055 of them lists, 3 December 2026: 0
differences; the index visited 120,167 of 407,323 positions).

The setting `province_flag_test` (off by default, on in the M&T 3.0 profile) puts the same bitsets in front of the flag test itself. Most
flag tests are not the first child of a walk the module runs: they sit in the limits of region, area and
province-group scopes, in `if` limits inside bodies and in triggers. A test that finds nothing reads both of the
province's vectors to their end. With the setting, a hook of `0xC4DB60` takes, on the main thread, the game's
flag test with a static name in a scope with a province (id `> 0` at the scope's `+0x28`, as the game reads it),
finds the province's position in the layout and the flag's bitset (built on the first test of that flag, as for a
walk), and answers false when the bit is clear: the bits are a superset, so the province does not hold the flag
and the game's scan would find nothing. A set bit leaves the answer to the game; when the game answers false, the
bit is cleared after another look at the vectors (and set again if a writer on another thread added the flag),
so a flag that came and went costs one more scan, not one per test. Anything else (another thread, no province,
a dynamic name, another trigger class, no layout) goes to the game. `"verify"` (`province_flag_index_check`)
asks the game for every clear bit and counts a true answer as a mismatch; `"on"` asks for every 64th and gives
the walks and the test back to the game after a true one. `province_flag_test.tsv` (every 5 s, next to the
module's file) counts the tests, the answers from a clear bit, the tests left to the game, the bits cleared, the
checks and the mismatches. The core test drives random adds (seen by the writer hook), clears (unseen) and tests
over 300 provinces and 6 flags and checks that every answer from a clear bit is false.

### is_number (simulation, prototype)

**What the game does.** `export_to_variable` asks `0x6A8C90` whether the value it exports names a number, before
it looks the value up as a country (`0x6A9230`) or province (`0x6A9810`) attribute; those are the function's only
two callers. Every call builds an `std::regex` of `\-?[0-9]+(\.[0-9]*)?` (the ECMAScript grammar and no other flag:
`0x6DA5B0`, the parser specialised to this pattern), with a locale, the pattern's parse and its heap nodes, then
runs `regex_match` over the text up to its first NUL (the inline buffer while the capacity at `+0x18` is below 16,
else the pointer at `+0`), and frees it all again. On a Meiou and Taxes save of 1512 that was about 9 % of the
main thread's samples of the 2 January tick (about 0.7 s of its 8 s).

**How.** A hook at the entry of `0x6A8C90` answers the same question with one pass: an optional `-`, one or more
ASCII digits, then optionally `.` and any number of ASCII digits, and the end of the text. Texts longer than 128
characters go to the game's function, whose matcher has stack and complexity limits. `symbols.toml` pins the whole
function and the 20 characters of its pattern.

**Check.** `test_is_number` compares the answer with `std::regex` of the same pattern and grammar on every text of
up to two bytes, every text of up to five characters over the digits, `-`, `.`, `+`, `e`, a space and bytes above
0x7F, 200,000 random number-like texts and the longest texts the module answers; and it times both. `"verify"`
calls the game's function on every call as well and answers with the game's; `"on"` does that for every 64th call
and goes back to the game's function for good after a difference. `is_number.tsv` every 5 s.

### province_modifier_heap (simulation, prototype)

A province's modifier recalculation `0x9F9500` builds a 0x2468-byte modifier object on the stack (its constructor
`0x95C560` allocates nothing), moves it into the province (`+0x988`, `0x9F95D0`) and destroys the stack object
(`0x9D58C0`), which frees every array the province's object held. The recalculation (`0x960330`) then allocates
them again while it fills them, and copies each building's modifier to the heap (a 0x150-byte object and its
`shared_ptr` control block). In the lab's main-thread samples of a 1512 Meiou and Taxes save the function's time
sat mostly in the CRT's allocate and free, which run on the Windows heap once `mimalloc`'s `menu` scope hands new
blocks back at the main menu.

The module hooks the entry of `0x9F9500` and runs the game's whole function inside a scope of `mimalloc_heap.cpp`:
on that thread, while the call runs, new blocks and reallocations come from mimalloc as they do before the main
menu. Every byte the function writes is the game's; its blocks are freed later, wherever that happens, through the
same ownership test as every block mimalloc owns. Frees inside a scope do not count towards the 64 MiB collect:
they make room for the scope's next blocks. Outside a scope, and on other threads, nothing changes. With `mimalloc`
off or in its `session` scope (where every block already comes from mimalloc) the module is off.

Only the blocks' addresses change, as they do with `mimalloc` itself. The address ties of §2 (the AI's
`(score, pointer)` sorts of leaders and countries) compare pointers to leaders and countries, not to these modifier
arrays.

`province_modifier_heap_check` counts the scope's allocations, reallocations and frees of mimalloc's blocks in
`province_modifier_heap.tsv` (every 5 s), and checks on every free inside a scope that the bytes after the block's
requested size still hold the slack the heap functions wrote there: a write past the end of a block counts as a
mismatch. `tests/test_mimalloc_heap.cpp` covers the scope (nested scopes, other threads, reallocations in and out
of it, the collect count, an overrun) and times a burst of mixed small blocks: on the lab's machine 10.4 ns per
allocation or free in a scope against 53.2 ns on the Windows heap (3 December 2026).

### variable_read (simulation, prototype)

A province (`+0x238` of its record) and a country (`+0x330`) keep their script variables in a 0x50-byte object
with an `unordered_map` of name (an MSVC `std::string`) to a fixed-point `int32` (×1000) at `+0x10`: the map's
list head at `+0x08`, its size at `+0x10`, its buckets at `+0x18`, its mask at `+0x30`; a node is next, prev, the
key at `+0x10` and the value at `+0x30`. The game hashes a name with an inline FNV-1 loop (one multiply per
byte, the byte sign-extended) and walks the bucket with `0x1FD1A0` (shared by many map types), which compares
sizes and bytes.

`0xD7CE90` is the read for a scope, behind `check_variable`, `is_variable_equal` and every `which = <variable>`
operand. At trigger depth 0 (a per-thread counter read through `0xDF320`) the owner is the province when the
scope has one (`+0x28` > 0), else the country of the scope's tag (`+0x44` when the byte `+0x4B`, that tag's top
byte, is set, else `+0x2C`; a tag without its top byte has no owner and reads 0). It inlines the hash and the
walk, and on every call builds the one-element owner list in a vector, copies it into a second one and frees
both: two allocations and two frees per read. At depth > 0 it also reads a trigger's local variables.

On the main thread at depth 0 the module picks the same owner and finds the name with the game's hash and
`0x1FD1A0`, without the vectors. It keeps nothing of the game's, so there is nothing to drop on a clear or a
load. Depth > 0, other threads and a tag whose country slot is empty run the game's function. `"verify"` runs
the game's function for every read and compares its value with the module's; the game's answer is returned.
`"on"` compares every 1024th read and, after a difference, leaves every read to the game. `variable_read.tsv`
every 5 s; `variable_read_core.hpp` and its test hold the owner choice and the layouts.

The first version of the module also kept an index of (map, name) → node and answered the value, presence and
store functions (`0xD7C3B0`, `0xD7C330`, `0xD7C450`) from it, with `0x417110` (the map's clear) dropping a map's
table. Verified over the lab year below (554 million answers compared, 0 differences), it was slower than the
game's walk: a lab build of the same module with the index bypassed (every lookup the game's hash and walk, the
read for a scope still without the vectors) was faster on every pulse, so the index was taken out.

Lab check (30.11.2026, Steam 1.37.5, MEIOU and Taxes, an observer session from 1.1.1360 to 3.1.1361 at speed 5,
6 + 6 pool workers, the main thread on CPU 4, the process on `0xFE`, `-seed=12345` with a tie-break plugin so
that runs repeat): the save has 12 million variables, 11.2 million of them in provinces (about 3,300 a province),
with 8,207 names whose median length is 3 bytes. Three interleaved runs a setting, median (range), day times
from the native date marker:

| Setting | 2 Jan 1360 | 1 Feb 1360 | 2 Jan 1361 | Year (366 days) |
| --- | ---: | ---: | ---: | ---: |
| off | 12.91 s (12.74–12.99) | 4.83 s (4.70–4.89) | 13.50 s (13.32–13.96) | 106.1 s (102.1–106.2) |
| first version, with the index | 10.98 s (10.83–11.14) | 4.32 s (4.28–4.35) | 11.41 s (11.38–11.45) | 99.3 s (98.4–99.6) |
| index bypassed | 8.61 s (8.55–8.65) | 4.11 s (4.10–4.11) | 9.14 s (9.12–9.23) | 95.8 s (95.0–96.7) |

In the verify run of the first version `0xD7CE90` was 203 million of the calls at depth 0 and 6.6 million at
depth > 0. A sampled profile of an off run (wall-time samples of the main thread, 85 on 2 January) put 49% of
2 January in `0xD7CE90`, 32% in the allocator under it and 14% in `0x1FD1A0`. In one earlier batch the
autosaves of 1.1.1361 of two off and two first-version runs were byte for byte the same apart from
`campaign_id` and `campaign_length`, which differ between every two sessions (off against off as well); in the batch of the table the runs part from about
1 December 1360 in every setting, off against off as well, so its saves show nothing either way.

A second batch under the same conditions measured this version, with the index-bypassed build as a control
(three interleaved runs a setting, median (range)):

| Setting | 2 Jan 1360 | 1 Feb 1360 | 2 Jan 1361 | Year (366 days) |
| --- | ---: | ---: | ---: | ---: |
| off | 12.74 s (12.72–12.89) | 4.64 s (4.60–4.73) | 13.43 s (13.40–13.60) | 93.1 s (91.3–100.8) |
| this version | 8.29 s (7.90–9.06) | 4.16 s (3.98–4.23) | 8.52 s (8.41–8.63) | 91.3 s (90.5–94.4) |
| index bypassed | 8.38 s (8.22–9.14) | 4.01 s (3.94–4.11) | 8.82 s (8.74–8.86) | 86.3 s (82.5–90.8) |

On the pulse days this version and off do not overlap (2 January −35%, 2 January 1361 −37%, 1 February −10%), and
this version is as fast as the bypassed build. The year's totals overlap in this batch (off 91.3–100.8 s), so it
does not settle the gain over the whole year. `"verify"` of this version over the year: 208 million reads for a
scope compared, 0 differences; 2,675 reads had no owner, and the reads at depth > 0 (6.6 million) and on other
threads went to the game's function. In `"on"` each run made 0.21 million sampled checks, with 0 differences, and
never turned itself off. The three off runs and one bypassed run end in the same 1.1.1361 save apart from
`campaign_id` and `campaign_length`; the three runs of this version and two bypassed runs part from 1 December 1360,
as in the first batch, where off runs parted from each other too and a bypassed run ended in an off run's save.

### variable_index (simulation, prototype)

Every access to a script variable by name ends in the bucket walk `0x1FD1A0` (the map is described under
`variable_read`): the value read `0xD7C3B0`, the presence test `0xD7C330`, the store `0xD7C450` (which inserts
through `0xD7DA20` when the name is absent), the read for a scope `0xD7CE90` (and `variable_read`'s own copy of
it), and the seven arithmetic effects `0x6636D0` (change), `0x663C40` (subtract), `0x6641B0` (multiply),
`0x664740` (divide), `0x664D30` (round), `0x665340` (square root) and `0x665B60` (modulo), which find the current
value inline before they store the new one through `0xD7C450`. Each walk misses the cache on the bucket array, on
every node it passes and on the key's bytes, and compares the name with a call to `memcmp`.

The module redirects those eleven calls of `0x1FD1A0` (Anvil call redirects at the call sites; the walk's ~120
other callers, on about sixty other map types, keep the game's walk at no cost). A redirected lookup on the main
thread whose map lies inside a province's record (the game state's province array, `+0x1CA8` to `+0x1CB0`, 0x2E10
bytes a province, the map at `+0x248`) is answered from two tables:

- names: the caller's own FNV-1 hash and the name's bytes → a dense id (1, 2, … in the order the names are first
  seen, so the names one pulse reads together get neighbouring ids); open addressing, 32-byte slots holding the
  hash, size and first 16 bytes, so a name of up to 16 bytes is found without reading its bytes again;
- per province: id → node, open addressing with the slot at `id & mask`, each entry `id << 48 | node` in 8 bytes,
  grown at half full.

A found node gives the walk's answer (the node and the node after it in the list). A name the province's table
does not hold goes to the game's walk, and the node the walk finds is remembered; a name the map lacks is never
remembered, so an insert needs no hook. The values stay in the game's nodes: the module keeps no copy of a value,
saves and every other reader are unchanged.

The map never erases a single name: its nodes stay where they are until the map's clear `0x417110` (shared by 29
map types after identical-code folding), which the variables object's destructor and the province's destructor
call too; inserts and rehashes only relink nodes. The module hooks the clear: a clear of a province's map on the
main thread drops that province's table; a clear on another thread, or of a map outside the province array the
main thread last saw, drops the whole index before the main thread's next lookup, and so does a new province array
(its begin or end moved) or a session change. Countries, the game's temporary variable sets (`0xD7C9A0`) and every
lookup on another thread keep the game's walk.

`"verify"` never answers: the game's walk runs for every lookup and the remembered node is compared with the one
it finds. `"on"` compares every 1024th answer the same way and goes back to the game's walk for good after a
difference. `variable_index.tsv` every 5 s (requests, answers, fills, names, entries, drops, the lookups of each
call site). `variable_index_core.hpp` and `test_variable_index` hold the tables, with a test against a reference
map with the game's hash and, given a corpus of a save's (province, name) pairs, a timing of both lookups.

The first version of `variable_read` (above) also indexed (map, name) → node and was slower than the game's walk:
it answered every map through a directory of maps, kept the ids in a hashed table per map and stored them in a
vector, so a lookup made several dependent misses before it reached the node. This module reaches the province's
table by arithmetic on the map's address, its entries are 8 bytes in one array, and only the eleven variable call
sites pay for the redirect.

**Off in every profile: slower in the game.** `"verify"` found 0 mismatches on two M&T 3.0 saves (1360 and 1512,
373 days each, about 370 M lookups compared on each). An interleaved series on M&T 1512 (the `mt3` modules in both
arms, 5 / 5 runs, the year from 2 January 1512) was slower with the module: the 2 January pulse by at least
+27.7 %, the year by at least +3.7 %. With 94 % of about 400 M lookups a year answered from the index, its path
costs about 10 ns more a lookup than the game's walk, whose buckets are short and warm in the running game. On the
base game the walk is short (3,370 province variables on 1719), so no gain is expected there either. The module
stays as a record of that result. With `variable_op` (which redirects the four effects' calls of the store
`0xD7C450`) it shares the effects but not a call site: it redirects their calls of the walk `0x1FD1A0`, and
`variable_op` reads the node the walk wrote to the effect's frame, which the index's answer writes the same way.

### variable_op (simulation, prototype)

The effects `change_variable`, `subtract_variable`, `multiply_variable` and `divide_variable` (`0x6636D0`,
`0x663C40`, `0x6641B0`, `0x664740`) have the same shape: they pick the scope's variables object (`0xD7C9A0`), hash
the target's name with the inline FNV-1 loop and walk its bucket with `0x1FD1A0`, which leaves its result pair at
`[rsp+0x20]` of the effect's frame (the node, or null, at `+8`); they read the other operand (`0xD7CE90`, a read),
compute the new value (saturating add, the fixed-point product or quotient; a division by zero logs its line) and
store it with `0xD7C450`. That store hashes the same name and walks the same bucket again, then writes the node's
value (`+0x30`) or inserts a new node. Between the walk and the store only reads of variables run, so the store
finds the node the walk found.

The module redirects the four calls of `0xD7C450`. When the call comes straight from its site (the return address
on the stack is the site's) and the effect's walk found a node, the module writes the value to that node; a missing
node (a new variable) and any other caller go to the game's store. The arithmetic, the operand reads and the log
lines stay the game's, and the module keeps no state. Each function is declared in `symbols.toml` from its entry to
its store call, so a build whose code differs anywhere between the walk and the store does not load the module;
`find_out` and `found_node` are read from the bytes.

`"verify"` runs the game's store on every call: the module first writes the complement of the value into its node,
and a store that does not leave the value there wrote another node (a mismatch; the node's old value is put back).
`"on"` does that for every 1024th call and, after a mismatch, leaves every store to the game. `variable_op.tsv`
every 5 s: stores, the ones written by the module, new variables, checks and mismatches.

What it can take [H]: a static count of MEIOU and Taxes 3.0's census events (`SYS-CensusNew.txt`) has about
110,000 variable effects, 59,000 of them of these four kinds, so about a quarter of the variable effects' lookups;
the M&T 2 January pulse spends roughly a sixth of its main-thread samples in the bucket walk. `set_variable` does
one lookup and is not touched. Other mods run few variable effects.

It is on in the M&T 3.0 profile since 11 December 2026. On the 1570 save its 36.5 million stores of 62 days, each
timed once in the module's code and once in the game's `0xD7C450` (which one goes first alternates), took 555 ms
against 767 ms, the clock's own cost in both; and with the module switched off and on every 5 days inside 8 games
of 181 days the tick's work was not slower (at most +0.01 %). An earlier series on 1512 took whole 1st and 2nd of
the month days as its target, which is too coarse for a saving of about 6 ns a store. Default leaves it off: the
other mod sets checked run between 1,500 and 470,000 of these stores a year, against 70 million on M&T.

Other modules on the same path: `variable_read` replaces reads (`0xD7CE90`'s callers), not the store, and
`variable_write` touches only the save writer (`0xD7C500`), so both compose with it. A module that replaces the
variables map or its lookup (an index over the names) changes what `[rsp+0x20]` holds; such a module must either be
exclusive with `variable_op` or hand its found node to the same frame slot.

### separatism_end (simulation, prototype)

**What the game does.** `0xA08C10` answers when a province's separatism ends: the day its owner got it plus a number of
years, or a date that means "no end" (`0x29C77F8`). The game asks for every province whenever it computes the
province's modifiers, and every January for the provinces that have or lose separatism. A province with a core of
its owner may have no end, and to decide that the game looks up when the core was added (`0x9FA1A0`), then walks
the owner's whole history, entry by entry with a virtual call each, for a change of tag on or after the day the
province changed hands. Only then does it look whether the owner's tag is among the province's cores. Histories grow
with every ruler, heir, idea and decision, so a late save pays the most.

**What the module does.** It hooks the place before that lookup (`0xA08E58`) and takes the cheap question first
(`separatism_end_core.hpp`):

| What holds | What the game would do | The module |
| --- | --- | --- |
| the owner's tag is not among the cores (`+0x490`..`+0x498`) | compute the end, whatever the walk found | goes to the end's computation (`0xA08F49`) |
| it is, and the core is not newer than the ownership | no end, whatever the walk found | goes to "no end" (`0xA08FD8`) |
| it is, the core is newer, and the owner's history has no change of tag | compute the end: the walk finds the owner's own tag | goes to the end's computation |
| otherwise | depends on the walk | leaves it to the game |

**What it remembers, and why that cannot be stale.** For each country, the history it walked (its first node) and
whether a change of tag (kind `0x2D1F`) is in it. The answer it uses is "there is none", and only a new entry of that
kind can end that: one that leaves a history, or any other entry that joins it, changes nothing. The kind has one
vtable, and two places in the game store it: `0x766169` (a country changes its tag) and `0x298A35` (a save or a
history file is read). The module hooks both and forgets every country there, before the entry goes into a history.

| Read for the answer | Where it is in the module |
| --- | --- |
| owner (`+0x468`), cores (`+0x490`), the day of the core (`0x9FA1A0`), the day of the ownership (`edi`) | read every time |
| the owner's history (`+0x11C8`) | remembered: its first node is compared every time, the two hooks forget it |
| everything the game's computation goes on to read (years, separatism, today) | the game's own code reads it |

**How it is checked.** `separatism_end_check` lets the game's code run every time and compares its answer (an end, or
none) with the module's choice; it times the module's choice, the game's code after that place and the whole calls
(`separatism_end.tsv`). `"on"` does that for every 256th choice and goes back to the game's code for good after a
difference. The unit test compares the choice with the game's rule written out for 48,000 random provinces, with
changes of tag appearing in between. The edge case in a save is a country that has changed its tag (Great Britain, Spain,
Russia in a 1719 save): its cored provinces must be left to the game.

**Where a gain is expected.** The first day of each month, when provinces compute their modifiers.

**Card (targets chosen before the runs).**

| Profile | Saves | Target | Guard | n |
| --- | --- | --- | --- | --- |
| `default` | base game Russia 1719, Anbennar, Ante Bellum | the module's time against the game's code for the same provinces (the check's `module_us` / `game_us`); the tick of each month's first day in `tick_profile_days.tsv`, normal days apart | the whole tick not slower (at most 2 %) | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 | the same | the same | 4 per arm |

The lab's in-process switch (`lab_ab.cpp`) can turn it off and on: while off the module misses new entries, so it
forgets everything when it goes on again.

### land_maintenance (simulation, prototype)

**What the game does.** `0x34AF20(country, out)` is a country's army maintenance in five sums (regular, mercenary,
company, rented and drilling regiments). The monthly budget asks it about three times per country through
`0x34A7F0`; the interface and the AI ask it as well, also while the game is paused. For each army of the country
`0x34AC60` walks the regiments, and for each regiment:

- `0x3C6970` computes the base cost of its type and category (the build cost, the technology impact, two modifier
  lists);
- a modifier list is built on the stack from the drill modifiers (`0xAE7230`), the category's modifiers
  (`0xAE7600`), the unit's mercenary company's and its leader's, to read one value from it, id `0x3A`. For a drilling
  regiment `0xAE7230` asks every regiment of the unit whether it uses drill, so a drilling army costs the square of
  its size;
- `cost = strength * base / 1000 * (value + 1000) / 1000` goes into one of the sums.

The regiments of a country have a handful of types and categories, so nearly all of it is the same computation again.

**What the module does.** Its hook of `0x34AF20` does the same walk with the same arithmetic
(`land_maintenance_core.hpp`). It asks the game's `0x3C6970` once per (type, category, mercenary) and the game's
`0xAE7230` + `0xAE7600` once per (category, tag), and reads a company's and a leader's value for id `0x3A` from their
lists once per unit. Adding a list to a list (`0x8EA420`) adds the values id by id, so the value the game reads is the
sum of the parts' values. It leaves a call to the game when id `0x3A` has a value object in the definitions table
(it gets the whole list), or when a drill modifier (`+0xF20`, `+0xF30` of the static modifiers) has a value for
id `0x3A`; otherwise drill cannot change the value.

**No key to miss.** Nothing is kept between calls: the answers live on the stack of one call, in which the game's
functions only read. Within a call the two questions the module asks once depend on:

| Question | Reads | Why one answer per key is enough |
| --- | --- | --- |
| `0x3C6970(country, type, category, mercenary, null)` | its arguments and the country's state (build cost, technology, modifiers, the special units of the tag at country `+0x20`) | the arguments are the key; the country is the call's |
| the value of `0xAE7600(category, tag, list)` | its arguments, the static modifiers, the special units of the tag's country | the arguments are the key; category 0 adds nothing |
| the company's value | the definition (`+0x28`) and its list at `+0x88` | read per unit (`+0x48` of the regiment's `+0x40`) |
| the leader's value | `0x866900(leader)`: the DLC flags, the thread's override byte, the personality at `+0x68` | the game's function, per unit (`+0xD8`) |

Per regiment the module reads the strength (`+0x28`), the type's id (`+0x20`, then `+0x10`), the unit (`+0x40`),
the tag (`+0x50`) and the category (`+0x64`), as `0x34AC60` does, and calls `0xADCB50` where `0x34AC60` does
(a drilling army). Both functions are pinned whole, so a build that reads anything else does not load the module. The AI's
threads may call it: it writes only its counters.

**How it is checked.** `land_maintenance_check` runs the game's function at every call too, in turns before and after
the module's, compares the five sums and times both (`land_maintenance.tsv`: calls, checks, differences and the time
of each side); the game's sums stay. `"on"` does that for every 256th call and, after a difference, leaves every call to
the game. The unit test compares the walk with the game's written out, its modifier lists built with the game's
merge, on 3,000 random countries (all five sums, dense and repeated entries, armies of regiments that name another
unit, more types than the module remembers).

**Where a gain is expected.** The first day of each month on every set, growing with the number of regiments: late
saves, mods with large armies, drilling armies most.

**Card (targets chosen before the runs).**

| Profile | Saves | Target | Guard | n |
| --- | --- | --- | --- | --- |
| `default` | base game Russia 1719, Anbennar, Ante Bellum | the module's time against the game's for the same calls (the check's `module_us` / `game_us`); the tick of each month's first day in `tick_profile_days.tsv`, normal days apart | the whole tick not slower (at most 2 %) | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 | the same | the same | 4 per arm |

The lab's in-process switch (`lab_ab.cpp`) can turn it off and on: it keeps nothing, so there is nothing to forget.

### core_expiry (simulation, prototype)

**What the game does.** Once a month `0x302EE0` goes through a country's cores (the list at `+0x1378`). For a core on
a province of another country that is neither its subject nor at war with it, it computes the day the core is lost,

    max(last owned, core added, last war, start of the game) + years * 365 days

and keeps the core while that day is ahead, or for good when the years are -1. Before it looks at anything else, it
scans two history vectors of the province (`+0x88` owners, `+0xA0` cores) and walks the province's whole history
recursively (`0x9FA230`) for the day the country last lost it. A country that no longer exists still has its
cores, and its cores on its own culture never expire, so the same walks run every month for the rest of the game.

**What the module does.** It replaces the first instruction of that block (`0x302FF2`) and asks for a proof that the
core stays (`core_expiry_core.hpp`), the cheap reasons first:

| Reason | Reads |
| --- | --- |
| the years are -1 | the province's culture (`+0x440`: its group `+0x88`, its primary country `+0x14`), the country's (`+0x1228`), the game mode (`[0x233FE78]+0x2150`, `+0x34`), the three defines |
| last war + years is ahead | the owner's relation row with the country (`+0x1510`, `+0x34`); the years scaled by the owner's modifier `0x114` (`+0x28C8`: its state, and the list at `+8`) |
| start + years is ahead | the start date |
| core added + years is ahead | the core vector (`+0xA0`), newest first: the tag `+0x58` and the date `+0x10` |
| last owned + years is ahead | the owner vector (`+0x88`), then the history (`+0x30`) as `0x9FA230` walks it |

The day is a maximum, so one date ahead is enough, and with a proof the game resumes where it goes for a core that stays
(`0x303ABE`). Without one the game's own block runs from its start: **the module never decides that a core is lost**.
The walk stops at the first date that keeps the core, or when no later entry can change its answer (the date it looks
for only rises, and only until it is past the day the country last got the province); it does not start when the
country never owned the province, where `0x9FA230` changes nothing. A modifier with a value object for id `0x114`, or an
owner whose modifiers are being computed, leaves the core to the game.

**No key to miss.** Nothing is kept between cores, so nothing can be stale. The table above is every field the proof
reads; `0x302EE0`, `0x9FA230`, the year function and the modifier lookup are pinned whole, so a build that reads
anything else does not load the module. `0x302EE0` is called from the monthly update on the main thread and while a
save loads, never twice at once.

**How it is checked.** `core_expiry_check` lets the game's block run every time and hooks the place it reaches only when
the core is lost (`0x3032E9`): reaching it for a core the module would have kept is a difference. It times the
module's proof and the game's scans (`core_expiry.tsv`, with a count per reason). `"on"` does that for every 256th kept
core and goes back to the game's code for good after a difference. The unit test compares the proof with the game's rule
written out on 60,000 random provinces, both ways: whenever the module keeps a core the game keeps it, and it finds
every core the game keeps.

**Where a gain is expected.** The first day of each month, growing with the dead countries and the length of the
provinces' histories: late saves most.

**Card (targets chosen before the runs).**

| Profile | Saves | Target | Guard | n |
| --- | --- | --- | --- | --- |
| `default` | base game Russia 1719, Anbennar, Ante Bellum | the module's time against the game's scans for the same cores (the check's `module_us` / `game_us`); the tick of each month's first day in `tick_profile_days.tsv`, normal days apart | the whole tick not slower (at most 2 %) | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 | the same | the same | 4 per arm |

The lab's in-process switch (`lab_ab.cpp`) can turn it off and on: it keeps nothing, so there is nothing to forget.

**In the profiles.** The module is in the Default and M&T 3.0 profiles because it gives the game's cores and the whole tick is
not slower on any of the four saves measured ([measurements](measurements.md)).
The proof takes about a third of the time of the game's scans or less.

### trade_access (simulation, prototype)

**What the game does.** Once a month for each country (and after some commands) `0x38B070` makes the country's list
of trade nodes (`+0x2368`): the nodes where the country itself, or one it has a certain agreement with, is among the
node's countries. For every country in every node, some thousands in all, it reads the country's relation row for
the other one (72 bytes, in an array of one row per tag, so most reads miss the cache), then searches the list of
agreements of the diplomacy the row belongs to.

**What the module does.** The rows of a country all belong to its own diplomacy (`+0x14F8`), and row i names country
i: `0x28A670` makes them, the only code that does, and is pinned. So every one of those searches is of the same list.
The module goes through that list once, then through the nodes with one comparison per country in a node, plus one
per agreement (none for most countries). It writes into the room the game's vector already has; when that is too
small, the game's function runs (it starts from an empty list), as it does above 64 agreements.

| Read for the list | Same in the game |
| --- | --- |
| the country's tag (`+0x20`) | yes |
| its agreements (`+0x14F8 + 0xE0`, count `+0xEC`): key, object, the object's tag `+0x18`; only the first one under a key counts | through the row, for each country |
| the nodes (`[0x233FE78] + 0x21B0`, count `+0x21BC`, 0x138 bytes each; `0xB60B80` in place of node 0) and their countries (`+0x40`..`+0x48`, 12 bytes each) | yes |

Nothing is kept between lists, so nothing can be stale.

**How it is checked.** `trade_access_check` runs the game's function every time, makes the list beside it, compares the
two node by node and times both (`trade_access.tsv`). `"on"` does that for every 256th list and goes back to the
game's function for good after a difference. The unit test compares the list with the game's rule written out, rows
included, for 20,000 random countries, with keys that repeat and objects that name another country. The edge case in a
save is a country with such an agreement: the check's lists cover every country that has one.

**Where a gain is expected.** The first day of each month, more with more tags.

**Card (targets chosen before the runs).**

| Profile | Saves | Target | Guard | n |
| --- | --- | --- | --- | --- |
| `default` | base game Russia 1719, Anbennar, Ante Bellum | the module's time against the game's for the same lists (the check's `module_us` / `game_us`); the tick of each month's first day in `tick_profile_days.tsv`, normal days apart | the whole tick not slower (at most 2 %) | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 | the same | the same | 4 per arm |

The lab's in-process switch (`lab_ab.cpp`) can turn it off and on: it keeps nothing, so there is nothing to forget.

**In the profiles.** The module is in the Default and M&T 3.0 profiles because it gives the game's lists and the whole tick is
not slower on any of the four saves measured ([measurements](measurements.md)).
The list itself takes about a fifth of the game's time.

### ets_lookup (simulation, prototype)

Off by default; on in the Default and `mt3` profiles since the lab's series of 5 December 2026
([measurements](measurements.md)).

`0xDF320` is tbb's lookup of the calling thread's element in an `enumerable_thread_specific` (what a `combinable`
holds). The object keeps a root array at `+0x08` and a count at `+0x10`; an array is the next (older) array at
`+0x00`, `lg` at `+0x08` and `1 << lg` slots of 16 bytes from `+0x10`: a 32-bit thread id (0 = empty) and the
element. The function asks `tbb.dll` for the thread id (an export that calls `GetCurrentThreadId`), hashes it as
`id * 0x9E3779B97F4A7C15 >> (64 - lg)` and probes each array linearly from the root until an empty slot. Found in
the root, it sets `*exists` and returns the element; found in an older array, it also inserts the id into the
current root; missing, it creates the element (vtable slot 0), raises the count, pushes a bigger root once the
count passes half the root and inserts. Only a thread inserts its own id, and only after a probe of that array
missed, so an id is in an array at most once. The function has 131 call sites.

On MEIOU and Taxes it is a top self-time function of the main thread (2.6 % of an early-year profile, before
`variable_read`), behind two callers:

- `0x93D750` returns a country's cached modifiers (`this + 8`). It first looks up the thread's "country being
  calculated" (a global `combinable`), and only when that is not this object does it read the modifiers' state:
  1 (calculating, on another thread) gives a static fallback and a log line, any other state `this + 8`. The
  module reads the state first and returns `this + 8` without the lookup when it is not 1, the game's answer
  whatever the lookup would find. With state 1 it does the lookup itself, through `0xDF320`'s entry (so through
  the fast path below), and returns `this + 8` when the thread's element is these modifiers; only the fallback
  case runs the game's function, so no call pays for the hook. The lookup's one side effect, creating the
  thread's element on its first call, does not show: that object's elements are read only by its two lookups
  (here and in the recalculation `0x93D130`), and it is never cleared.
- `0xD7C9A0` and `0xD7CE90` read the per-thread trigger depth (another global `combinable`) on every variable
  read; `variable_read` reads it the same way. Here the lookup's answer is needed, so the module makes the lookup
  itself cheaper: an innermost hook of `0xDF320` answers a hit in the root array with the same hash and probe, the
  thread id read from the TEB (`gs:[0x48]`, which is what `GetCurrentThreadId` returns), and only while the root is
  still the array it probed. An empty object, a miss and an id found only in an older array run the game's
  function, which also does the re-insertion. The module keeps nothing of any object, so a clear, a destroyed
  object or an address used again cannot leave it stale.

Both hooks are innermost (Anvil 1.28.0): other plugins' hooks of these functions still see every call. `"verify"`
runs the game's functions for every call and compares their results with what the module would have answered;
`ets_lookup.tsv` gets the counters every 5 s and at exit. `"on"` counts nothing, because the paths take a few
nanoseconds and a shared counter would cost more than they save. `ets_lookup_core.hpp` and its test hold the probe.

### country_flag_scan (simulation, prototype)

Off by default; on in the Default and `mt3` profiles since 5 December 2026: a save's net, from the check's
counts by length and a per-length benchmark, is a gain on late Anbennar (about 1 % of a day) and within
±0.05 % elsewhere ([measurements](measurements.md)).

`0xC49DC0` is the country flag test (`has_country_flag`). It reads the scope's tag at `+0x44`, or at `+0x2C` when
the byte at `+0x4B` is 0. A tag whose top byte is 0 is not a country: the function logs a script error and
answers false. Otherwise it asks the trigger for the flag id through its vtable `+0x80`, takes the country at
index `(int16)(tag >> 32)` of the country database's list (`+0x118`), and searches two vectors of 16-bit ids,
`+0x280..+0x288`, then `+0x300..+0x308`, one id per compare, first to last; the first match answers true, and
the end of both answers false. Flags accumulate over a game: on a late Anbennar save (1623) countries hold a
median of 24 flags and up to 79, and a test that finds nothing reads all of them. 7 of the function's 9 self
samples in that save's profile were in that loop.

The module replaces the function for a valid tag (an innermost hook, Anvil 1.28.0, so other plugins' hooks of
it still see every call). The flag id: the getter of every flag test the game builds is `0xC49790`, which returns
the id at `+0x68` with no side effect when the trigger has no scope-suffix name (`+0x80 == 0`), and otherwise
builds the name and looks it up under a lock. The module reads `+0x68` in the first case and calls the getter
through the vtable in every other, as the game does. The search: a vector shorter than 8 ids is read one id at a
time, as the game reads it, so short lists cost what they did; from 8 ids on, one SSE2 compare tests 8 ids, and
the last block overlaps the one before it instead of reading past the end. The answer is the same bool. An
invalid tag, a null database, list or country run the game's function.

`"verify"` runs the game's function for every call and compares its answer with the module's for the calls the
module would answer from `+0x68` (a dynamic name is resolved only once, by the game). `country_flag_scan.tsv`
gets the counters every 5 s and at exit, and `country_flag_scan_lengths.tsv` the verified calls by the length
of the first vector (0 to 126, then 127 and over) and the game's answer, with the lengths of the second vector.
Both the game's loop and the module's search cost by length, so those counts times a per-length benchmark of the
two give the module's net on a save, which no in-game timing of a few nanoseconds a call can show. `"on"` counts
nothing. `country_flag_scan_core.hpp` and its test hold the search.

### timed_modifier_skip (simulation, prototype)

Off by default; on in the Default and `mt3` profiles since the lab's series of 5 December 2026: the walk's
segment is faster on the base game, Anbennar and Meiou and Taxes, and the whole tick not slower
([measurements](measurements.md)).

`0x9F6FD0` runs once a day for every province, from the province's daily update `0x9F52E0` on the main thread (its
one caller). It walks the province's vector of timed-modifier pointers (`+0x2F0..+0x2F8`) from the back and removes
an entry iff today (game state `+0x1DD0`) is after the entry's end date (`+0x44`, hours) **and** that date's year is
above 1: the date plus `0xFD63AA40` in 32 bits (that is, less 43,800,000), divided by 24 and then by 365, each
rounding down (`+0x78..+0x105`). The year test keeps permanent modifiers: `0x9F9DE0` gives a modifier without a
duration the end date of the game's start time, which falls in year 0 or 1. A removal posts a message and a log line
and frees the entry; a call that removes nothing changes nothing. On MEIOU and Taxes the walk is 1.1–1.7 % of the
main thread and 3–5.5 % of normal days, since provinces hold many timed modifiers and on most days none ends.

The module keeps, per province id, the least end date over the entries whose year is above 1 (`INT32_MAX` when
none), taken right after a call of the game's function, with the vector's begin and end. A later call with
`today <= least` and the same vector removes nothing and returns at once; any other call runs the game's function
and takes the minimum again. A removal can only raise the minimum, and it moves the vector's end, so the next call
runs the game's function anyway. An insert can lower it, so the memo also keys on:

- the province's add counter, raised before and after `0x9F9DE0`, the only function that inserts into the vector in
  a running game: its sorted insert `0xA31DA0` has no other caller, its push_back is inline, and no other function
  writes the vector's end except to remove (`0x9F9CC0`, `0xA00270`, the clears `0x9DCC10` and `0x9F9A70`, the prune
  itself). A memo is taken only while the counter is even and unchanged across the call.
- a generation, raised before and after `0x9D8FC0` (a province member read from a save or a history file; its
  timed-modifier member pushes into the vector) and at every session change, so no memo survives a load.

The end date of an entry is written only when it is made (`0x9F9DE0`, the constructors, the save reader); no
function changes it in place.

The prune's hook is innermost (Anvil 1.28.0); the other two are plain hooks. `"verify"` never skips: a call the
module would skip runs the game's function, and a vector it changed counts as a mismatch. `"on"` does that check on
every 64th skip and goes back to the game's function for good after a mismatch. `timed_modifier_skip.tsv` gets the
counters every 5 s and at exit. `timed_modifier_skip_core.hpp` and its test hold the year arithmetic and the skip
rule; the lab checked the year against the game's own code for all 2^32 end dates.

### fleet_reach (simulation, prototype)

Once a day the provinces' daily update `0x75B2D0` rebuilds the global fleet cache (`0x9F3210`; 16-byte entries: a
province id, a range at `+4`, a country tag at `+8`) and then runs `0x780770` for every province in a parallel loop
(`0x7802C0`, on the workers). For one province the body returns at once when the province's template (`+0x28`) has
flag 8 at `+0x228`. Otherwise it clears the province's vector of tags (`+0x118..+0x120`, capacity `+0x128`) and walks
the whole cache. For each entry it reads the sea index (`+0x1B0`) of the fleet's province record and of this
province's record (the map's records, `+0x6C0`, `0x230` bytes each), and the distance: when both indices are `>= 0`,
the map's distance table (`+0x17C8`) at province sea × width (`+0x17C0`) + fleet sea, the index in 32 bits;
otherwise 0. A tag whose distance is below the entry's range goes to the back of the vector. The work is provinces ×
fleets, every day.

Within one call of the loop these inputs are fixed. The cache is written only by `0x9F3210` (and its growth
`0xA32C60`) before the loop, and by the destructor at exit. The distance table and its width are written only while
the map is read (`0x878B10`, `0x8874F0`, `0x87E710`). The records' sea indices are part of the map. The body writes
only the province's own vector. So the module takes one snapshot on the main thread, in its hook of `0x7802C0`,
before the loop starts, and drops it when the loop returns. The snapshot holds each entry's sea index, range and tag,
and the tags of the entries with `0 < range` in order, which is the whole list of a province without a sea index. A
snapshot never serves another call, so no later write can make it stale.

The body's hook is innermost (Anvil 1.28.0). With a snapshot, the body keeps the game's early out and writes the
list straight into the province's vector when it fits the capacity, then sets the vector's end. A list that does not
fit goes to the game's body, which grows the vector (it writes the same first tags again). Without a snapshot, which
means a call from outside the loop, the game's body runs. `"verify"` runs the game's body for every province and
compares the vector it left with the module's list. `"on"` does that for all provinces of every 64th loop, and goes
back to the game's code for good after a mismatch. `fleet_reach.tsv` gets the counters every 5 s and at exit.
`fleet_reach_core.hpp` and its test hold the list, which the test checks against the game's loop written out step by
step.

**Profiles.** On in Default and `mt3` since 13 December 2026. The target, `0x780770` over a day's provinces, was
faster on the base game 1719 (−29.4..−27.6 %), Anbennar 1700 (−32.6..−31.6 %), Ante Bellum 1710 (−28.4..−27.1 %) and
M&T 1570 (−30.1..−29.4 %), with 0 mismatches; it is 0.2 to 0.9 % of a tick, so the tick shows no gain. The tick's
work was not slower by the in-process switch on the same four (8 games each, at most +0.07 / +0.76 / +0.98 /
+0.41 %) and on the base game in separate processes (24 games per arm, at most +0.40 %)
([measurements](measurements.md#simulation)).

### parfor_tasks (simulation, prototype)

Off by default. The game's parallel loops come from one template: the caller
builds a work set with behaviour 2 (it takes items itself while it waits),
starts it with `0x1798A0` and waits in `0x179E90`. The start has `0x17A070`
(called by nothing else) allocate the work data, which sets the task count to
the machine's threads − 1 (TBB's hardware concurrency) whatever the item count, and then queues that many tasks: per task a
few heap objects, a lock of the short-task queue and a signal, on the caller's
thread before it runs an item, and later a worker's wake-up. The tasks and the
waiting caller claim one index at a time with `lock xadd` on the next index
until the last; the wait ends once the finished count reaches the last index,
and nothing waits for a task that found no index left (the template releases
the job list without a wait). The work data's task count is read only for a
loop with an end function.

The module hooks the start, which marks a loop of behaviour 2 with an item
function and no end function on its thread, and `0x17A070`, which then lowers
the count it set to `items − 1` (none for 0 or 1 items; never above the
game's) in both places, the start's local and the work data. With `c` items
at most `c − 1` tasks can ever run one while the caller claims too; the others
only cost. Every index still runs exactly once: the claim protocol, the items,
the abort flag and the wait are the game's. Which thread runs which index
already varies from run to run (a late worker finds the indices taken), and
the game's items may not draw random numbers (`0x1FD10C4` is set around the
loop); a pool with fewer tasks gives one of the schedules the game already
produces, the one a machine with `c` hardware threads always produces.

It also patches the wait's jump back to the next round, once every index is
claimed (`0x179F1E`), into `pause; jmp` in the padding that follows it: the
exit test is the game's, each round still copies and releases the work data's
shared pointer (two atomic operations on the control block that finishing
tasks also touch), but a round now waits a `pause` first.

The check hands the start the module's own item function (the probe's
`std::function` check, `workset_function.hpp`), which counts each index's runs
and calls the game's with the same index and flag on the same thread; after
the wait every index must have run exactly once, unless an item aborted the
loop. `"verify"` checks every loop, `"on"` every 64th; after a difference the
module leaves the game's count alone for good and logs once.
`parfor_tasks.tsv` every 5 s: loops, loops given fewer tasks, the game's and
the queued task sums, loops checked, differences.

### parfor_pool (simulation, prototype)

Off by default; on in the Default profile since the lab's series of 5 December 2026: the work outside the AI and
the whole tick faster on the base game's 1470 save and Ante Bellum 1597, after a faster year on Anbennar 1444
([measurements](measurements.md)). On in the M&T 3.0
profile since 11 December 2026: its check passed on Meiou and Taxes 1360 and 1570, and with the module switched off
and on every 5 days inside 8 games of 181 days from 1570 the tick's work was faster (−1.4 %, at most −0.85 %).

The template's start `0x1798A0` allocates the work data and,
for each of the machine's threads − 1 tasks, a few heap objects, a lock of the
one short-task queue and a signal, whatever the work; the tasks and the waiting
caller then claim one index at a time with `lock xadd` on one counter. The
lab's probe (`parfor_probe`) found the daily loop at `0x424462` (a country's
opinion cache, about 1 900 items of 0.26 µs) called some 22 000 times a year on
Anbennar: 15 µs of dispatch and 205 µs of the caller's wait per call for about
490 µs of item work across 7 threads.

The module hooks the start and the wait. A loop of behaviour 2 with an item
function, no end function and no work data yet, started on the daily tick's
thread and not from inside one of the pool's own loops, runs inside the start:

- inline on the caller when its call site's items, measured so far, take less
  than 4 µs in all (about one wake-up of the workers);
- else on the pool (`parfor_pool_core.hpp`): the process mask's CPUs − 1
  threads, created on the first loop, which spin 30 µs after a loop and then
  park on `WaitOnAddress`. The caller publishes the job and starts on the items
  at once; each thread claims a chunk of consecutive indices with one
  compare-and-swap on the job's state (its generation and next index), aiming
  at 3 µs of work a claim, at most a quarter of an even share and at most 64.
  A call site not measured yet gets one index a claim, as the game.

The caller returns once every claimed index has finished: a worker that wakes
late finds the job closed and touches none of it, and nothing is allocated.
The work set keeps no work data, so the wait returns at once for it (the
game's would read the work data). Other loops, loops inside items and other
threads stay with the game's pool.

Every index runs exactly once with the game's item function and index and an
abort flag of the job, inside the caller's random-draw guard (`0x1FD10C4`). A
thread runs ascending indices, contiguous within a chunk: an assignment the
game's own claim can produce, and its multiplayer relies on loops whose
results do not depend on it (task counts differ between machines). An item
that sets the abort flag stops the claims; the caller still waits for the
claimed items. The check counts each index's runs (`"verify"` every loop,
`"on"` every 64th) and leaves later loops to the game after a difference.
`parfor_pool.tsv` and `parfor_pool_sites.tsv` (per call site: calls, inline
and pooled, items, chunks, chunks run by workers, ns per item) every 5 s.

### favors_scan (simulation, prototype)

Off by default; on in the Default profile: the lab's series of 5–6 December 2026 show the monthly loop's own time on
the main thread faster on Anbennar 1444, Ante Bellum 1444 and base 1470, and its guard of 9 December 2026 the tick's
work not slower on the same three saves ([measurements](measurements.md)). Not in `mt3`: no series ran there.

Once a month the game runs `0x2F99E0` for every country in a
parallel loop (`0x77EE90`, called only by the monthly update `0x75D690`; its
body only calls `0x2F99E0`). For a live country (self) the function walks
the game state's whole country list (+0x1D08, count +0x1D14), tests each
country for being live (tag valid, type not 7, id not the rebels', pirates'
or natives', owned provinces not 0), and for each live other one scans
self's war list (+0x1548) and rival list (+0x2248, a linked list) before it
writes favors (+0x20) of other's status row toward self (+0x1510, 0x48 bytes
per id): 0 for self, a country at war with self or a rival, else the row plus
self's gain toward other (+0x9980) in 32 bits, clamped to 0..100,000. That is
countries × (countries + wars + rivals) every month, on the workers.

Every call of the loop writes only favors fields, so which countries are
live, their ids, lists and gains are the same for the whole loop. The module
hooks the loop: before it starts, the main thread lists the live countries
(pointer and id, in the game state's order); a list with an id outside
0..8191 is not made, and then the loop is the game's. The innermost hook of
`0x2F99E0` does, with a list, the game's tests on self, marks self's wars and
rivals in two thread-local bit tables, walks only the listed countries with
one bit test each for war and rival, writes what the game would, and clears
the bits again. A call outside the loop runs the game's function.

The check computes every value the module would write, runs the game's
function, and compares each row the game wrote with it. `"verify"` checks
every call, `"on"` every 64th; after a difference the module leaves every
call to the game for good and logs once. `favors_scan.tsv` every 5 s: calls,
calls the module did, calls outside the loop, calls checked, differing rows,
calls left to the game, loops left to the game. The unit test runs the
module's walk against the game's loop written out from `0x2F99E0`, on random
worlds with dead and special countries, shared ids, out-of-range war entries
and gains that wrap.

### trade_power_skip (simulation, prototype)

Off by default; on in the Default and `mt3` profiles since the lab's series of 5 December 2026
([measurements](measurements.md)).

Once a day a province's daily update `0x9F52E0` (main thread) calls `0xA21650`, which stores `0xA20CA0(province)` into
`+0x890`; `0xA21650` asks for no description, so `0xA20CA0` builds no strings. It returns 0 when the trade node
(`+0xE8`) is null or its virtual `+0x40` is false, or the controller's (`+0x470`, through the country table `+0x118`
of the country database) technology byte (`+0x2440`, `+0x79`) is 0. Otherwise it reads the trade company byte (`+0x40`
of the entry `0xB3BE30(+0x8A8, owner +0x468)` finds, when `+0x958` bit 2 is set), province modifier keys `0xF` and
`0x10` (`+0x998`), the controller's country modifier key `0x11` (country `+0x28C0`), autonomy key `0x10` (`+0x2438`),
three static modifier transformers and a define, and combines them in integer arithmetic.

The modifier blocks have a closed writer list: the province's block is written by `0x9F9500` (its move `0x9F95D0` and
calculation `0x960330` have no other caller) and by `0xA2B850` (its cache reset, from 0x9DCC10 and the load's
`0x7760B0`); the country's by `0x327DC0` (the one caller of `0x93D130`) and `0x329230` (its cache reset, the same two
callers). The transformers and the define do not change within a session. So the module keeps, per province id, the
power the game stored with its key: the node, the controller's country, the trade company byte (read live, as
`0xA20CA0` reads them), a counter per province and one per country that go up before and after `0x9F9500` and
`0x327DC0` (odd while one runs), and a generation that goes up around both cache resets and at a session
change. A call with the same key stores the memo's power; any other call runs the game's function and takes a new
memo only when no counter moved during it. The early zero by the node or the technology is left to the game.

The recalculation's hook is innermost (Anvil 1.28.0); the four writers' hooks are plain (`0x9F9500` and `0x327DC0`
are hooked by other modules too). `"verify"` runs the game's function for every call the module would answer and
compares what it stored. `"on"` does that for every 64th answer and goes back to the game's code for good after a
mismatch. `trade_power_skip.tsv` gets the counters every 5 s and at exit. `trade_power_skip_core.hpp` holds the key
and the memo; its test runs them against a model of `0xA20CA0` on random worlds whose blocks change only inside
counted recalculations (some of them while a province's power is computed) and whose node, controller, technology
and trade company change freely.

### cannon_merge (simulation)

Off by default; the PR that adds it proposes it for the Default profile; M&T 3.0 does not take it (below).

**What it solves.** The monthly country ranking (`0x763470`) scores every country, and the diplomatic score
(`0x3BC640`) counts every fleet's cannons with `0xD54600` (the AI's naval barrage test `0x4038C0` calls it too).
For each ship `0xD54600` builds a modifier list: the drill modifier (`0xAE7230`: a list that is not dense, 8 entries
inline), the mercenary company's and the admiral's modifiers, then all of the country's cached modifiers (the merge
`0x8EA420` called at `0xD54700`, hundreds of entries), then the flagship's. The ship's cannon read (`0xAEBEB0`,
called with no description) then reads eight ids of that list, `0x15B`, `0x15C`, `0x1FA`, `0x201`–`0x204` and
`0x23F` (the dense slot, else the first entry with the id), and the list is freed before the next ship. So each
ship's list takes every country entry, is searched for each of them and grows several times, and the read then
scans it for the eight ids.

**What the module does.** It redirects the call at `0xD54700`. It collects the country's entries with the eight ids,
in the list's order and with the value the game's merge adds for each (a dense country list gives the value of the
id's slot), and hands the next merge in the chain (Bellows' `modifier_merge` or the game's `0x8EA420`) a list of only
those entries. Every operation the game's merge does on an entry with one of the ids is then the same, in the same
order, so each id's value in the ship's list is the game's; the other entries only add ids the read never looks at
(`cannon_merge_core.hpp`). It leaves the call to the whole merge when one of the eight ids has a value object in
the definitions table (`+0x40` of the id's 0x60-byte entry: `0xAEBEB0` hands that object the whole list), when the
ship's list is dense with fewer than `0x286` entries (an appended entry then lands in a static id's slot), and when
the country list has more than 32 matching entries or none. `0xD54600` up to the read and the whole read are pinned
by their bytes, so a build where either reads or passes anything else does not load the module.

**How it is checked.** `cannon_merge_check` (and every 1024th call in `"on"`): the game's merge of the whole list
runs on the ship's list, the module's on a copy, and the eight values the read takes are compared; the game's list
stays, and in `"on"` a difference turns the module off. The unit test compares the eight values after the whole
merge and after the module's on 20,000 random ship and country lists (dense and not, repeated ids, the flagship's
merge after it), and shows the cases the module refuses.

**Where a gain is expected.** Every set, growing with the number of ships and of country modifiers: late saves,
big navies, mods with many modifiers. The ranking runs on the first of each month.

**Card (targets chosen before the runs).**

| Profile | Saves | Target (condition 2) | Condition 3 | n |
| --- | --- | --- | --- | --- |
| `default` | base game `ladder_base_1820_1_1`, Anbennar `ladder_anb_1700_1_1`, Ante Bellum `ladder_ab_1710_1_1` | the tick of each month's first day (the day the ranking runs) in `tick_profile_days.tsv`, summed over the 62-day stretch after the first day; lower | the work bench's whole tick over the stretch, at most 2 % slower | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 `ladder_mt_1570_1_1` | the same | the same | 4 per arm |

Condition 1: `cannon_merge_check` over the same stretches finds 0 differences on each save. `monthly_probe` is not
the target: it times the modifier merges itself, the calls the module changes.

M&T 3.0 does not take it: on `ladder_mt_1570_1_1` the check found 0 differences, but the target was not shown faster
(90 % interval −2.2 % to +4.2 %). The save makes about 4,750 of the module's calls in the 62 days, a gain of about
0.2 % of the target, too small for 4 runs per arm to show.

### army_power_memo (simulation, prototype)

Off by default, on in the Default and M&T 3.0 profiles: it gives the game's sums, and the whole tick is not slower
on any of the four saves measured ([measurements](measurements.md)).

**What it solves.** The serial daily country phase (`0x75B0D0`) runs every country's daily update (`0x2EE280`) in
turn on the main thread. Each update asks its country's army strength sum (`0x93C790` on country `+0x28C0`, called
at `0x2EE4E6`; it writes the country's `+0x6E00`): for every army, `0xD46800` sums its regiments' strength
(`0xAE0F00`), which reads the regiment, its type, the country's technology, its modifier list, its special units and
the army's leader and company. Nothing in it writes the game's state, and the game already calls it from its worker
threads during the AI stage. On the main thread it runs once per country and day, one country after another.

**What the module does.** A mid-hook at `0x75B1F3` (after the unit manager's update, before the country loop) walks
the countries that have units on its own pool (`parfor_pool_core.hpp`, at most 7 workers; fewer than 16 such
countries and it does nothing that day). For each country a worker keeps every word the sum reads
(`army_power_memo_core.hpp`, `Walk`: the country's tag word, technology words, the whole modifier list with its
dense word, the special units and hired entries, each army's leader, company and condottieri words, and each regiment's type,
strength, drill, unit, category (`+0x60`) and used category) and then runs the game's `0x93C790` on that country. The workers run with
the main thread's MXCSR and the DLC override byte of its thread block, inside the game's parallel-loop state (a
random draw there is the game's own error, as in its parallel loops). A country the walk refuses gets no sum: the
calculating state set, a regiment whose unit is not its army, a tag that does not lead back to the country, the
rebel tag, or a list or unit count above the walk's bounds.

A call of `0x93C790` on the main thread, while the day's sums are kept, for a country with a sum, is answered with
that sum when the day's other inputs (date, rebel tag index, MXCSR, DLC override byte) are the same and the same walk
over live memory finds every kept word unchanged. There is no hash: any difference runs the game's function. Calls
on other threads, and every call after `0x75B0D0` returns, run the game's function too. The walk that records and
the walk that compares are one template with two sinks, so the words compared are the words recorded.

**How it is checked.** `army_power_memo_check` (and every 1024th answer in `"on"`): the game's function runs as well
and its sum is compared with the kept one; the game's sum is returned, and in `"on"` a difference turns the module
off for the session. `army_power_memo.tsv` counts the days, the countries walked, the sums kept and refused, the
requests, answers (hits), misses (an input changed), countries without a sum, checks and differences. The unit test
builds a country with armies, regiments, a navy, special units and a modifier list, records it, and shows that
changing any one of about 25 inputs makes the compare fail and restoring it makes it pass, that words the sum does
not read (morale, a navy's company) do not matter, and the cases the walk refuses.

**Where a gain is expected.** Every set with the AI on, growing with the number of countries with armies and of
regiments: late saves and large mods. The main thread's serial sum becomes a compare of the same words, and the
sums themselves move to the workers while the main thread waits for them only once a day.

### same_federation (simulation, prototype)

`0x373DC0` answers whether a country and the country of a tag are in the same federation. A country's federation
object (`+0x9A78`, null outside a federation) holds a shared pointer whose object (`+0x48`) stands for the federation.
The game copies that shared pointer for the country and, when it is not null, for the tag's country (the country
database's list `+0x118`, indexed by the tag's bits 32-47; a country without a federation object gives null), each
copy a locked increment and decrement of the control block's counts, and compares the two objects. Members of one
federation share one control block, so on the pool's threads every test of a member writes the same cache line.

The module reads the same two pointers and compares them without the copies (`same_federation_core.hpp`): the
answer is the game's. A country without a federation object answers false at once, as the game does. A tag whose
index is negative or whose country slot is empty, and a null country database, go to the game's function. The
reads are the ones the game's copies make; no other code is skipped.

One innermost hook (Anvil 1.28.0). `"verify"` never answers: the game's function runs and its answer is compared
with the module's; `same_federation.tsv` gets the counters every 5 s and at exit. `"on"` counts nothing: a shared
counter on this function would cost about what the module saves. `same_federation_core.hpp` and its test hold the
comparison against a model of the game's steps.

### building_modifier_share (simulation, prototype)

`0x95DCC0`, called by a province's recalculation `0x960330`, adds each active building's modifier to the province's
sum. For every building it allocates a 0x150-byte modifier, copies the building's default (`+0x70`) or variant
(`+0x1E0`) modifier into it with the copy constructor `0x1EE0F0` (its name, entries and picture strings, each a
heap block), merges the building's extra modifier (`+0x350`, scale 1000) into the copy when the province qualifies,
and hands the copy to `0x8EA610`. That wraps it in a `shared_ptr` (a 0x18-byte control block), appends it to the
sum's owned list (`+0xA8`) and adds its entries with `0x8EA420`, which also records the copy's address in the sum's
list of added modifiers. The province's previous sum, destroyed at the next recalculation, frees it all again. In
the lab's probe of a 1512 Meiou and Taxes save `0x95DCC0` took 6.3 % of the main thread's daily tick, and the
recalculation is repeated on the 1st of every month.

The copy depends only on the building's modifiers, which nothing changes after loading: the same source and extra
modifier always give the same copy. The module redirects six call sites of `0x95DCC0`. The two allocations hand
out a per-thread placeholder; the two copy constructors and the merge only record their source on it; the add takes
this thread's copy for that pair, made once by the game's own allocation, copy constructor and merge, appends a
`shared_ptr` to it to the owned list (one more use on a control block of the game's own kind, its vtable read from
`0x8EA610`) and calls `0x8EA420` with it, as `0x8EA610` does. The sum's two lists then hold the shared copy's
address instead of a fresh copy's, with the same values. The cache is per thread and holds one use of each copy;
use counts change with interlocked operations, since a sum holding a copy can be destroyed on another thread. An
add whose copy the module did not see made goes to the game. The placeholder never reaches the game: a copy, merge
or add on it that the module did not expect ends the process with `__fastfail` rather than let the game read an
empty object. If the cache cannot take a copy (out of memory), the add makes the copy with the game's own steps.

A save loaded or left (the session event) bumps a generation, and each thread drops its cache at its next add,
releasing the cache's use of each copy; a copy no sum holds any more stays allocated (a few hundred bytes per pair
and thread, once per session). In `"on"` the adds are counted per thread and added to the totals every 1024 adds,
so the module adds no shared write per building.

`"verify"` takes the same path for the sum but lets the game allocate and copy as always: the add puts the shared
copy into the sum, compares the game's fresh copy with it field by field (flags, name, added list, entries, owned
list size and the graphical fields), and leaves the fresh copy to the caller, which deletes it.
`building_modifier_share.tsv` gets the counters every 5 s and at exit. The module and `province_modifier_heap`
combine: the cached copies come from whatever allocator the game's own call uses at that moment, and are freed, if
ever, through the same ownership test.

### rebel_pick_memo (simulation, prototype)

A province's rebel faction step `0xA255D0` asks `0xA93950` (through the call at `0xA257F0`) for its most likely
rebel type: for every type, the spawn chance times the factor of each modifier block whose triggers all hold on a
scope of the province; the first highest wins. Every add or remove of a province modifier runs that step. Meiou and
Taxes' census on 2 January adds up to 99 modifiers to every province in one script loop, so the walk over every
rebel type's triggers runs after each add, on a province where little or nothing it reads has changed. In the lab's
probe of a 1512 Meiou and Taxes save, `0xA255D0` took 19.5 % of 2 January.

The module answers a repeated ask with the previous answer only under the three conditions below
(`rebel_pick_memo_core.hpp`). What they prove, and what rests on an audit, is listed after them.

1. **The trees.** At the first ask, the module walks every trigger of every type's modifier blocks and tells the
   kinds apart by their evaluate (vtable `+0x30`): AND, OR and NOT (`0xB98200`, `0xB985B0`, `0xB98910`)
   keep the scope; `check_variable` and `is_variable_equal` (`0xCA45A0`, `0xCA4F40`) read script variables by name
   (`+0x68`, and `+0x88` when its size at `+0x98` is not 0); `has_province_modifier` (`0xC50340`) tests one
   modifier (`+0x68`). Such a test on the province itself (no scope bit at `+0x60` but the first, the empty tag at
   `+0x48`, no saved event target at `+0x54`, and only AND/OR/NOT above it) goes into the witness. Inside any other
   trigger with children, or on another scope, its variable name or modifier goes into an "elsewhere" set. Every
   other trigger kind must be on the audited list (below). One kind off the list leaves the trees unaudited, and
   `"on"` then never answers (fail closed); `rebel_pick_memo_trees.tsv` lists such kinds by evaluate.
2. **The loop bodies.** The module hooks the six loop effects over provinces (every province, owned provinces,
   province group, continent, trade node member, region: `0x6783E0`, `0x631450` and four more in `symbols.toml`).
   Each entry and exit starts a new span on that thread, so an answer is never reused across a loop boundary. At a
   loop's first entry its effect tree is walked once and the verdict kept per effect: the body is proven when every
   effect in it is a block (`0x5ED800`), an if with its else_if (`+0xF0`) and else (`+0xB8`) (`0xDD6570`), one of
   the hooked loops, one of the five variable writes or the export (`0x663200` … `0x664740`, `0x6A6F00`), or an add
   or remove of a province modifier (`0x60C230`, `0x60FEE0`), and no written name or modifier is in the "elsewhere"
   set. Any other effect refuses the body; its execute is recorded in the report.
3. **The witness.** With each answer the module keeps the witness variables' presence and values (read from the
   province's variable map as the game reads them) and the witness modifiers' presence (the game's own
   `has_province_modifier` evaluate called on a scope that holds only the province). A later ask for the same
   province, in the same span, with an equal witness, gets the kept answer. Eight entries per thread, by province.

The memo answers only on the main thread and only while the game's random log is off (the call's third argument
then also matters, and the log's lines would differ).

**What is proven, and what rests on the audit.** Between two asks inside one span on one province, a proven body
can only write script variables (none that the trees read on another scope), add or remove province modifiers
(none that the trees test on another scope), and run each add's own steps:

- the list insert `0x9F9DE0`;
- the faction step `0xA255D0` (which may move the province to another faction, change its faction id at `+0x138`,
  or create a faction through `0x76C1A0`);
- the province's modifier recalculation `0x9F9500` (which rewrites its modifier block and the values fed by it).

The witness covers what the variable and `has_province_modifier` tests read on the province. Everything else the
pick reads is not compared at the ask, and needs an argument that none of the above changes it:

| Input | What a step changes there | Status |
|---|---|---|
| Other trigger kinds of the trees | the modifier block (`0x9F9500`); the faction id and lists (`0xA255D0`) | Fail closed: only kinds on the audited list count, each pinned in `plugin/symbols.toml` with what its evaluate reads. The list is empty in this version, so `"on"` never answers yet. |
| The controller test at `0xA939DB`: with the rebels controlling the province, the pick reads the faction at `+0x138` | the faction step can change `+0x138` | Open: needs either a refusal while the rebels control the province, or an argument for it. |
| The per-type call of `0xA91470` at `0xA93C8E`: reads the province, its culture and religion, and evaluates one more trigger through its vtable `+0x30`; that trigger is not part of the walk | depends on that trigger | Open: the walk should take that trigger in too. |
| The faction's `+0x10`, copied into the scope at `0xA93C9C` | the faction step | Covered by the audit: no audited kind may read it. |

`"verify"` compares every would-be answer with the game's pick, so it catches a wrong answer from any of these inputs
on the saves it runs, but it proves nothing about saves it has not run. `"on"` checks only every 256th answer, so
it answers only on audited trees.

`"verify"` takes every would-be answer to the game as well and compares the type, in proven and unproven loops
alike (so the report shows how often an unproven loop would have been answered right, and which effects refused
it). `"on"` answers only in proven loops, still compares every 256th answer, and turns itself off for good at the
first difference. `rebel_pick_memo.tsv` gets the counters every 5 s and at exit, `rebel_pick_memo_trees.tsv` what
the trees read (witness names, the counts of the audited and the unaudited trigger kinds by evaluate) and each
loop's verdict. A loop that unwinds closes its span (a guard object), and a save loaded or left closes every span
and every kept answer (the session event).

Off in every profile, Default and `mt3` included. In this version `"on"` answers nothing, because the audited
list of trigger kinds is empty, so a profile entry would only add the hooks. Missing before it can join `mt3`:

- the audit of the 58 other trigger kinds that Meiou and Taxes 3.0's rebel trees use, pinned in `symbols.toml`;
- the two open inputs of the table above;
- a proof that follows a scripted effect's call (`0xDD2D40`) into its body, which the census mostly runs through;
- a series on the 2 January tick.

The verify runs on Meiou and Taxes 1512 and 1360 (1 January to 1 April) compared 15,515 and 15,344 would-be answers,
in proven and unproven loops, and found 0 differences. Proven loops alone would have answered about 2,600 picks on
1512, about 0.14 s of 2 January.

Default is not a target even then. The pattern the module pays for is a loop body with many province modifier adds,
and only Meiou and Taxes 3.0 has it. Counting the `add_province_modifier` statements in each loop body's own
statement run, Meiou and Taxes 3.0 has five bodies with 99 each (census, start-up, init). The base game, Anbennar
and Europa Expanded have at most 5 per body.

### main_affinity (simulation)

Off by default; on in the Default and `mt3` profiles since 11 December 2026. At the start of its main loop (`0x14C2D00`) the game pins
its main thread with eu4.exe's only call of `SetThreadAffinityMask`
(`0x14C2DB4`): with `n ≥ 2` CPUs in the process mask, the
`(n / 2 + 1)`-th of them counted from CPU 0 (a 32-bit shift, so CPU 31 and
above get a wrong mask; no 1.37.5 player has 61 CPUs in one group). Windows
numbers an Intel hybrid CPU's performance cores and their second threads
first, so with the whole machine in the mask the pick lands in the middle: on
8 performance and 16 efficiency cores (32 CPUs) it is CPU 16, the first
efficiency core, which then runs the daily tick's serial part.

The module replaces eu4.exe's import of `SetThreadAffinityMask`. The first
call for the calling thread whose mask is the game's pick for the current
process mask is the pin (one per process). The module lists the CPUs of the
thread's processor group (`GetThreadGroupAffinity`) with their level-3 cache
sizes (`GetLogicalProcessorInformationEx`, `RelationCache`, level 3) and
efficiency classes (`GetSystemCpuSetInformation`), and narrows the mask in
two steps:

1. Largest cache. When the mask's CPUs sit behind caches of different sizes,
   it keeps the CPUs of the largest one. That is an AMD part with one
   stacked-cache die (96 MB on die 0, 32 MB on die 1). The cache comes first
   because such a part may give its higher-clocked small-cache die the
   higher efficiency class. Equal caches, and a CPU whose size is unknown
   (low-power efficiency cores without a level-3 cache), narrow nothing.
2. Top class. Among those CPUs it keeps the ones of the top efficiency
   class: the performance cores of a hybrid CPU, which share one cache.

When the game's CPU is one of the narrowed CPUs, or nothing was narrowed, it
passes the game's mask unchanged, so the call is the game's; the same when a
CPU of the mask is missing from the list. Otherwise it passes the CPU the
game's rule picks among the narrowed CPUs. With the whole machine in the
mask: on 8 + 16 cores the game's CPU 16 (an efficiency core) becomes CPU 8,
as the game picks on an 8-core, 16-thread CPU; on 4 + 8 cores CPU 8 becomes
CPU 4; on 6 + 8 cores the game's CPU 10 is already a performance thread and
stays; on 16 stacked-cache cores (32 CPUs) CPU 16 on the smaller die becomes
CPU 8, and on 12 cores (24 CPUs) CPU 12 becomes CPU 6. With one class and one
cache size in the mask (every symmetric CPU, and masks of performance cores
only, such as the lab's `1-7` and `0-15`) the call is the game's. Every other
call goes through as it is. `"verify"` always passes the game's mask and logs
what `"on"` would use. The log names the process mask, the game's CPU and the
chosen one. Thread placement changes no result.

`main_affinity_core.hpp` holds the rule, the choice and the CPU list; its test
covers the lab's masks, 8 + 16, 6 + 8 and 4 + 8 core hybrids, three classes
with low-power cores, a symmetric 8-core CPU, stacked-cache parts (also one
whose small-cache die reports the higher class), equal and unknown caches and
incomplete information, and prints this machine's choices.

On an i9-13900KF (8 + 16 cores) with the game on every CPU (0xFFFFFFFF, as a
player without an affinity tool has it), the main thread runs on CPU 16 without
the module and on CPU 8 with it. Over 60 days with a fixed seed, 4 interleaved
games per arm on each save, every game of a save ended on the same random-draw
count and the tick's work was at least 42.5 % less on the base game (1719),
39.4 % on Ante Bellum (1710) and 42.5 % on Anbennar (1700); on Meiou and Taxes
3.0 (1570), whose games differ a little in their draws even within one arm, it
was at least 36.7 % less ([measurements](measurements.md)). A fixed seed runs
the AI on the main thread too. Without it, with the AI on the worker threads as
a player has it, the base game's median was 9.4 % less over 4 games per arm,
which play different days; that shows the module is not slower there, not that
it is faster. Where the game's pin already lands on a performance core the
module keeps the game's call and the gain is 0.

A stacked-cache part is not measured; the lab has none.

### unit_name_index (simulation, prototype)

`0x2CE9D0` makes the name of a country's new army or navy unit. It tries the names of the country's list (army
`+0x1140`, navy `+0x1158`, with `$PROVINCE$` replaced), then, once every one is taken, numbered names (the `ORDER`
key with an ordinal 1, 2, 3, ...). For every candidate it walks the country's whole unit list (head at `+0xD18`; a
node holds the unit at `+0x0` and the next node at `+0x10`), asks each unit for its name (virtual `+0x40`) and
compares it with the candidate: `0x2CEB63` for a name of the list, `0x2CED71` for a numbered name. A country with
N units whose numbered names are taken up to k pays k walks of N units for one new unit. In the lab's sample of a
1719 save with a played Russia of about 2,000 regiments, this was most of the daily serial province loop
(`0x9F52E0` → `0x251690` → `0x251DF0` → `0x2CE9D0`); AI countries of a few hundred regiments barely reach it.

`"on"` replaces the two walks (`replace_block`). The first walk of a call is the plain walk, so a call that takes
its first candidate reads no more names than the game. The second walk of a call reads every unit's name once, in
list order and through the same virtual call, into a hash set that maps a name to the first node holding it
(reserved to the largest list read before on the thread); that walk and every later one of the same call answer
from the set, and leave the registers as the game's walk leaves them for the same answer (the node in `rbx`, the
exit the game's branch takes). A hook on `0x2CE9D0` starts every call without a set, so nothing is kept between
calls: units created, renamed or removed between two calls need no invalidation, and within a call the game
changes no unit. The set is emptied before the call returns, while its keys (views of the units' names) are
valid, and each key keeps its text's hash, so the table never reads a name again to place it: a first build
without either crashed inside the table on Russia 1719 (MSVC's `clear()` of a small set in a table grown for a
large one hashes every key, and the views from an earlier call pointed at units since removed or renamed). If the
set or the module's per-thread state cannot be allocated, the plain walk answers; nothing
the module runs throws into the game's frames. The set, the walk and the check's logic are in
`unit_name_index_core.hpp`, tested in `tests/test_unit_name_index.cpp` on lists laid out as the game's (duplicate
names, the empty name, an empty list, names on both sides of the 16-byte inline limit, UTF-8, CJK and Latin-1
bytes, case-only differences, random lists, and emptying a set whose units were renamed or freed).

`"verify"` replaces nothing: mid hooks at the two walks' starts record whether the set finds the candidate, and
the game's own walk runs. What the game does next tells what its walk found: after a found candidate it tries
another one, so another walk follows; after a free one `0x2CE9D0` returns. A walk whose answer differs is a
mismatch; a numbered candidate equal to the key string at `[rbp-0x51]` is not checked, since the game returns
either way. The check also compares the set with the plain walk that `"on"` uses for a call's first walk (found
or not, and the first node). `unit_name_index.tsv` gets the calls entered and returned, the walks, the walks
answered from a set, the sets built and failed, the units read into the sets, the units the plain walks read, the
most walks of one call, the walks checked and the mismatches, every 5 s and at exit.

**Card (targets chosen before the runs).** The target was sized for Default: the saves of the M&T 3.0, Ante
Bellum and Anbennar profiles have no country above about 1,250 units, where the walks stay short, so there the
target is reported and the whole tick decides. M&T 3.0 was added once the rule became "on when exact and not
slower" (CONTRIBUTING.md).

| Profile | Saves | Target (condition 2) | Condition 3 | n |
| --- | --- | --- | --- | --- |
| `default` | the base game's Russia save of 17 March 1719 (a multiplayer save, about 2,000 regiments), `ladder_base_1795_1_1` | the `tick_profile` segments from `0x75B414` (the daily serial province loop that calls `0x2CE9D0`) per ticked day; lower | the whole tick per day at most 2 % slower on those two and on `ladder_base_1720_1_1`, `ladder_anb_1700_1_1` and `ladder_ab_1710_1_1` | 4 interleaved runs per arm per save |
| `mt3` (added after the Default series) | `ladder_mt_1570_1_1` | as for `default`; little work there, reported | the tick's work on the lab's work bench (serial AI, a fixed `-seed`, the AI tie-break) at most 2 % slower | 6 interleaved runs per arm |

Condition 1: `"verify"` with Default's modules found 0 mismatches on each of the five saves (Russia 1719 over 16
days, the others over 2 months): 4,922, 5,199, 2,254, 1,181 and 1,120 walks checked.

**In the Default profile** since the series of 6 and 7 December 2026 (measurements, "Module by module"), each
arm Default's modules of Bellows `4d495db` under Custom, the other arm the same plus this module:

- Russia 1719, 76 days: the target fell from 21.7 to 6.2 ms per day (faster, at most −70 %), the whole tick from
  245 to 223 ms per day (not slower, at most +1.5 %).
- 1795, 181 days: the whole tick faster (at most −0.7 %). The target was not shown faster (90 % interval −2.9 % to
  +2.4 %): there the loop is 1.5 ms a day and the module answers about 6,000 walks in 181 days. At the observed
  −0.13 %, an interval that excludes 0 would take on the order of 1,700 runs per arm (the interval at n = 4 scaled
  by 1/√n), so no top-up was run.
- Ante Bellum 1710, 90 days: the whole tick not slower (at most +1.7 %).
- Anbennar 1700 and 1720: the runs with the parallel AI and no seed were bimodal in both arms, so the guard ran on
  the lab's work bench (serial AI, a fixed `-seed`, the AI tie-break, 62 days, the same random-draw count in every
  run): the main thread's work not slower on Anbennar (at most +0.1 %, n = 6 / 6) and on 1720 (at most +1.9 %,
  n = 22 / 22 after two top-ups).

**In the M&T 3.0 profile** since the series of 9 December 2026 on `ladder_mt_1570_1_1` (58 days, 6 January to
4 March 1570), each arm the `mt3` profile's modules and values of Bellows `da8161d` under Custom, the other arm
the same plus this module, on the work bench: `"verify"` found 0 mismatches in 440 walks; the tick's work was
faster (7,617 → 7,552 ms, at most −0.09 %); the target, about 1.9 ms a day, was not slower (at most +1.1 %). The
random-draw count differed between runs of both arms alike (by up to 12 draws, also between runs without the
module), so it does not come from this module, whose check found no difference.

`cannon_merge` joined Default after these series, so neither arm had it. The series stand for today's Default
because the two modules share no code path: `cannon_merge` changes the monthly ranking's fleet cannon count
(`0xD54600`, from ships' and the country's modifiers), this module the naming of new units (`0x2CE9D0`, from the
units' names).

### modifier_add_calc_once (simulation, prototype)

**What the game does.** `0x60C230`, the add-province-modifier effect, ends in province scope with three calls on the
same province:

1. `0x9F9DE0` (at `0x60C5B8`) adds the timed modifier to the province's list and ends with the province's modifier
   recalculation `0x9F9500` (`0x9F9F56`). Its two early exits add nothing and do not recalculate.
2. `0xA255D0` (at `0x60C5C5`) sets the province's rebel faction. It writes the province's faction id (`+0x81C`), the
   factions' province lists, the id counter and, when it creates a faction, one draw of the random generator.
3. `0x9F9500` (at `0x60C5CD`) recalculates the province's modifiers again.

`0x9F9500` rebuilds the block at `province + 0x988` (0x2468 bytes) from the province's fields, its owner's and
controller's country modifier blocks and the static databases. It reads none of what step 2 writes, so step 3
writes a block equal to the one step 1 left; only the heap addresses of its arrays differ.

**How.** Hooks of the entries of `0x9F9500` and `0x327DC0` (a country's modifier recalculation) count, per thread,
the recalculations that start, and keep the province of the last province recalculation. A redirect of the call at
`0x60C5B8` notes the counts before step 1; after it, it keeps a record `{province, counts}` when exactly one
province recalculation ran inside step 1, on this province, and no country recalculation, and clears the record
otherwise. A redirect of the call at `0x60C5CD` consumes the record: when it names this province and neither count
moved since, the call is left out; otherwise the game's call runs. A recalculation of any province or country
between steps 1 and 3 (from a deeper path of step 2, say) therefore keeps step 3. `modifier_add_calc_once_core.hpp`
holds the guard and its test.

**Threads.** The effect runs on the main thread, and the counts and the record are the thread's own. [H] Another
thread recalculating the same province between steps 1 and 3 would not be seen; that would already be a race in the
game itself.

**Check.** `verify` never leaves the call out: where the module would, it takes a digest of the block, runs the
game's call, takes it again and compares. The digest reads values, not addresses: for each of the block's 26
modifier objects (`+0x10`, `+0xD8`, 21 from `+0x1B8` every 0x178 bytes, `+0x2090`, `+0x2150`, `+0x22C8`) its flag
byte `+0x10`, the number of copies it owns (`+0xA8`..`+0xB0`, 16-byte entries), its list of added modifiers
(`+0x38`..`+0x40`) and its element array (data `+0x58`, count `+0x64`) as (id, value) pairs in order; then the state
`+0x0` and the fields `+0x2440` to `+0x2460`. In the added list a database modifier keeps its address, which is the
same in every recalculation, and a copy the object owns (`0x95DCC0` makes one per building each time, or
`building_modifier_share` hands out its shared one) counts by its place in the owned list. The first 16
differences are logged with the province id and the block offset of the first part that differs. The counters
(mode, calls at `0x60C5CD`, left out, run, comparisons, differences) go to `modifier_add_calc_once.tsv` every 5 s and
at exit. Not compared: the other contents of the modifier objects (names, pictures), which step 3 rebuilds from the
same databases.

**Size.** On Meiou and Taxes 3.0 the effect runs often on 2 January (the yearly pulse adds many province modifiers):
the ticks of 1 and 2 January took 4.0 % less on a save of 1512. Elsewhere it hardly runs (28 calls in 62 days on the
base game's save of 1719). The module is in the Default and M&T 3.0 profiles because it gives the game's values and
the whole tick is not slower on any of the four saves measured ([measurements](measurements.md)).

### knowledge_index (simulation, prototype)

The refresh `0x93FE30` of a country S (from the daily country update, and from the owner change `0xA00270` when a
country loses its last province) runs a block for each other living country C of the root's list (`+0x1D08`,
count `+0x1D14`), except S itself, unset tags, kind 7 and the rebel, pirate and native tags. The block works on the
relation row S→C (`S + 0x1510 + C.index * 72`): first the pair update `0x94152D..0x941DC7`, then a walk over all
of C's provinces (`C + 0x1338`, count `+0x1344`) that leaves four bits in registers:

- `r15b`: a province of C has a culture (`+0x440`) of the group (`+0x88`) of S's primary culture;
- `cl`: S has a core on a province of C (S's tag among `+0x490..+0x498`);
- `r9b`: S has a claim on a province of C (`+0x4C0`);
- `r8b`: a colonial claim: an overseas province of C next to a province of S or of a subject of S (the top
  overlord `0x3D7C00`, the distance test `0x9FABE0` twice, the neighbour test `0xA1D330`, the papal grants).

At `0x941FD7` the game writes `row+0x45 = (old & 0xA3) | bits` from those registers and goes on.

**Writers.** A scan of every instruction of `eu4.exe` that writes a province's `+0x440`, `+0x468`, `+0x490..+0x498`
or `+0x4C0`, and of the functions that own them (29.11.2026):

- culture `+0x440`: the province constructor, the save reader and `0xA15C60`, the only setter;
- owner `+0x468`: the constructor, the province clear and `0xA00270`;
- cores and claims: the setters append to each country's lists of the provinces it has a core on (`+0x1378`) and
  a claim on (`+0x1390`), and the tag switch `0x763B70` rebuilds them from the provinces (`0x2CE550`). The lists
  can hold more than the provinces: the add-claim command (`0xE74424`) appends to `+0x1390` before it calls
  `0xA069C0`, which returns without writing `+0x4C0` on a province S has a core on (the permanent-claim command,
  `0xE74734`, does the same), and the lists are saved and read apart from the provinces, so a list entry outlives the
  session.
- the save reader `0x74B8A0` writes cultures without `0xA15C60`, and the game data setup `0x81AB20` (after a load,
  `0x5D0D7C`, and for a new game, `0x80B185`) refreshes every country (`0x777B80`) before the first frame, that
  is before anvil-game's session event.

**The bits.** The module gives the core and claim bits from the owners of the provinces in S's two lists, each
entry confirmed by the province itself as the walk reads it (S's 16-bit index among the cores `+0x490..+0x498`, or
in the claim list `+0x4C0`), and the refresh is the game's when the confirmed provinces are fewer than the owned
provinces that hold S's index, counted at each rebuild (a list that misses one); the culture bit from an index of the provinces by culture group; and the colony bit
from the countries that own a neighbour of a province of S or of any country whose overlord is S, evaluated
with the game's own functions above. The index is rebuilt once a game day, after `0xA15C60`, `0xA00270` or
`0x763B70` ran, after `0x74B8A0` and around `0x81AB20`, on a new session and when the province array moved;
reading it takes a shared lock. The subjects come from the whole country database, not the living-country list
`+0x1D08`: the refresh of every country in `0x75F110` (after a load, before the first frame) runs before that list
is rebuilt, and `0xA1D330` reads an owner's overlord whatever list the owner is on. A refresh
goes to the game while a save loads (`+0x74C8`), while `0xA00270`, `0xA15C60`, `0x763B70`, `0x74B8A0` or
`0x81AB20` run, inside another refresh, when S has no primary culture or capital or has the country index 0
(`0xA1D330` compares owner indexes without the tag's set byte, so an unowned province counts as such an S's), and
when S holds a papal colonial grant. A pair goes to the game when C has no capital and is not of kind 1, or when
its colonial region's index is not among the grants. An allocation that fails leaves the rest of the refresh to
the game. Otherwise the hook at `0x941DC7` puts the four bits in the registers and jumps to `0x941FD7`, so the
game writes the row itself.

**The pair update.** The pair update reads and writes much more than the row, but every branch of it is shut when:

- the embargo bit (bit 1 of `+0x46`) is clear in the row and in the reverse row C→S;
- the spy values (`+0x18`, int16) of both rows are below 100;
- C is not at war in S's war set (`+0x15B8`, with C's `+0x289B`), nor in S's lists `+0x1608`, `+0x1590`,
  `+0x1578`, `+0x17A0`, `+0x1668`, `+0x1560` or sets `+0x1720`, `+0x1738`, and S is not in C's `+0x17A0`;
- S and C are not in coalitions against the same country (`0x2C6370`, `+0x18F8`), the row's diplomacy object (`row+0`) holds C in none of
  its `+0x1A0`, `+0x1B8` and `+0x128` entries (`0xA69FF0`, `0xA6A1B0`, `0xA6ADE0`), and S's league (vtable slot
  `0x40` of `+0x1948`) is not active with C in the same league;
- the row's `+0x38` is before the year 2 and not below the date where `0xCFD70`'s 32-bit subtraction of
  43,800,000 wraps, `+0x25` is clear (`0xA758C0` is then false), bit 0 of
  `+0x45` is clear and the last war (`+0x34`) is after today or not after the start date (the truce update
  `0xA675B0` then changes nothing).

Then the update only sets `+0x1C` (16 bits) to 0 and clears bits 5 and 7 of `+0x45`. The module tests these at
`0x94152D`, does those two writes and jumps to the walk at `0x941DC7`. Nothing past the walk reads the stack the
pair update writes.

**The loop.** A mid hook costs many times a plain call, and two of them per pair (`0x94152D`, `0x941DC7`) cost
about as much as the pair update and walk they skipped. So in `"on"` one hook at the loop's head `0x941480`
(`rsi` = the element, also in `[rsp+0x60]`; `r14` = the end; reached only from the loop's entry and its back edge
`0x9420A8`) runs the elements in a row in C++:

- a C the head's filter skips (S's 16-bit index, an unset tag, kind 7, the rebel, pirate and native indexes read
  from the head's own globals) gets what `0x94205A` does: `0x35A470(S, C, C's tag, null)` and that answer in the bit
  of C's index in `S + 0x1B50`;
- a pair with a trivial update and known bits gets the update's two writes, `row+0x45` as `0x941FD7` writes it,
  the call `0x38B340(country of row+0x8, row+0x10, colony ? 0xFF : 0)` that `0x942020` makes when the claim bit
  (bit 2 of the old `+0x45`) differs from the new one, and then the same as a skipped C.

At the first element that is neither (a non-trivial update, unknown bits, a negative index, or an opinion target
it cannot find) the hook stores that element in `rsi` and `[rsp+0x60]` and returns, so the game runs it from the
head, with the pair and walk hooks as above; nothing has been written for it. After the last element the hook
leaves at `0x9420B1` with `r12 = 0` (what `0x9420AE` does); the code from there writes `rsi`, `r13`, `r14`, `r15`,
`rbx` and the loop's stack slots before it reads them. The order of the game's writes and calls per element is
kept.

**Checks.** `"verify"` lets the game run every element, walk and pair update of every refresh the module would
answer. At each element it compares whether the game's head sends it to a pair update with the module's filter,
and, for an element the loop hook would run, what the hook would leave against what the game left once it is done
with the element: the row's `+0x1C`, `+0x1D` and `+0x45`, the call of `0x38B340` (seen through a hook on it) with
its three arguments, and the word of `S + 0x1B50` changed in C's bit only;
it compares the four bits with the module's after each walk; for a pair update it would skip, it compares the row
and the reverse row with a copy on which it did the two writes, and every 8th time both countries whole.
`"on"` does this for every 256th refresh; after a difference in the bits every walk is the game's, after one
in a pair update every pair update, and after one in the filter the loop. `knowledge_index.tsv` every 5 s; `knowledge_index_core.hpp` and its test hold
what does not touch the game.

### threat_table (simulation, prototype)

**What it solves.** The AI stage `0x77D8A0` (a parallel loop over the countries' AI, `0xB0FA0`, called from the
daily update at `0x75BA6E`) asks how dangerous the units around a province are, millions of times a day. The
answer comes from `0x1998F0` (per unit, `0x198C70` and `0x102140` call it) and `0x199500` (per country). Each call
walks one bucket of the threat map (the global at `0x242BA00`: buckets of 16-byte entries at `+0`, a hash of the
units' stamps at `+0x30`, the map's date at `+0x70`), and for each entry checks its stamp in the hash, looks the
unit up by id (`0x14CF730`), reads the unit's owner and allegiance (a virtual call), decides the factor (0.5 for the
rebel, pirate and native tags, 0.75 otherwise), raises it to the entry's distance, scans the querier's enemy list,
and evaluates the unit's strength. `score_probe` found the inputs repeat within a day; the map is refreshed at
`0x75B543` (`0x1950E0`), before the stage.

**The table.** For each bucket the module keeps, once per stage and only when a query first reads it, the entries
whose stamp is valid, with the unit pointer, the date, the flag, the two powers of the factor the game can use (the
plain one and the reduced one for an enemy at war) and the unit's allegiance when it is a plain field: the getter
at vtable slot `0x138` is `0xD0120` (`+0xD0`), or `0x1A8D20` on an army whose byte `+0x227` is clear (then `0x1A8B00`
is false and the getter returns `+0xD0`). Every other allegiance is called live, in the game's order. A bucket is
built by the first thread that reads it (a compare-exchange on its state); other threads that reach it meanwhile
call the game's function. The querier's allegiance is read once per call. What changes the game's state or depends
on the querier stays live and in the game's order: the strength evaluation (vtable slot `0x8`, which fills a
per-thread cache), the enemy-list scan (`+0x1548`, count `+0x1554`), the relation (`+0x1510 + tag * 0x48 + 0x1C`)
and the trust test `0x197540`. Arithmetic is the game's, in float, in the same order (`threat_table_core.hpp`,
tested against a literal copy of both functions on random inputs, call order included).

**The memo.** When the query's strength evaluator is the game's per-thread cache (its slot `0x8` is `0x177DF0`),
which gives one value per unit for the whole stage on its thread, a thread also keeps the answers of the side that
asks, cleared when the side, the evaluator or the stage changes. `0x1998F0` depends on the asking unit only through
its allegiance, through leaving out the entry that is the asking unit itself, and through the unit's own strength
(`+0x18`), added after the walk. So per (bucket, date delta, trust byte) the module keeps the two sums before that
addition, with the side's units it met in the window (at most 4; with more, or when the asking unit was among them,
nothing is kept), and answers a later query of the same side from them unless the asking unit is one of those.
`0x199500` takes no unit; its whole answer is kept. A query answered from the memo makes no strength, enemy,
relation or trust read: this rests on those being unchanged within the stage for the side (the relation and trust
are outside the census below; `"verify"` compares every such answer).

**Writers.** The table is valid for the stage only if nothing the stage runs writes what it copied. A
reachability scan of the stage (from `0xB0FA0` and the virtual slots of the 72 AI, evaluator, strength-cache and
target-search classes: 5,864 functions; lab `work/`, 9.12.2026) found no reachable writer of a unit's `+0xD0..+0xD7`
(the writers are the constructor `0xD3ACD0` and the country change `0xD3F490`), of an army's `+0x227` (`0x1A20A0`,
`0xD41620`, `0xD60020`, `0xA646D0`), of the threat map (`0x195E10`, `0x1950E0`, `0x194ED0`, `0x74A090`,
`0xD3FD30`, `0xD51520`, `0x1A8830`, `0x1A2D30`, `0x1A21A0`, `0x9099B0`, `0xD3E110`) or of the unit id tables
(`0x2340158`, `0x2340160`; the only reachable writer frees other kinds of objects). The scan follows direct calls
and the listed vtables, not other indirect calls, and does not cover mods; `"verify"` is the check for those.

**Checks.** `"verify"` calls the game's function on every query and compares its answer with the table's; `"on"`
does so on every 1024th query and leaves every later one to the game after a difference. A query outside the AI
stage, with another map, or with a bucket index out of range goes to the game.
`threat_table.tsv` every 5 s: stages, queries per function, answered, answered from the memo, buckets copied, entries kept, game calls,
checks and differences.

**Constants.** The float constants are read-only data, read once at install. The rebel, pirate and native country
indexes (`0x233D8A4`, `0x233D8D8`, `0x233D8DC`) are not: they are zero until the country database loads (`0x281E60`
is their only writer), after the plugin installs, so the module reads them again before each stage. The
differences of the first two `"verify"` runs on Russia 1719 (20,512 in 12,234,221 queries, and 15,829 in 12,491,494,
every logged one an answer of 0 where the game's was higher) came from reading them at install.

**Diagnosis.** In `"verify"` each query is also answered by a fresh walk of the copy and by a walk of the live bucket,
and a difference is put in one class: the memo (the stored answer's reads differ from a fresh walk's, first differing
read named), the copy (a fresh copy differs, first differing entry and field named), the walk (the live walk differs
from the game's) or other. `threat_table_diffs.tsv` has the counts per class and the first 400 differences.

**Results** (9-11 December 2026, [measurements](measurements.md#module-by-module)). `"verify"`: 0 differences on all four
saves: 11,807,917 queries on the base game's Russia save of 1719, 872,409 on Anbennar, 303,116 on Ante Bellum and
1,093,150 on Meiou and Taxes 3.0 (1,120,854 with the `mt3` profile's modules). Whole tick with the module against without it, Default's modules in both arms,
separate processes without `-seed`, change in days per second with its 90 % interval:

| Save | Runs off / on | Change | Verdict at 2 % |
| --- | ---: | ---: | --- |
| Base game, Russia 1719 | 4 / 5 | +22.7 % (+19.7 to +28.5) | faster |
| Anbennar 1444 | 11 / 12 | +1.0 % (-1.0 to +3.5) | not slower |
| Ante Bellum 1444 (the mod before its update of 10 December 2026) | 13 / 13 | -1.5 % (-2.7 to +0.7) | inconclusive |
| Meiou and Taxes 3.0, 1360 | 9 / 9 | -0.5 % (-1.7 to +3.2) | not slower |
| The same with the `mt3` profile's modules | 9 / 8 | +0.5 % (-5.7 to +3.2) | inconclusive |

The gain follows the number of queries: about 60,000 a day on the Russia save, 800 to 3,000 on the others.

It is on in the Default and M&T 3.0 profiles since 13 December 2026. Two new series, sized before their first game,
settled what the table left open, each against its own profile's modules, separate processes, threaded AI without
`-seed`, interleaved with a shared control: Ante Bellum 1444 (its content of 10 December), 1444-1447, 16 / 16 games,
16.149 against 16.367 days per second, the whole tick at most 1.39 % slower; Meiou and Taxes 3.0, 1360-1362
with the `mt3` profile's own modules, 14 / 14 games, 7.185 against 7.345, at most 0.37 % faster (the interval below 0).

### stage_units (simulation, prototype)

**What it solves.** In the AI stage `0x77D8A0` the army code asks the same things about units over and over, on
every worker thread. Two of them have one answer for the whole stage:

- *How strong is a unit* (`0x177DF0`). The game keeps the answer per thread, so each worker works out the units it
  meets again. Here the first thread that asks works it out and the others read it.
- *Is anybody in this province* (`0xEDD00`, the hostile army there or on its way in; `0xED7F0`, the days until one
  arrives; `0x10D600` and its fixed-point twin `0x971B60`, the units standing there). All four walk the province's
  unit list (`+0x350`), the first two the neighbours' lists as well. Most provinces are empty.

In stack samples of AI-heavy days of Russia 1719 the self and callee time of these was 4.9 to 6.1 % (`0x177DF0`),
2 % (`0xEDD00`), 0 to 0.8 % (`0xED7F0`) and 1.2 to 2.5 % (`0x10D600`) of the AI's samples.

**The look.** A hook on the stage opens it. The first hooked call in it reads every province's unit list once
(`stage_units_core.hpp`, `Build`): each unit goes into a table by address, and for each land unit (vtable `+0x88`
says no) the province it stands in is noted, and the first province of its path (`+0x100`, count `+0x110`) as one
it is on its way into. A province keeps "none", "one" (which) or "several" for each. Until the look is ready, and
outside the stage, every call is the game's.

**The answers.**

| Function | Answered when | Answer |
| --- | --- | --- |
| `0x177DF0` | the unit is in the table and its strength is known | the strength; the caller's last argument is raised to the unit's pips, as the game does |
| `0xEDD00` | no land unit but the asker stands there or is on its way in | the tag is left as it is |
| `0xED7F0` | no land unit but the asker is on its way in | 10000 |
| `0x10D600`, `0x971B60` | no land unit but the asker stands there | nothing is written |

Everything else goes to the game's function. The look's answers are conservative: "on its way in" counts a unit
anywhere on the map, where the game only looks at the neighbours.

**What each answer depends on** (every field the game's function reads up to the answer):

| Function | Reads | Kept as |
| --- | --- | --- |
| `0x177DF0` | its thread's map (by the unit's address, for the stage); the unit, and through it its country | the unit's address, for the stage |
| `0xEDD00` | the province's list and its neighbours'; per unit its kind (`+0x88`), whether it is the asker, its path's first province; the rest only for a unit that passes those | province, asker, stage |
| `0xED7F0` | the neighbours' lists, the same per unit; the sought size (its answer is 10000 at either outcome of that test when no unit was met) | province, asker, stage |
| `0x10D600`, `0x971B60` | before the list: the asker's path and dates, for a value only the list's units use; then per unit its kind and whether it is the asker | province, asker, stage |

**Writers.** The answers hold for the stage only if nothing the stage runs moves or changes a unit. The reachability
scan of the threat table's section (5,864 functions) found no reachable writer of a province's unit list
(`+0x350..+0x360`), of a unit's path (`+0x100`, `+0x108`, `+0x110`) or of the byte `+0x203`; the writers it lists
are constructors, interface classes and destructors of other classes. The strength is the game's own claim: its
map keeps a value for the stage without checking it. The scan does not cover indirect calls outside the listed
vtables, nor mods; `"verify"` does.

**Not taken, after the same reading.** `0x368560` reads relations, not units, and is 0.1 % of the AI's samples.
`0x1A2280` (an army's access) needs a key of its own: the army's hiring country, its cargo, the country's access and
an optional cache of flags. `0x10E140` writes values from the neighbours whatever units they hold, so an empty
province does not end it.

**Checks.** `"verify"` runs the game's function for every answer and compares: for `0x10D600` and `0x971B60` all 18
outputs before and after. `"on"` does so for every 1024th answer of a thread and goes back to the game's functions
for good after a difference. `stage_units.tsv` every 5 s: stages, looks taken and their time, units, calls,
answers and checks per function, differences; `stage_units_diffs.tsv` the first 200 differences.

**Results** (10-11 December 2026, [measurements](measurements.md#module-by-module)). `"verify"`: 0 differences on all
four saves, in 255,387,758 checks on the base game's Russia save of 1719, 6,608,273 on Anbennar, 2,270,848 on Ante
Bellum and 8,239,096 on Meiou and Taxes 3.0. On the Russia save, on top of `threat_table`, the whole tick is not
slower (13 runs per arm: 1.6 % slower to 8.2 % faster) and a gain on ordinary days is not shown.

Then a lab build timed the module's part against the game's, in `"verify"` on the Russia save, 184 days, 4 games: a
coin per call picked which side ran first, and only that side was timed with the processor's clock (the game's
function on the calls the module would answer, against the module's look, its table and its answer). The module
took 0.737 of the game's time (0.678..0.802), a saving of about 0.3 % of the AI threads' time. The whole tick, with
each profile's own modules (`threat_table` off) against the same plus the module, separate processes, threaded AI
without `-seed`, interleaved with a shared control (12-13 December 2026):

| Save | Runs off / on | Days per second | Slower, 90 % interval | Verdict at 2 % |
| --- | ---: | ---: | ---: | --- |
| Ante Bellum, 1444-1447 | 16 / 16 | 16.149 / 16.323 | -7.26 to +1.19 % | not slower |
| Anbennar, 1444-1446 | 14 / 14 | 8.727 / 8.713 | -1.22 to +2.04 % | inconclusive |
| Meiou and Taxes 3.0, 1360-1362, `mt3`'s modules | 14 / 14 | 7.185 / 7.328 | -3.50 to -0.39 % | faster |

On in the M&T 3.0 profile since 13 December 2026. Default leaves it off: on Anbennar its interval reached 2.04 %
slower, so a tick at most 2 % slower was not shown there.

### province_view_leak (interface)

The province view's modifier list `0x13483B0` (view, modifiers, statics, triggered, with_box) fills three lists and,
with `with_box`, the view's `modifiers` box (`vtable[0xE8]("modifiers")` of the view's window) with one item per
modifier, each owning a window. The view's update `0x13468D0` calls it with `with_box = false` on every update, only to
compare the lists with the shown ones. Every item is built only when the box exists, except two: the items of the
constructor `0x1342950` called at `0x1348FB4` (core cost) and `0x13493B6` (hostile attrition) are built either way
(`operator new(0xC0)`) and handed only to the box's append (box vtable `0x1DA4910`, slot 0x260 = `0x163D9E0`) when the
box is not null. Without a box the pointer stays in a register until the next item overwrites it: nobody holds the
item, nobody deletes it, and its window stays in the interface manager's registry and under the root render node,
which the renderer walks every frame.

The module redirects the two constructor calls (`call rel32`) to note each item built inside `0x13483B0` on the calling
thread, hooks the append `0x163D9E0` to see which of them a box took, and, when `0x13483B0` returns, deletes each one no
box took through its deleting destructor (vtable `0x1D795C8`, slot 0 = `0x1342BE0` with flags 1): the item's strings,
then the list item base `0x152E030`, which destroys the window through its slot 0x130. That is the path the box's
clear-and-delete (slot 0x278 = `0x163D790`) takes for the items it holds. When the function has returned, no register
or variable of the game holds the item, and no list does (no box took it), so nothing can reach it after the delete.
An item whose vtable is not the class's, or a ninth item in one call, is left alone and counted (`skips`).

The check (`province_view_leak_check`) deletes nothing: it keeps up to 256 dropped items with a copy of their 0xC0 bytes
and every 64 calls compares each with its copy under an exception guard; a difference (the game changed or freed an
item nobody should hold) is a mismatch. `province_view_leak.tsv` every 5 s: calls, items deleted (or kept), items a box
took, items left, checks and mismatches. The module changes no game state the simulation reads: the items belong to
the interface, and the repeatability pair with the view open for 60 days compares days, random draws and commands.

### save_compress (saving)

On by default since 0.18.0 (`save_compress_threads` on in the Default profile since 3.0.0). With `compress_autosave = yes` (and for every other compressed
save) the game writes a ZIP archive in memory and compresses each member on the
calling thread: `gamestate`, `meta`, `ai` and, with a random New World, its
archive. One function does all of it, `0x153C790` (writer, input, buffer, size,
crc, level), called from the member writer `0x153B9A0` and for `ai` straight
from `0x5CE5F0`: `deflateInit2_(level 3, 8, -15, 9, 0)` of the zlib 1.2.8
linked into `eu4.exe` (`0x181FC70`), then, while input is left, it seeks the
input stream to what deflate consumed, reads at most half the buffer, calls
`deflate(Z_NO_FLUSH)` with the other half as output, runs CRC-32 over the
consumed bytes one byte per turn (table `0x1D91CD0`) and writes the new output;
then `deflate(Z_FINISH)` until the stream ends. The callers write the local
header before it and rewrite it with the sizes and CRC afterwards (no data
descriptor). Lab (lab `docs/autosave-cost.md`): compression adds about 0.35 s
to every autosave of a 62–65 MB gamestate, and the screen stands for about
0.9 s instead of 0.55 s.

The hook replaces `0x153C790` as a whole. `"on"` runs `CompressEntry`
(`save_compress_core.hpp`): the function call for call with the game's own
`deflateInit2_`, `deflate` and `deflateEnd`, the same reads, seeks, buffers and
flushes (and the same failure when the end of the stream does not fit the
output half), with a slice-by-8 CRC-32 instead of the byte loop. The CRC is a
function of the bytes, so the file is byte for byte the game's. `"verify"` runs
the game's own `0x153C790` first, on the same input into a capture writer
(only its write slot, `+0x50`, is expected), then `CompressEntry` with the
game's byte loop as well into another; the game's writes, CRC and result go
into the archive, and a difference in the bytes, the CRC, the result or between
the two CRC loops is counted and logged. It compares the module with the game
on the very state being saved, which two games cannot do (two runs of the same
save do not reach the same state). `symbols.toml` checks the function's entry, its zlib calls, the
CRC loop and the finish loop, so another build of the function is refused.

`save_compress_threads = true` (separate; off unless chosen, on in the Default profile) compresses members of
at least 4 MiB differently (`save_compress_parallel.hpp`): the member is read
whole, cut into 1 MiB chunks, and each chunk is compressed on one of up to 8
threads (the process's CPUs) with the zlib 1.3.1 linked into Bellows, level and
parameters as the game's, the 32 KiB before it as its dictionary
(`deflateSetDictionary`), ending with `Z_SYNC_FLUSH` (the last with
`Z_FINISH`), as pigz does. Joined in order, the pieces are one valid raw DEFLATE
stream; the CRC comes from the chunks' CRCs (`crc32_combine`). The member keeps
its name, method 8 and headers, with its own CRC and sizes, but its compressed
bytes differ from the game's, so a file compared byte for byte with one written
without the option differs. `"verify"` decodes the joined stream with zlib's
inflate and compares it with the input, and computes the input's CRC-32 in one
pass with zlib's `crc32` and compares it with the combined one, before anything
is written. Each chunk is compressed into a buffer of its thread and kept at its
compressed size, so the pieces take about the compressed size, not the input's.
The way is taken only while the free physical memory is at least one and a half
times the member plus 1 GiB (the member's copy, the pieces and room for the
game); otherwise the member goes the `"on"` way and the first such member is
logged. When anything fails before the first byte is written (memory, zlib, a
decode or CRC mismatch), the member goes the `"on"` way. Every call appends a row (path,
sizes, chunks, threads, total and CRC time) to `save_compress.tsv`. The path is
`game`, `parallel`, `fallback` or, with Diagnostics' `save_compress_check`,
`verify`; `uncompared` marks a member the check could not compare (no memory
for a capture, or the game's function called its writer through a slot other
than write), also after a fallback, and the first of each cause is logged.

Offline (lab, without the game; `tools/save_compress_offline.cpp`, built with
`-DSB_BUILD_SAVE_TOOLS=ON`): on three compressed saves written by the game
(autosaves from the 1719 and 1821 runs with `compress_autosave = yes`, a 1444
save), `CompressEntry` with zlib 1.2.8 at level 3 gives every member byte for
byte as in the file, with work buffers of 50,000,000 bytes, 20 MiB, 4 MiB and
64 KiB (except the 64 KiB buffer on the 1719 autosave: the end of the stream
does not fit, and the function returns 0 as the game's would; the game passes
50,000,000 bytes or the rest of its 90 MiB arena). The CRC-32 of the 64 MB
gamestate took 22 ms slice-by-8 against 85 ms byte by byte. In parallel the
gamestate took 57 ms on 7 threads against about 320 ms on one; it decodes to
the same bytes with zlib's inflate, Python's `zipfile` and Windows `tar`, with
the CRC in the headers, and is 0.1–0.24% smaller than the game's.

In the game (lab `docs/autosave-cost.md`, 2 November 2026): the Russia save of
17 March 1719 with `compress_autosave = yes`, a separate game profile, the
process on CPUs 1–7, observer mode at speed 5 to 10 January 1722 (autosaves of
1720–1722), Bellows with default settings otherwise. Interleaved games with
`save_compress` off, `"on"` and `"on"` with `save_compress_parallel = "on"`,
two games of three autosaves each per setting; the time from the game's
`autosave.tmp` to its rename:

| Setting | Autosaves | Median | Range | Gamestate member |
| --- | ---: | ---: | --- | --- |
| off | 6 | 0.873 s | 0.871–0.900 s | – |
| `"on"` | 6 | 0.831 s | 0.823–0.842 s | 296–302 ms |
| `"on"`, parallel `"on"` | 6 | 0.612 s | 0.575–0.637 s | 80–95 ms, 7 threads |

The ranges do not overlap. `"verify"` (one game each) compared every member
with the game's own function on the same input: 10 members with
`save_compress = "verify"` (three autosaves and one level 9 member, below) and
the small members with both settings on `"verify"`, 0 differences; every
parallel member decoded to its input. Offline, the members of all 15 autosaves
written with the module off, `"on"` and `"verify"` are byte for byte what the
game's function gives with zlib 1.2.8. A save written with
`save_compress_threads` loaded in a game without Bellows (single player, the
game then ran a month); Python's `zipfile`, Windows `tar`, NanaZip and Etch's
save reader read it with the CRCs of its headers. Starting a game from a
plain-text save also goes through the function once, at level 9, for a copy that
only a multiplayer client reads (64.5 MB in about 2.4 s on the game's function,
0.5 s in parallel; `transfer_skip` below). On a host alone (2.0.0, a hosted game
with `-nakamamp` and no client, 15 November 2026): the host's level 9 copy of a
40.2 MB text save went the parallel way (3.69 MB, 325 ms, 7 threads), and a save
written in that game (`gamestate` 40.6 MB in 59 ms) passed `zipfile`'s CRC check
and loaded again in a new hosted game. With a client (2.0.0, two games on one
computer, a GOG host with `-hardoos` and a Steam client, the same day): the
host's level 9 copy of a 37.1 MB text save went the parallel way (3.08 MB,
237 ms, 36 chunks, 7 threads); the client's lobby said "Savegame transfer done",
its log "File transfer and reset in gamesetup done", and it started the game.

The game's own extract function (`0x153BCE0`, the one a load reads each member
with) under the lab's emulator of Steam 1.37.5, 3 December 2026: every member of
nine saves, each as written and rebuilt the parallel way by
`save_compress_check` (8 threads), with the function's work buffer at
50,000,000 bytes (its default), 1 MiB and 64 KiB, so that its inflate loop runs
over one piece or many. The saves: compressed saves written by the game (base
game 1719, a binary ironman save with a 33.5 MB `gamestate`, Anbennar 1444 and
1582, Ante Bellum 1444) and plain-text saves zipped at level 3 (Meiou and Taxes
3.0 1360 and 1512 with `gamestate` of 246 and 288 MB, Anbennar 1623, Ante Bellum
1597). All 126 cases returned true and wrote exactly the member's bytes, the
function's own CRC loop accepting the CRC of the headers. Two controls, a
rebuilt save with one CRC bit flipped and one with a flipped byte in the
`gamestate`'s DEFLATE data, were refused by the function with every buffer.

In the game for the Default profile (3 December 2026, Steam 1.37.5): the Russia
save of 17 March 1719 with `compress_autosave = yes`, observer at speed 5 to
10 January 1721 (autosaves of 1720 and 1721), the process on CPUs 1–7, the main
thread on CPU 4, Default's modules as Custom. One game with Diagnostics'
`save_compress_check`: both `gamestate` members (62.7 and 62.5 MB, 60 chunks,
7 threads) decoded to their input with the one-pass CRC equal to the combined
one, and the four small members compared with the game's function, 0
differences. Its last autosave loaded with Continue in a game without Anvil
and ran from 1 January to 1 March 1721. Then four games each with
`save_compress_threads` off and on, interleaved (off, on, on, off, off, on, on,
off); per game the mean of its two autosaves, from the game's `autosave.tmp` to
its rename:

| `save_compress_threads` | Games | Autosave, median | Range | `gamestate` member |
| --- | ---: | ---: | --- | --- |
| off | 4 | 0.814 s | 0.812–0.839 s | 297–311 ms |
| on | 4 | **0.634 s** | 0.586–0.666 s | 88–101 ms, 7 threads |

The ranges do not overlap (the lab's verdict: faster by at least 19.8%). The
games' whole time from load to 10 January 1721 varied more than the setting
could change it (141–200 s off, 136–159 s on); the threads work only while a
member is saved.

In the game for the M&T 3.0 profile (3 December 2026, same machine and masks):
the Meiou and Taxes 3.0 save of 1 January 1512 with `compress_autosave = yes`,
observer at speed 5 to 10 January 1514 (autosaves of 1513 and 1514), `mt3`'s
modules as Custom. One game with `save_compress_check`: both `gamestate`
members (287.7 and 288.0 MB, 275 chunks, 7 threads) decoded to their input with
the one-pass CRC equal to the combined one, the four small members compared
with the game's function, 0 differences. Its last autosave loaded with Continue
in a game without Anvil and ran from 1 January to 1 March 1514. Then four games
each off and on, interleaved as above:

| `save_compress_threads` | Games | Autosave, median | Range | `gamestate` member |
| --- | ---: | ---: | --- | --- |
| off | 4 | 4.666 s | 4.587–4.792 s | 2,445–2,535 ms |
| on | 4 | **2.833 s** | 2.818–2.920 s | 662–698 ms, 7 threads |

Faster by at least 37.6% (the lab's verdict); the time from load to 10 January
1514 did not resolve (interval −7.4..+3.5%). Not tested: a client receiving a
save written with `save_compress_threads`, cloud saves, and compressed saves of
the other mods in the game (their members went through the game's extract
function only in the emulator above).

### variable_write (saving, prototype)

`0xD7C500` writes one scope's script variables into a save (the map described under `variable_read`). It walks
the map's node list (head at `+0x18` of the 0x50-byte object; a node's next at `+0`, name at `+0x10`, value at
`+0x30`), copies each name and value into a 40-byte (`std::string`, fixed) pair in a growing array, sorts the
array stably with the pair's `operator<` (insertion sort up to 32 entries, a merge sort with a temporary buffer
above), and writes each line in five calls: the indent (`0x1708560`: `min(level, 0x1FF)` copies of the static tab
string's first byte, after a 512-byte `memset`), the name, the lexer's `=` token (lookup entry 1, or 0 when no
entry is in use), the value (`0x246BC0`: `snprintf` of `"%d.%03d"` of `v / 1000` and `|v % 1000|`, with a `-`
first for `-1000 < v < 0`) and the static newline token (`0x17084A0`). In text mode each piece is the file's
string write (vtable `+0x38`: `strlen`, then the data write `0x171F290`). On the save's memory file the data write
copies at the file's position, below the capacity into the arena buffer and above it into the overflow blob (a
`vector<char>`, grown by insertion), so one write of a block's bytes leaves the same file as the game's many
writes. The pairs' copies are freed at the end.

The module hooks `0xD7C500`. For a text writer (`+0x18` clear) whose file (`+0x10`) has the memory file's
vtable, is not of type 2 (a string stream) and has its blob (without one a write past the buffer is dropped; a run
of `save_parallel` has none and is taken all the same, since that module then writes the item again in a larger
buffer),
once the lexer and both static tokens are set up (their thread-safe guards neither 0 nor -1), it reads the pieces
on every call, collects 24-byte entries (an eight-byte big-endian prefix of the name, the game's name pointer, its
`strlen`, the value), sorts them with the game's order (prefix, then `memcmp` past it, then length, then value;
entries that compare equal write equal lines, so `std::sort` gives the game's bytes), formats the block into a
thread-local buffer and passes it to `0x171F290` once. Anything else, and a failed allocation of its own, runs the
game's function. `"verify"` runs the game's function, reads the block's bytes back from the buffer and the blob
and compares them with the module's; the save keeps the game's bytes. `"on"` does the same for every 1024th
block and, after a difference, leaves every block to the game. `variable_write.tsv` every 5 s: blocks, variables,
bytes, the module's time, the game's time on checked blocks, blocks left to the game, checks and mismatches.

The symbols pin the pieces the module reproduces: `0xD7C500` (with the lexer's addresses and the layouts),
`0x1708560`, `0x17084A0`, `0x1708EE0`, the text branch of `0x1708870`, `0x246BC0`, the memory file's string and
data writes and its vtable slot.

`variable_write_threads` (prototype value, off by default, on in the M&T 3.0 profile) builds the provinces' blocks
ahead on worker threads (`variable_write_prefetch.hpp`). The province writer (`0x9D6E60`) writes a province's variables through the
object's vtable exactly when its map is not empty (`+0x20` of the object, the map's size), and the game state
writes every province in id order before the first country; a MEIOU and Taxes save of 1361 has its 4,995 province
blocks (148 MB, nine tenths of the variable text) in provinces 1–5,657 and its 1,119 country blocks after them. At
the first block of a save (a new file, or a file position below the last call's) the module lists the provinces of
the game state's pointer list (`+0x1C90..+0x1C98`) whose maps are not empty, in list order, with their variables
object at `+0x238`, and starts one worker per CPU of the process mask but one (at most seven). The workers build
blocks in list order with the pieces of the session's first call, at most 512 past the main thread's last take; the
main thread takes a finished block, waits for one a worker is building, or builds a block nobody started. Three
rules keep the workers' reads inside the save, while no map changes: a take settles every earlier block (cancels a
pending one, waits for one in progress), the first call outside the list (the first country) cancels the rest and
waits for the workers, and a worker starts a block only within 100 ms of the main thread's last take. A session
ends at the next save and after 60 s. A call with other pieces, a failure in a worker and every country block are
built on the main thread as before; `"verify"` and the sampled check compare taken blocks with the game's bytes as
for the others. In a run of `save_parallel` no session is used: its own threads build the blocks they write.
`variable_write.tsv` adds threads, sessions, listed blocks, blocks taken ready or after a wait (and
the wait), blocks built on the main thread, blocks outside the list, calls with other pieces, cancelled blocks,
the time to list the provinces and the blocks written into `save_parallel`'s runs (`run_blocks`; `module_ms` is
then the sum over its threads). `test_variable_write` runs the session against random orders, skips, failures, thread
counts and windows, and checks that no worker builds a block after the drain.

Offline: `test_variable_write` compares the formatter with the game's `snprintf` way over every value in
[-2^21, 2^21], the int32 edges and a million random values, and the sorted blocks with `std::stable_sort` of
`pair<std::string, int>` (names with bytes above 0x7F, prefixes of each other, 1–40 bytes, blocks of 0 to 4,705).
With `BELLOWS_VARIABLE_WRITE_CORPUS` it also compares the module with the bytes the game's own `0xD7C500` wrote
under the lab's emulator (`scripts/variable_write_corpus.py`): synthetic blocks with several indents and token
texts, and every 40th block of a MEIOU and Taxes save of 1361 in a shuffled list order.

### transfer_skip (loading)

On by default since 1.1.0. Starting a game from a save (the game setup's load,
`0x1132CA0`; "Continue" and the lobby's Play go this way) reads the whole file
and, on a session that is a server or a dummy, hands it to the file transfer's
add (`0xD7AAD0`), which makes it an entry of the transfer manager. For a file
that is not a ZIP yet, the add first deflates it at level 9 into a second
buffer, the entry's compressed copy ("Compressing save for transfer" in the
game's log): about 2.4 s for a 64.5 MB save, on the main thread, before
anything is parsed. That buffer has one reader, the transfer's send
(`0xD7B2A0`), which sends it to a client instead of the entry's data when it
exists and sets the receiver's "compressed" flag from it. The game's own load
does not use it: the start command (`0x279310`) calls the game setup's file
load (`0x110D760`) with the entry's data and the flag 0, with or without a copy.
A save that is compressed already has no copy, so every path after the add runs
without one in the unmodified game.

A single-player session is the dummy session (the session's byte `+0x55`, next
to its server byte `+0x54`; the constructor sets one of the two from the
session's basic type). When the add is asked to compress and its session (the
handler's slot 1) is a dummy and not a server, the hook calls the game's add
with `compress = false`. Nothing else changes: the entry has its bytes and
checksum, the load gets the same bytes and flag. Hosted multiplayer is a server
session and keeps its copy, compressed by the game or with
`save_compress_threads`; a client never reaches the add. If a session did turn
out to send an entry without a copy, the send sends the entry's data with the
flag off, as it does for a compressed save: a larger transfer, not a
wrong one. In the game (2.0.0, 15 November 2026): a host alone in a hosted game
started from a 40.2 MB text save logged "the game keeps its copy" with server 1
and dummy 0 (`transfer_skip.tsv`: `kept`). Later that day a client joined such a
lobby (a 37.1 MB text save, the host's copy kept and compressed in parallel),
received the copy and started the game; the client wrote no `transfer_skip` row,
since it never reaches the add.

`"verify"` keeps the game's copy and checks each thing `"on"` relies on: the copy
is an archive of one member that decodes to exactly the entry's data with its
CRC-32, the next file load gets that entry's data with the flag 0, and the send
is not called in a dummy session (the last two with hooks that `"on"` does not
install). Every add asked to compress appends a row (action, session bytes,
sizes, time) to `transfer_skip.tsv`.

The Steam and GOG builds have the same code and offsets here. `symbols.toml`
checks both functions' entries, the game's own reads of the session bytes in the
game setup's load and of the handler in the add.

In the game (lab `docs/autosave-cost.md`, 4 November 2026): `eu4.exe` 1.37.5
(Steam), Anvil 1.9.0, Tongs 0.26.0, the process on CPUs 1–7, a warm start to the
main menu per run, "Continue" clicked through Tongs; the time from the click to
Tongs' readiness (the game in its session, an outer frame run, paused). Five
interleaved runs per arm on each save: the 1821 save (text, 64,542,833 bytes,
10 mods) and a vanilla autosave of 1450 (text, 40,240,990 bytes, no mods).
Bellows with default settings otherwise; "no Bellows" is Anvil, anvil-game and
Tongs.

| Save | No Bellows | `transfer_skip` off | `save_compress_threads` on, `transfer_skip` off | `transfer_skip` on |
| --- | --- | --- | --- | --- |
| 1821 | 11.26 s (10.84–11.69) | 10.91 s (10.78–11.06) | 8.97 s (8.88–9.18) | **8.95 s** (8.55–9.23) |
| Vanilla 1450 | 6.11 s (5.70–6.17) | 5.84 s (5.70–6.14) | not run | **4.47 s** (4.35–4.99) |

The ranges of on and off do not overlap. The add itself took 2,459 ms and 1,385 ms
with the copy and 66 ms and 41 ms without it (what remains is the game's CRC-32
of the file). On the 1821 save the module and the parallel compression come out
the same to within the spread, but the parallel way changes bytes a client
receives and stays opt-in, while this one changes nothing that is read. `"verify"`
on both saves (two sessions each, on a dummy session, not a server): the copy decoded
to the save with its CRC, the load got the entry's data with the flag 0, the send
was not called, 0 mismatches. After the load, with the module on and off, `game.log`
and `error.log` are the same once digits are replaced, `RandomCount` is the same in
all runs of a save, and Tongs' reads of the player, three countries and three
provinces are the same. On the GOG build the hook ran with `"on"` on the vanilla
save (41 ms, the game loaded it).
Not run: hosted multiplayer (the module leaves it alone; a host in the game
needs the user present), a client, ironman and cloud saves. Compressed saves are
not affected.

### save_checksum (saving and loading, prototype)

Off by default; on in the Default and M&T 3.0 profiles: the lab's series of 9–10 December 2026 with the module alone
show the autosave's stop of the game faster and the whole tick not slower on the base game, Anbennar and Ante Bellum
([measurements](measurements.md#saving-and-continue)). On Meiou and Taxes 3.0 (1512) the whole tick stayed
inconclusive in the first two series (n = 12: −1.61..+4.53 %; n = 8: −5.03..+3.80 %); on its 1570 save, 13 December
2026, the stop was faster by at least 20.6 % and the tick's work not shown slower (−2.22..+1.32 %, n = 8), so it is
in `mt3` too.

`0x171F3F0` (slot `+0x98` of the memory file's vtable) is the save's 32-bit checksum. With count
`-1` it covers the inline length (`+0x48`) plus the vector's (`+0x38`, `end - begin` in 32 bits). It rewinds the
file through slot `+0x70`, then runs two 16-bit sums over the inline buffer (`+0x40`) and after it over the vector:
per byte `a = a + x` and `b = b + a`, and a sum that passes `0xFFFF` becomes 1. It adds the bytes it summed to the
position (`+0x4C`) and returns `(a << 16) | b`. The loop is one dependency chain, about 1 ns a byte. The value
decides the save's checksum line and achievement eligibility (through `0x14E3390`), and is the transfer checksum of
a hosted game (`0xD7AAD0`). A save is summed once when it is written (the gamestate) and three times when it is
loaded with "Continue": the gamestate twice, once per load step (`0x97500`), and the file on disk once when the
session hosts it. On a 250 MB Meiou and Taxes gamestate that is about 0.25 s per pass on one thread.

The module hooks the entry and does the function's work itself. It reads the same fields, rewinds through the same
slot, sums the same bytes and adds the same amount to the position, all with the function's 32-bit rules. Only the
sums run differently. `save_checksum_core.hpp` splits them exactly. The first sum does not depend on the second,
so it is walked alone to every chunk start: a 64-byte block whose total keeps it at or below `0xFFFF` cannot
overflow inside, so it adds whole, and any other block is stepped byte by byte. Each chunk (at least 1 MiB, up to 8
threads, the process mask's count) then runs on its own thread from its exact first sum and a guessed second sum
of 1, keeping its state every 1,024 bytes. In order, the true state runs on from the chunk start until it equals
the chunk's state at a checkpoint. From there the two runs are the same function of the same bytes, so the chunk's
end state is the true one. A chunk that never meets is run whole, which is the sequential answer (a run of zero
bytes from a first sum of 0 never meets). The sequential parts keep the first sum biased by `0xFFFF0000`, so its
overflow is the carry flag.

`"verify"` runs the game's function after the module's on every call (it rewinds as well, so it sees the same
bytes) and compares the value and the position. It answers with the game's and counts differences. `"on"` does that
on the first and every 16th call after it, and goes back to the game's function for good after a difference. Every
call adds a row to `save_checksum.tsv`: bytes, threads, chunks, chunks that met, bytes replayed, the module's and
the game's time. The test checks the sums against the game's loop on random, text-like, flat, mostly-zero and zero
inputs, for 1 to 16 threads, small chunks and checkpoints and random start states. It also checks the count,
segment and position rules against the function's arithmetic, written out instruction by instruction. Offline,
the lab ran the module's core against the game's own `0x171F3F0` in its emulator: 5,016 cases (edge counts and
lengths, text, binary, flat and random input, and windows of base-game, ironman, Anbennar, Ante Bellum and Meiou
and Taxes gamestates), all the same value, position and rewind byte; a control that flips one bit of the module's
value differs in all 216 of its cases.

In the game (the lab, 4 December 2026, Steam 1.37.5, the base game's 1719 save, compressed, observer at speed 5 to
10 January 1720, Default's modules): verify compared all 6 calls of a load and an autosave, 0 differences. On the
61.8 MB gamestate the module took 16–20 ms on 7 threads (6 chunks, all met) where the game's function took
64–67 ms, at each of the two load steps and at the autosave. An interleaved series of 4 games per arm: autosave
median 0.631 s off, 0.570 s on, not slower (the lab's verdict: at most +0.16 %); load and the span to 1720 within
the noise.

### save_inflate (loading, prototype)

Off by default, on in the Default and M&T 3.0 profiles. `0x153BCE0` extracts one member of a save's ZIP archive into a file object. It finds the entry by
name (the archive's entries at `+0x10`, their count at `+0x32`, each name pointer at `+0x30`; the search ends at an
entry without a name). It seeks the archive's stream (`+0`) to the member's local header (the entry's `+0x2A`)
through slot `+0x60` and reads 30 bytes through slot `+0x20`, requiring the signature `0x04034B50`. It reads the
name and extra fields when their lengths are not 0. Then it compares the local header with the entry: version
needed, flags, method, time, date and name length, and also the CRC and both sizes unless the entry's flag bit 3
(a data descriptor) is set. Method 8 inflates with the game's zlib 1.2.8 through the archive's work buffer (`+0x50`,
50,000,000 bytes by default) in pieces of half of it. Each piece goes to the file object's write (slot `+0x50`), and
a CRC-32 is taken a byte at a time; the function answers true when it equals the entry's. Loading a compressed save
goes through it once for the gamestate (the loader keeps the result for the second load step). For a 110 MB Anbennar
gamestate, the inflate and the byte loop are about 0.4 s of the load's main thread.

The module hooks the entry. It takes a member only when it is method 8, has no data descriptor and is at least
1 MiB (both sizes positive as 32-bit ints). It does the function's steps through the same slots: the search, the
seek, the local header, name and extra reads, and the same compare (`save_inflate_core.hpp`). Then it reads the
compressed bytes whole and decodes them with libdeflate 1.23 into a buffer of the uncompressed size. It requires the
stream to end exactly at the compressed size, the output to have exactly the uncompressed size and its CRC-32 to be
the entry's. Then it writes the output through the file's write slot in 4 MiB pieces and answers true. Every other
member, and any failure on the way (a read, the header, the decode, the length, the CRC, too little free memory:
both buffers need 1.5 times their size plus 1 GiB of free physical memory), goes to the game's function, which
seeks to the member again and does all of it itself. A valid DEFLATE stream has one decoding, so the output is the
game's. The one case where the answers can differ is a stream the game's piecewise loop itself fails on: its inner
loop stops when a piece's input is used up, so output still held in zlib's state after the last piece is lost and
its CRC fails. There the module loads the member and the game would not.

`"verify"` runs the game's function into a capture first (a writer whose only valid slot is the write), then the
module's decode, and compares the answer and the bytes; the game's writes go to the file and its answer is
returned. `"on"` does that on every 16th member the module takes (not the first, since a game usually loads one
save and the check costs the game's own decode), and goes back to the game's function for good after a difference.
(In the lab's first in-game series "on" checked the first member, every game loaded one save, so "on" checked each
load and was slower than the game: load median 2.676 s off, 2.766 s on.) Each member the module takes adds a row to `save_inflate.tsv` (sizes, read, decode,
write and game times, the path taken). The test decodes members zlib wrote at levels 0 to 9, as one stream and as
the chunked streams of `save_compress_threads`, and checks that every failure is reported (a flipped bit, a wrong
CRC, a short or long size, trailing bytes, a truncated stream). It also checks the header compare against the
function's branches, written out. Offline, the lab decoded every DEFLATE member of its save corpus with the
module's core and compared it with Python's `zipfile`. The corpus has the base game, ironman, Anbennar, Ante Bellum
and Meiou and Taxes, as the game wrote them and rebuilt the threads way, 2.34 GB of gamestate. The game's own
`0x153BCE0` extracted the same members exactly in the lab's emulator. All 42 members were the same, and both
corrupted controls were refused (wrong CRC, wrong length).

In the game (the lab, 4 December 2026, Steam 1.37.5, the base game's 1719 compressed save loaded and played to
1720.1.10, the default modules otherwise): `"verify"` compared the gamestate (61.8 MB from 8.95 MB) in two games,
0 differences; the module took 28 ms where the game's function took 148–151 ms. With the module on, every load took
the module's path. Over 8 interleaved games per arm, the load's median went from 2.654 s off to 2.529 s on (a
series verdict of faster, the slowdown at most −1.97 %), and the autosave was not slower.

On 11 December 2026 it was judged where it runs, at the load (the days of a game never call it, so a day's time says
nothing about it). Meiou and Taxes 3.0, 1512 save (288 MB from 82.5 MB): `"verify"` in four games, 0 differences;
the game's function about 900 ms, the module's read, decode and write about 350 ms; over eight games an arm the time to
the loaded game faster (at most −0.03 %), the peak memory not higher (at most +0.11 %). The same on Anbennar's 1444
save (at most −0.14 % and +0.26 %). On Ante Bellum's 1444 save, whose member is the smallest of the three (the game's
function about 96 ms of a 19.5 s start), the time to the loaded game was not slower (at most +1.83 %, sixteen games an
arm after one top-up) and the peak memory not higher (at most +0.12 %).

### save_wake (saving and loading)

Off by default, on in the Default and M&T 3.0 profiles.

**What it solves.** The game runs a save (`0x5CDE60`), the load task (`0x5CDC60`), the cached-data rebuild
(`0x776B90`) and the random new world generation (`0xD84490`) on the main thread and starts a helper thread (a tbb
thread) for the loading screen. The helper calls `0x5C4460` in a loop until the main thread sets its stop byte:
`0x5C4460` calls slot `0x40` of `[[functor] + 0x58]` with 0 and then sleeps 50 ms. When its own work is done, the
main thread sets the stop byte and joins the helper (`0x5CE531`/`0x5CE559`, `0x5CDD66`/`0x5CDDB6`,
`0x776C93`/`0x776CE3`, `0xD8475C`/`0xD848EC`: every join of the four follows the stop byte's write), so it waits
for whatever is left of the helper's sleep: 0 to 50 ms, 25 ms on average, on every save, load and rebuild. In a save
the join comes after the file is written and renamed, inside the frame that stops the game for the save.

**What the module does.** It hooks `0x5C4460`: it makes the same call (the same object, slot and argument, read
from the function's bytes) and then waits on a generation counter for at most the same 50 ms instead of sleeping. It
replaces eu4.exe's import of the tbb thread join with one that bumps the counter and wakes the helper, then calls the
real join. The helper then returns at once, its loop sees the stop byte and ends, and the join returns. A join that
started before the helper read the counter is also seen: while one runs, the helper does not wait at all
(`save_wake_core.hpp`). Without a join the wait ends after 50 ms, as the game's sleep does. The module reads and
writes nothing of the game's state; it changes only how long the helper sleeps. Counters: updates, waits ended by a
join, full waits, waits skipped during a join.

**How it is checked.** No check mode (CONTRIBUTING.md's exemptions): the module calls the game's own update and
only shortens a sleep. Condition 1's stand-in is a fixed-seed pair over a stretch with monthly autosaves (the same
draw count and game checksum with the module and without it), and an autosave written with the module that the game
loads back to the same checksum as the one written without it. The unit test checks the gate: a join wakes the
waiting helper, no join waits the whole 50 ms, a join between the counter's read and the wait is not missed, and a
join that began before the read skips the wait.

**Where a gain is expected.** Every set and every game age, the same about 25 ms per stop (a fixed share of a
sleep, not of the work). It matters most where stops are short and many: monthly autosaves, small saves, and every
"Continue" and load. On late saves of big mods the save itself takes 1 s and more, so the share is smaller.

**Card (targets chosen before the runs).**

| Profile | Saves | Target (condition 2) | Condition 3 | n |
| --- | --- | --- | --- | --- |
| `default` | base game `ladder_base_1820_1_1`, Anbennar `ladder_anb_1700_1_1`, Ante Bellum `ladder_ab_1710_1_1` | `save_stop_ms`: per monthly autosave, from `autosave.tmp` appearing to the first main frame after its rename; a run's median over its autosaves; lower | the stretch's days/s (it holds the days around every autosave) and the autosave write (`autosave.tmp` appearing to its rename), at most 2 % worse | 4 interleaved runs per arm per save |
| `mt3` | Meiou and Taxes 3.0 `ladder_mt_1570_1_1` | the same | the same | 4 per arm |

A private profile per set with `autosave="MONTHLY"`, `compress_autosave=no`, the save played at speed 5 as an
observer, arm B the PR's build without the module, arm X the same build with it. The expected size of the gain
(about 25 ms of a 0.5 to 2 s stop) is about 1 to 5 %; every set should resolve it.

M&T 3.0 passed all three conditions (n=8 per arm: stop −4.56..−1.15 %, tick −1.80..+1.35 %). Default took it on
11 December 2026. Until then it was left out for Anbennar's days: the stop was faster on all three of its saves, but
the whole tick there stayed inconclusive (n=11/10: −0.24..+2.83 %; a third series alone, n=5/4: −3.32..+2.29 %; a
fourth with its top-up, n=17/17: −2.88..+2.17 %). No day's work calls what the module changes, so the bar of the
last series, set before it ran, was the stop and the autosave's write; the days only had to be not shown slower.
Default by now has `save_parallel` and `save_checksum`, which makes the rest of the stop shorter. With 6 games per
arm the stop was faster on the base game 1719 (−15.80..−5.63 %), Anbennar 1700 (−10.69..−1.89 %) and Ante Bellum
1710 (at most −4.18 %) ([measurements](measurements.md#saving-and-continue)).

### transfer_read (loading in multiplayer, prototype)

Off by default. A player who joins a multiplayer game receives the host's save in chunks (about a hundredth of the
compressed save each). The receiver reads each chunk's payload, a long text value, with `0x170B150`,
which takes it from the token reader in pieces of at most 510 characters and joins them: each step builds a new
string of the text so far (`0x95110`, up to its first NUL), appends the piece (`0x932F0`), frees the old string and
keeps the new one. Every step copies everything read so far, so a value of n characters costs about n² / 1020 copied
bytes, plus as many bytes of `strlen`: about 14 MB for a chunk of 120 KB of text, about 1.4 GB over the 100 chunks of a save that
compresses to 9 MB, and over 20 GB for one that compresses to 37 MB.

The module replaces the 64 bytes at `0x170B456` (the copy into the new string, through the call of assign) with a
callback that moves the old string's 32 bytes into the new one and leaves the old one empty and inline
(`transfer_read_core.hpp`). The game's own append then grows one buffer geometrically, its free of the old string
frees nothing (capacity 15), and its move of the new string back is unchanged. The function's frame is fixed
(`rbp = rsp + 0x100`); the symbol of the whole function proves it and the offsets the callback writes. The two are
the same: the game's copy stops at the first NUL, and no piece holds one, because the token reader (`0x170B790`)
copies each token up to its first NUL. `"verify"` ends every moved text at its first NUL as the game's copy would
and counts the texts that had one; `"on"` does that for every 256th step, and for every step after a difference.
`transfer_read.tsv` counts the steps, the checked steps, the texts cut at a NUL and the bytes the game would have
copied, and the steps per caller of `0x170B150` (the return address above its pinned frame, as an offset from
the image base).

The function has two direct callers in eu4.exe, both multiplayer receive paths: the session's sync request
handler (the call at `0x14CB49C`, the blob of token 0x2B3; it returns to `0x14CB4A1`) and a tail jump at
`0x1527F8B` from `0x1527F20`, the read of a received chunk message, which fills a new blob at `+0x50` and reads
into it (that path returns to the caller of `0x1527F20`). No single-player path calls it directly.

What is sent does not change: the module runs only in the receiver's read, so a host or client without Bellows sees
the same messages. The test (`test_transfer_read`) runs the game's step and the module's on real strings with
eu4.exe's layout over random runs of pieces (the same text at every step, one buffer for the whole value), shows
that a piece with a NUL is cut the same way with the check, and times both on values of 16 KB to 1 MB.

In the game (the lab, 11 December 2026): a GOG host under `-hardoos` held the base game's 1795 save (74 MB of text)
in its lobby and Steam guests joined one after another, one with `transfer_read_check`, five with the module and four
without. Each join with it took 21,301 steps, all from the received chunk message's read, and left out 1.15 GB of
copies; the check read every step and found no text cut at a NUL. From joining to the loaded save took 49 s with it
and 49.5 s without (read from a log in whole seconds; at most 0.0 % slower), and the last game, with the module,
played three months in sync. On this save (about 108 KB of text a chunk) the copies cost about 0.1 s of a join; they
grow with the square of the save's size, 229 ms for each 1 MB value in the test. Both profiles have it on.

### save_parallel (saving, prototype)

Off by default; on in the Default and M&T 3.0 profiles, with `save_parallel_ahead` (below, "Profiles").

**What it solves.** `0x74FF30` writes the gamestate's text. Two loops in it write the bulk of a save one item after
another on the main thread: the provinces (`0x75163A`..`0x75172F`: for each province of the array at `+0x1CA8` of
the game state, `0x2E10` bytes apart, whose id at `+0x20` is not 0, the key `-<id>` through `0x1708870`, an equals
token, then the province's slot 8 with the writer) and the countries (`0x75174C`..`0x7517B4`: for each country of
the pointer list at `+0x1CE8`, its 8-byte tag at `+0x20` as a key through `0x1707A20`, which writes the indent, the
key, an equals token and tail-calls the country's slot 8). On the base game's 1719 save these two loops are about
60 % of the monthly autosave stop (about 0.53 s), and each item's text depends only on that item and the writer's
indent, not on what was written before it.

**What the module does.** It replaces the first instructions of each loop (a block whose declared bytes never run)
with a callback. When the loop may be taken (below), the callback splits the items into contiguous runs (8 per
thread, up to 8 threads, the process mask's count; fewer than 64 items stay with the game) and writes each run on a
worker of its own pool into a private copy of the save's memory file: the same vtable and fields, no overflow
vector, its own buffer, position 0; and a private copy of the writer (indent level, file pointer, text flag) that
points at it. A run that does not fit (the file's write sets its bad flag when the position passes the capacity and
there is no vector) moves what it has into twice the buffer, up to 1 GiB, and goes on from the item that did not
fit. Each worker takes its run's buffer from the system
(sized from the last save's run, the pages zeroed on first touch on that worker) and the module gives it back once
the run is appended or compared, so it holds no memory between saves. When every run is done the main thread appends the runs, in list order, to the
real file through its own write slot (`+0x50`), sets the loop's registers to what the game's loop leaves (the count,
the last item) and resumes after the loop. Any refusal or failure before the first append (a run that raised, a
run that still did not fit, an indent level that did not come back to the start, a worker whose locale was not the
main thread's) leaves the loop to the game, which writes every item itself, so the file is the game's in every
case. The append itself can fail too: past its buffer (94 MB) the file grows a vector, which throws when the system
has no memory. The module then takes the file back to where it stood before the append (its position, its size and
the vector's end), frees its own buffers and leaves the writing to the game as well.

The text of one item is the game's: the module calls the same functions (`0x1708870` for the key, the equals
token from the lexer's table, slot 8 of the province, `0x1707A20` for the country), and the only state they share
between items is the writer's indent (copied, and required to come back) and the file (each run has its own).

**Shared state on the way (the census).** The lab walked the static call closure of the two item writers
(`0x9D6E60`, `0x2DC6B0`) and the two key writers, depth 12, through every vtable slot of the save's `Write…`
methods: 1,362 functions, 87 globals stored. Apart from the init-once statics of the runtime, lazily made
singletons and lookup tables that exist before any save, two value holders are written on every call: `0x15BF70`
(a date holder, static `0x2458BF0`) and `0x2C59B0` (a status holder, static `0x2458E80`). Both set a field of a
static object and return it, and the caller writes it at once. The module hooks both: on a worker they return a
copy of the holder kept per thread (copied from the game's once per save), on the main thread the game's own. Five
inlined uses of the date holder in the item writers' closure (`0x4517BD`, `0x4517DF` in `0x451740`; `0x451B38` in
`0x451A40`; `0x84CBAE`, `0x84CBD8` in `0x84C820`) are replaced by blocks that do the same stores into the
thread's holder. Two other inlined uses are not reached from an item (`0x7CC980`, written once from the game
state; `0x84C5D8`, a load path). The closure also reaches `0x170D410` (the lexer's dynamic token table) through
`0x798DC0`, which makes a null government once, and a second null object at `0x2458F30` is made the same way; both
are made without a lock, so the module requires them made (non-null) before it takes a loop. It also requires the
lexer's lookup table set up and both holders' guards set.

**When it refuses.** Multiplayer (the session event; single player only until a lobby check exists), the binary
writer (ironman and binary saves; text only for now), a file whose write slots are not the memory file's, a file
without its overflow vector (the save's file always has one; the runs' appends go there) or with its bad flag set, fewer than two threads, and anything above not made
yet. Each refusal is logged once with its reason; the loop then runs as the game's.

**Beside the rest of the save** (`save_parallel_ahead`, off by default, on in both profiles). After the two loops the game writes
about thirty more sections (wars, diplomacy, statistics, ...) on the main thread, 0x7517BC to 0x751BD3. With the value on,
the pool gets both loops at the provinces' start, and the module points the game's writer at a memory file of its
own, so the main thread writes those sections at the same time. A mid hook at `0x751BD3`, after the last section,
helps with the runs left, waits, points the writer back at the game's file and appends: the provinces, what the game
wrote between the loops, the countries, the rest. The game's file changes only in that append. When anything failed
(a run, the rest not fitting its buffer, the append, which is taken back), the module resumes at the provinces' start, and the game writes
both loops and the sections itself; so the save is the game's in every case. The same step is the check: with
`save_parallel_check` on, the module always goes back, and at the end compares all the game's bytes from the
provinces on with the pieces. The store census above, rooted at `0x74FF30` itself, adds no global the workers share.

**How it is checked.** `save_parallel_check` (Diagnostics) lets the game write both loops as well: the module's runs
are made first, the game's loop writes the file, and a mid hook at the loop's exit compares the game's bytes with
the runs and logs the first difference. `"on"` rewrites one run of the first loop and of every 16th loop after it on the main thread and compares the
bytes; a difference sends the module to the game's loop for the rest of the process. Every loop adds a row to
`save_parallel.tsv` (and the sections after the loops a `rest` row, its `write_ms` the main thread's time on them):
the reason when refused, items, runs, threads, bytes, buffer growths, the write and append
times, and the compared and different bytes. The unit test checks that the runs cover every item once and in list
order for any count and thread count, the buffer sizes, that the pool runs every task once with its per-thread
preparation, and that runs written with growth on overflow and appended in order give the serial bytes.

**Profiles.** Default and `mt3` take the module with `save_parallel_ahead`: the check found 0 differences on the base game,
Anbennar, Ante Bellum and Meiou and Taxes 3.0, and on all four the autosave stop, the month turn and the file's write are faster and the
days' ticks not slower ([measurements](measurements.md#saving-and-continue)). A run's script
variables are written by `variable_write` there too; it left them to the game's function until it took a run's file,
which has no overflow vector. The binary writer (ironman and binary saves) and multiplayer stay with
the game's loops in every profile.

**Card (targets chosen before the runs).**

| Profile | Saves | Target (condition 2) | Condition 3 | n |
| --- | --- | --- | --- | --- |
| Default | base game Russia 1719, Anbennar 1700, Ante Bellum 1710 | the stop of each monthly autosave (as in `save_wake`'s card), lower; by 220–280 ms on the base game | the days' ticks, the month turn and the autosave write, at most 2 % worse | 8 interleaved runs per arm, with top-ups: 26, 12, 12 |
| `mt3` | late Meiou and Taxes 3.0, 1570 | not slower | the same | 8, with one top-up: 32 |

**Stored zip blocks, not done.** Writing a compressed save's zip entries stored would skip the deflate, but only with
`compress_autosave = yes`, it would change the file's bytes, and it would leave a file about seven times larger
until something compressed it again. `save_compress_threads` already takes most of that time.

### verifypath_session (loading)

`verifypath_listing` stopped at the ready event, because its answers rest on game and mod files not
changing. Loading a save builds the in-game interface, and that looks up thousands of textures: in the lab's
profile of "Continue" (1821 save, 10 mods) more than half of the last 3 s of an 8.6 s load were PhysFS
stat calls, about 225,000 of them through `verifyPath`.

The module `verifypath_session` (a setting, `on` or `off`, before 2.0) lets it go on. After the ready event a listing older than 30 s is read
again at its next use, so a file added or removed during a session counts after at most 30 s; a listing
read during a load is fresh enough for that load. The write directory stays with the game as before, and every
256th answer is still compared with the game's stat, which turns the module off on a difference.

Lab ("verify" of `verifypath_listing`, every answer compared): 0 differences in 648,000 answers on the 1821
save (about 102,000 after the ready event), 92,000 on a vanilla save, and 661,000 in a session that loaded the
1719 save and played on. Interleaved "Continue": 8.55 s without it, 6.79 s with it (measurements.md, "Loading a
save"), `setup.log`, `error.log`, `system.log` and `game.log` the same apart from times and counts.

### loc_index (start-up)

`0x16FAAE0` stores one localisation key in a language table. When the key's hash is in the table's sorted key array
already (a mod defining a key of the game again, or a key repeated), it walks the table's load-order array (24-byte
entries) from index 0 for the first entry with the same hash word at +0 and the same int at +0x10 (its third int
argument), rewrites two offsets of that entry when it finds one and appends a new entry when it does not. The
walk is quadratic in the number of keys: Europa Expanded: Renewed has 836,885 English keys, 75,884 of them the
game's, and the game loads the localisation twice, with ~8 s of each load in this walk (bellows#270). The base game
(126,744 keys, none defined again) and mods with tens of thousands of keys barely reach it.

A mid hook at the start of the walk answers it from an index, (hash word, int) → the first index, kept per array
and extended with the entries appended since the last call, and jumps to where the game goes with its answer:
the found entry with `rdx` = its index, or the append with `rdx` = the count. The entries' +0 and +0x10 are
written only when an entry is appended. A shorter array, or a first or last indexed entry that changed, means the
table was cleared or rebuilt, and the index starts over (`skips` counts these). `"verify"` lets the game walk and
walks as well; `"on"` does that for every 1024th key and goes back to the game's walk for good after a mismatch.
The indexes are dropped after the game is ready; a later load builds them again.

The hash-collision report (`0x16FB1C0`, once per load) has a walk of the same kind: for each run of equal hashes
in the sorted key array it walks the whole load-order array for that hash's entries (any int), in order, until
it has as many as the run is long, and copies three pointers of each into the report's arrays (the two text
offsets plus the base, and the entry's file name). A second mid hook takes those entries from (hash word, index)
pairs sorted once per report call, writes the same pointers, sets the count (`r11d`, the only register the
function reads after the walk) and jumps past the walk. A run end in the frame that does not grow, or another
frame, starts a new call and a new sort. `"on"` compares every 64th run with the walk.

Lab, Europa Expanded: Renewed, 26.11.2026: `"verify"` compared all 24,372 key walks and all 17,348 collision
runs of a start, 0 differences. Interleaved warm starts (n = 4 each): 62.40 s (59.78–63.78) without the module,
40.90 s (40.78–44.02) with it; process start → `Creating application...` 26.0 → 5.3 s, the other phases
unchanged, the game's logs the same. The key walk alone (first commit): 59.90 → 48.28 s.

### history_add (loading)

`0x7E7CD0` adds an entry to a list ordered by date. It first walks the whole list from the head to see whether the
entry is in it, then finds its place from the tail, usually at once. `0xDA66A0`, which reads one such entry,
adds it to its owner's list and to one list of all such entries. So the walk over the second list is quadratic:
with the lab's 10 mods 38,000 adds and 154 million node reads on the 1821 save, about 0.5 s on the main thread.
On vanilla it is 4,300 adds and 2 million reads. So the gain depends on the mods, and less on the save.

Mid hooks on the two adds note the entry on the thread, and a mid hook at the start of `0x7E7CD0` jumps past the
walk when the call adds that entry. The entry was allocated while it was read, so it cannot be in a list yet;
the place in the list and the links are the game's own. The second add is also reached after a key that is no
date (`name`, `war_goal`), with the owner's last entry. That is the key's new entry, unless the key made none or
its entry did not go last, and then it is one the list of all entries holds already. So that add skips the walk
only for the entry the first add just took: a few hundred short walks stay with the game. `"verify"` lets the
game walk and walks as well; `"on"` does that for every 1024th entry and goes back to the game's walk for good
after a mismatch.

Lab: `"verify"` on the 1821 save (37,995 entries), on a vanilla save (4,311) and in a session that loaded the 1719
save and played on (35,081): 0 differences. Interleaved "Continue" with `verifypath_session`: 6.79 s without it, 6.27 s with it.

### fixed_read (start-up and loading, prototype)

`0x170F620` reads a token as a fixed-point number (value × 1000, 32 bits): `sscanf("%i")` for the whole part,
false when nothing matched; without a `.` anywhere in the text the value is whole × 1000; with one, at most three
characters after the first `.` are copied over `"000"`, that buffer's leading `0`s are skipped and a second
`sscanf("%i")` reads the fraction, negated for a negative whole part; a text that starts with `-` and has a whole
part of 0 is negated once more (`-0.5`). Two `sscanf` calls under the CRT's locale per value, and the function has
some 300 callers, the reader of saved variables among them, so a big mod's save costs millions of them.

An entry hook through Anvil's chain answers only `-?D{1,6}(\.D*)?` (the whole text, D a decimal digit) with no
leading `0` before another digit, as whole × 1000 + the first three fraction digits (truncated), with the game's
sign rule; everything else (`010` and `0x10`, which `%i` reads as octal and hex, `+1`, `.5`, seven digits and more,
text after the number, dates) goes to the game's code. On that subset the two agree by construction
(`fixed_read_core.hpp`): no octal reading is possible, the game drops the fraction's leading zeros before `%i`, and
six digits keep the value inside int32. The module is on for the whole session (start-up, the menu and every save
load). `"verify"` runs the game's code on every call, returns its answer and counts differences; `"on"` compares
every 256th answer per thread and goes back to the game's code for good after a difference.

`tests/test_fixed_read.cpp` checks `Parse` against the disassembly written out in C++ with the CRT's `sscanf`:
every whole part to 9,999 and a stride to 999,999 with 18 fractions and both signs, 2 million random texts over
digits, `-`, `.`, `x`, `+`, `e` and space, and, with `SB_FIXED_READ_CORPUS`, any token list. The lab ran it on every
number token of the script folders of the base game, MEIOU and Taxes, Anbennar and Ante Bellum (8.2 million on
MEIOU and Taxes alone; 99.6 % of its distinct ones in the subset) and of five saves (38.7 million): 0 differences.
With `SB_FIXED_READ_GAME_CORPUS` it also checks both against the game's own answers, which the lab records by
running the function on eu4.exe's bytes under a CPU emulator (1,053,429 texts: 0 differences).

In the game (lab, Steam 1.37.5): `"verify"` over a start and a "Continue" found 0 differences on Anbennar (1.38 M
calls), Ante Bellum (0.85 M) and MEIOU and Taxes (15.46 M; all but about 3,000 answered by the module). Loading a
246 MB MEIOU and Taxes 1360 save took 7.01 s with the module (median of 5, 7.01–7.03) against 8.23 s without it
(median of 5, 8.14–8.41), interleaved, the same save and mod set; the sampled check compared about 60,000 answers
per run with 0 differences. On Anbennar and Ante Bellum the game spends about 0.13 s and 0.07 s in the function, so
the gain there is at most that and was not timed. The game's two other number readers (`0x1703FB0`, atoi-based, and
`0x170F7D0`) cost at most 0.16 s of a MEIOU and Taxes start together and are left alone.

### checksum_defer (loading)

Start-up queues the game's checksum task (`0x2178D0`, the body of the long task that reads the files of
`checksum_manifest.txt` and builds the version checksum shown in the menu) on the long-task pool just before the
databases load (`0x208620`). The task then reads its files while the databases read theirs, and the two take
turns on the file system's locks (the VFS lock and PhysFS's state lock). On Anbennar the databases lose about
2.3 s to that; on the base game almost nothing.

A hook on the task's body waits on an event that a hook on the end of the database load sets, and then calls the
game's body: the same files in the same order, the same digest, the same log lines (only their place in
`error.log` moves). The long-task pool has no other task while the databases load, so the waiting worker holds
up nobody. After 120 s the task runs anyway and the log says `TIMEOUT`. A third hook, on the menu's poll for the
finished checksum (`0x211100`), only logs the first time the menu took it. `"verify"` installs the same hooks and
logs the same times without moving the task, so the control arm of a series has the same hooks. The wait is in
`checksum_defer_core.hpp` and tested without the game.

What it changes for the player: the checksum is ready later in the start, but before the menu is (lab: about 3 s
before on Anbennar and 1.1–1.3 s on the base game, warm file cache), and the menu takes it in its next poll, about
2 s after `Running application`, in both arms. If the task ended after the menu was up, the menu would show
`Calculating Version...` a little longer, as on a slow disk, and multiplayer and ironman would wait for it as the
game makes them wait; the checksum itself would not change. With `-threads=1` the game does not queue the task on
the pool, the body hook never runs and the database hook only sets the event.

In the Default and M&T 3.0 profiles since the series of 5 December 2026 (measurements, "The checksum after the
databases").

GOG: `0x217890`, `0x2085E0`, `0x2110C0` on 1.37.5.2, the same on 1.37.5.0.

### listing_lookup (start-up)

On by default since 2.1 (off before); needs `verifypath_listing`. PhysFS 3.0 (the game's) asks a directory archive twice. `verifyPath`
stats every prefix of the path, and `verifypath_listing` answers those stats from listings. A missing *last*
component still passes (a file may be opened for writing), and then:

- `getRealDir` (`0x19FAD70`; `PHYSFS_exists` and `PHYSFS_getRealDir`) calls the archiver's stat on the full path
  (`call [rax+68h]` at `0x19FAE7D`) and only tests the result; its stat buffer is a local nobody reads;
- `PHYSFS_openRead` calls the archiver's `openRead` (`call [rax+40h]` at `0x19F8072`). For a name that is not
  there the DIR archiver's `CreateFileW` fails, it stats the same path once more and sets the error code it had
  (`0x1A071D0`, PhysFS's `doOpen`): two system calls per root, under PhysFS's state lock.

Every root whose folder holds the parent pays these calls. The game's enumeration calls `getRealDir` for every file
of a folder a mod replaces (`replace_path`), and every file opened from a later root fails first in each earlier
mod folder that has its parent folder. In the lab's Anbennar start that is about 3,500 failed opens for the loader
and about 20,700 for the checksum task, whose 9,372 flattened paths fail in two or three roots each. On the base
game without mods nothing reaches these calls.

The module replaces both blocks and decides with `verifypath_listing`'s listings and rules (only the DIR archiver,
never the write directory, unusual names to the game, and so are device names such as `NUL` or `CON.txt`, which no
listing holds but the file API can find). The stat gives rc 1 for an existing name and rc 0 with
`NOT_FOUND` otherwise, and sets the flags the game's `test eax,eax` would (the next instruction is a `jne`).
`openRead` answers only "not found" (null and `NOT_FOUND`, the code the game's failed `CreateFileW` gives for
`ERROR_FILE_NOT_FOUND` and `ERROR_PATH_NOT_FOUND`); an existing name always goes to the game, which opens it
through the real API. Every 256th answer is asked of the game as well, and the game's answer is the one returned;
a difference turns the module off. `"verify"` does that for every answer. The module stops at the ready event.
What it does not keep: the Win32 `GetLastError` value after a "not found" (the game reads PhysFS's code). Counters
in `anvil.log`: `listing_lookup stat` and `listing_lookup openRead`.

GOG: `0x19E4AFD` and `0x19E1CF2` on 1.37.5.2 and 1.37.5.0.

Lab (series `vfs1`, 10 November 2026, measurements.md "PhysFS lookups from listings"): Anbennar 22.08 → 18.86 s to
`Running application` (medians of 5, ranges apart), base game 11.65 → 11.58 s (noise). Per Anbennar start the stat
block saw about 200,000 calls and answered 46,000 "exists" and 25,000 "not found"; the openRead block saw 146,000
and answered 28,000 "not found" (the game's own opens of the other 118,000, ZIP members among them). `"verify"`: 71,720
stats and 28,198 opens compared on Anbennar, 5,545 stats on the base game, 0 differences.

### tick_profile (diagnostic, simulation)

Off by default. Where the daily tick spends its time, without a sampler.
`0x758430` runs one game day: the daily part `0x75BBE0`, the monthly tick
`0x75D690` on the first of a month and the yearly tick `0x75E260` on 1 January.
Between their stages it calls `0x769EA0` (draw a frame if enough time passed)
from about 40 fixed places. Both functions are hooked at their entry only to
observe: the day is cut into segments at the `0x769EA0` calls, named by the
return addresses at both ends, and the time inside `0x769EA0` is counted apart.
Every 5 s the module writes `tick_profile_segments.tsv` (from, to, calls,
total and max ms), `tick_profile_frames.tsv` (per checkpoint) and
`tick_profile_days.tsv` (date, ms, frame ms, checkpoints per game day), and
`tick_profile_segments_first.tsv`: the segments of the days dated the 1st of a
month only (a day row carries the date before it moves on, so the monthly tick
is in a month's last row and the 1st is the day after it). The
logic is in `tick_profile_core.hpp`, tested by `tests/test_tick_profile.cpp`.

`tick_profile_classes.tsv` sums the days by class (1 January, 2 January,
1 February, another 1st, another 2nd, any other day) in two conventions:
`entry` classes a call by the date on entering `0x758430`, `after` by the date
after it, so the call that runs the monthly tick is a month's last day in
`entry` and a 1st in `after`. Each row has the days, total, frame and tick ms
and the mean, median and maximum tick ms; `odd_days` counts calls whose date
did not move by exactly one day (a load). The classes are in
`src/modules/day_kind.hpp`, shared by the probes below and tested by
`tests/test_day_kind.cpp`.

Lab (Russia 1719 save driven to 1770 at speed 5 with the defaults plus this
module, normal CPU affinity; lab `docs/simulation-profile.md`, "Etapy dziennego
ticku"): the year's tick time does not grow with the campaign up to 1770
(16-19 s in calm years, 22-32 s in some); frames drawn inside the tick take
8.5-18.5%; one segment, from inside `0x75B4B0` (the pool job `0x77D8A0`) to the
next checkpoint of the daily part, takes about half of the tick without frames.

That segment holds the AI pool job: `0x75B4B0` sorts the per-country AI objects
(`gamestate+0xB78`) by tag, not by cost, and runs `0x77D8A0`, a parallel_for
whose item is `0xB0FA0`, one country's daily AI. The module also hooks both to
observe and writes `tick_profile_jobs.tsv` (per job: wall time, items, item sum
and maximum, threads, main-thread and busiest-thread time, and the lower bound
max(longest item, sum / threads)) and `tick_profile_countries.tsv`. Lab, 1719 to
1730, 6 workers per pool: the job is 47% of the tick (112.9 s of 239.2 s), the
busiest thread is busy for 111.2 s of it, the lower bound is 98.5 s, and one
country takes 17% of all AI time. A better order would save at most ~6% of the
tick; making the heaviest countries' AI cheaper is where the time is.

### army_search_profile (diagnostic, simulation)

Off by default. About half of the per-country daily AI (`0xB0FA0`) is
`0x1022B0`, called from `ai_army.cpp` (`0xEAB50`): a priority-queue search
over the province graph with a scoring functor (`param_1`, vtable
`0x1C3CD98`) for one army (`param_3`); it returns a province and a score
(`*param_5`), fills a path (`param_12`) and clears two arrays sized by the
province count on every call. The module hooks it only to observe and writes
`army_search.tsv` (calls, time, armies, keys, and per key whether the result
and score equal the previous call's) and `army_search_days.tsv`. At
anvil-game's session event (a save loaded or left) it forgets the per-army
keys, because the new game's armies can reuse the old ones' addresses:
`session_events` counts those events (a load gives two: the old game ending and
the new one starting), `armies` and `keys` describe the current game,
and the other counts run over the whole process.

Lab (Russia 1719 to 1725, defaults plus this module; lab
`docs/simulation-profile.md`, "Wyszukiwanie armii AI"): one search per AI army
a day (about 85), 546 µs on average, 53.5% of the AI time; 92.6% of searches
return the same province and score as the day before. Returning yesterday's
answer would change the AI in the rest, so that is not a Bellows module; the
exact routes left are inside the scoring functions (`0xF8EA0` 34%,
`0x96F860` 23%, `0x102140` 22.5% of the search).

### score_probe (diagnostic, simulation)

Off by default. Asks whether the scoring work inside the AI army search could
be remembered within a game day with the game's own answers. It hooks, only to
observe, `0x96F860` (a method of the search's scoring functor: can the unit
move into a province), `0x102140` (army strength against a province) and
`0x1998F0` (a per-province table value at a date delta). Per call the inputs
become a key, with and without the army or unit; a memo per thread, cleared at
each new game day (no lock on the game's hot path), counts keys that come back
and whether the output is the same. `score_probe.tsv` has one row per function.

Lab (Russia 1719 to 1722; lab `docs/simulation-profile.md`, "Czy funkcje
oceniające da się zapamiętać"): every repeated full key gave the same output
(0 differences in 23.4 million repeats), but only `0x1998F0` repeats often
(55% of 32.9 million calls), worth about 1-2% of the tick; leaving the army or
unit out of the key changes the output (0.25-5.6%), so no function can be
shared between armies. No module followed.

### monthly_probe (diagnostic, simulation)

Off by default. Where the monthly tick spends its time and whether its loops
could run on several threads with the same game. It hooks, only to observe,
the monthly tick `0x75D690`, the per-country (`0x2F36C0`), per-province
(`0x9F35C0`) and unit (`0x763470`) updates it runs in serial loops, the
nearest-own-port table `0x350B80` (rebuilt for every province of the map by
each country's monthly update), the modifier-list merge `0x8EA420` and the
game's Mersenne Twister `0x14C71B0`. Random draws are counted per context: a
loop whose items draw from the shared generator gives a different game when
the items run in another order. Per merge it records the shape (dense or
sparse lists, counts, entries that take the linear scan of the destination)
per context, scan size and call site. The daily country update `0x2EE280`,
its largest parts and every call site of the modifier calculation (`0x327DC0`,
with the caller's source file it is given) are also timed per day class, from
the date on entering the daily tick as in `tick_profile`'s rows: dated the 1st
of a month, dated a month's last day (the call that runs the monthly tick) and
the others.

Lab (Russia 1719, 360 s): on the day dated the 1st the daily country update
takes 48.8 ms instead of 7.8 ms. About 90 countries have their modifier flag
`+0x2882` set after the monthly tick, and the daily update then runs
`0x93FE30` (+18 ms) and the modifier calculation from `country.cpp:9210` (+13 ms,
almost all in the full recompute `0x93D130`) for each of them, a day after the
monthly tick recalculated the modifiers of all 1,378 countries.
`monthly_probe.tsv`, `monthly_probe_countries.tsv`, `monthly_probe_merges.tsv`
and `monthly_probe_days.tsv` every 5 s.

The per-country monthly update is split by whether the country owns a
province (`+0x1344` above 0) when its update starts: rows
`country_month_alive` and `country_month_dead`, and `dead_ms` and
`dead_countries` per tick in `monthly_probe_ticks.tsv`. The modifier
calculation `0x327DC0` and the estate recalculation `0x720620` are counted per
call site, bool argument (`0x327DC0`'s third) and day class in both
conventions of `tick_profile_classes.tsv`, with the calls that repeat a
recalculation of the same country within one game day, in
`monthly_probe_recalc.tsv`.

Lab (Russia 1719 to 1730 and the 1821 autosave in observe mode; lab
`docs/simulation-profile.md`, "Tick miesięczny"): the monthly tick is about
19% of the tick (270 ms a month). 99% of the country updates draw from the
game's generator (1.07 million draws in 10.8 years), so that loop cannot run in
parallel and give the same game; the province updates draw rarely but do
(0.2% of calls); the unit update draws nothing and spends 89% of its time in
one merge site (each country's dense list of about 700 modifiers added to
every unit's list with a linear scan per entry, 44,000 compared entries a
call), which `modifier_merge` targets. The port table was put at 0.5% of the run
from averages; month by month it is far more on the 1821 save (see `port_table`).

Six functions the ticks call many times are also timed per call, per day
class and per thread (the thread that runs the daily tick, and the others), as
rows `<rva> main` and `<rva> workers` of `monthly_probe_days.tsv`: a
province's modifier recalculation `0x9F9500`, with the fill of its modifier
object `0x960330` (the rest of the call is the object's reset) and the fill's
buildings slot `0x95DCC0`, the government reform attribute
test `0x7A6020`, the same-federation test `0x373DC0` and a region's seasonal
interval test `0xA5AB80`. Each call pays two `QueryPerformanceCounter` reads;
the row `qpc_pair_ns` gives what a pair costs, measured once at the start, so
the time of a short function can be read without it. The merge hook above and
the inner parts run inside `0x9F9500` too, so its row includes their
observation.

### province_loop_probe (diagnostic, simulation)

Off by default. How much of a day the script loops over provinces spend on
provinces their limit rejects, and whether an index of province flags could
skip them. It hooks, only to observe, the every-province effect `0x6367A0`, the
any-province trigger `0xC1F860`, the every-owned-province effect `0x63C2B0` and
the continent and province-group scopes `0x635040` and `0x632B60`. Per call it
records the provinces walked (every province; up to the first true one; the
owned list), the candidates that reach the limit (template flag `+0x228` bit 3
set; for the trigger also `+0x229` bit 3 clear; both from prefix counts built
once per province array), those that pass it (mid hooks where the loop body
starts), the limit's shape (no province flag test, one inside it, or one as its
first trigger, through nested ANDs; `province_loop_core.hpp`, tested by
`tests/test_province_loop.cpp`), inclusive time and time without nested loops.
The times include the probe's mid hooks (some tens of ns each): one per body
run of the effects and one at the trigger's exit, where the slot it stopped at
gives the walked count, none per candidate. Totals per loop, shape and day
class go to `province_loop_probe.tsv`, per share of passing candidates to
`province_loop_ratio.tsv`, the heaviest call sites to
`province_loop_effects.tsv`; on days that start on a 1st a histogram of the
provinces' two flag-vector lengths goes to `province_flags.tsv`.
`province_flag_index` hooks the same two walks and serves the flag-first ones
without the game's walk, so the probe's walked, candidate and pass counts
describe the game's own walks only with that module off.

### alloc_probe (diagnostic)

Off by default. Replaces the imports `HeapAlloc`, `HeapReAlloc` and `HeapFree`
with counting links that call on. Diagnostics comes after the mimalloc module,
so this link is inside mimalloc's: while mimalloc serves the game it sees only
what mimalloc passes on. Per thread (the daily tick's thread is `main`), day
class and size class (log2 of the bytes) it counts allocations,
reallocations, frees and bytes, and times every 16th call for an estimate of
the time, an upper bound (the two QPC reads cost about as much as a small
block); `alloc_probe_threads.tsv` and `alloc_probe_sizes.tsv`. Threads past the
first 63 share one slot under a lock.

### stat_probe (diagnostic)

Off by default. Hooks PhysFS's platform stat `0x1A061D0` at its entry and
replaces the imports `GetFileAttributesExW` and `GetFileAttributesA`, only to
count and call on. With the other modules' answers in place (`attr_cache`'s
link is outside this one) it counts what still reaches the system: stat calls
per key of three return addresses and phase (`start` to the main menu,
`menu_load` to the first session, `game`, `reload`), with failures and time,
in `stat_probe.tsv`, and the import calls per phase and return address in
`stat_probe_imports.tsv`. The stack walk for a stat's key runs before its
timed call; an import call from the game itself is keyed by its return address
without a walk.

### parfor_probe (diagnostic)

Off by default. The game's parallel loops come from one template: the caller
builds a work set with behaviour 2 (it takes items itself while it waits),
starts it with `0x1798A0` and waits in `0x179E90`. The start queues the
machine's threads − 1 tasks whatever the item count, each with a few heap
objects and a signal; the tasks and the waiting caller claim one index at a
time, and the caller's wait ends when the finished count reaches the last
index, spinning without a pause once every index is claimed. The probe hooks
both entries and calls on. Per loop it records the count, the tasks queued,
the start's time (dispatch) and the wait's time. For behaviour 2 without an
end function it also hands the start its own item function, which keeps a
copy of the game's and calls it with the same index and abort flag on the same
thread, and times every item: the items the caller and the tasks ran, their
times, the first item a task started (the wake-up) and the end of the last
item, so the caller's final spin follows. A check at install calls a
`std::function` of this build the way the game's code does (slots 0, 2 and 4,
the callable at `+0x38`); if it differs, items are not timed. The wrapper adds
tens of ns per item. Keys: the start's return address (one per loop body), the
day kind and whether the caller is the daily tick's thread or a task (a loop
inside an item); `parfor_probe_sites.tsv` and, per item-count class,
`parfor_probe_sizes.tsv`, both with the days of each class, every 5 s.
`slower_than_serial` counts the loops whose wall time was above the time of
all their items together.

### attr_cache

Ported in the lab's "negative" policy only: `GetFileAttributesExW` and
`GetFileAttributesA` (the game's only attribute imports) through Anvil
`replace_import`; "not found" answers remembered for paths inside the game
folder and the enabled mods' folders (11 roots), never for the user folder.
Verify start `sb-attr-verify-4` (other modules at defaults): 75 389 queries
before the ready marker (the lab counted ~1.05 M before `verifypath_listing`
and `exists_index` existed), 12 491 real misses, 7 682 would-be hits —
0 mismatches — whose real API calls took **114 ms** in total across threads;
55 216 queries were outside the roots. The hook itself costs a full-path
conversion and a lookup on every query, so the net effect is about zero:
**off by default**, kept for verification.

The skipped queries are almost all PhysFS `verifyPath` component checks in the
write directory (`Documents\…\Europa Universalis IV\gfx`, `\common`,
`\history`, …), which `verifypath_listing` deliberately does not answer. The
write directory is not static: the game regenerates `gfx\flags\flagfiles_*.tga`
there and writes `shadercache`, so a "not found" cache for it would need
invalidation on the game's own directory/file creation. Not implemented;
estimated at most ~1 s summed over threads (hook time / query count), not
measured on the critical path.

### ram_prefetch

Potential first: diagnostic `zip_profile` (off by default; wraps the ZIP
archiver's Io read slot) in start `sb-zipprof-2` with all other modules on:
the game's **main thread** spent **2 748 ms in ZIP member reads (1 216 MB)**,
another thread 567 ms (274 MB).

Ported from the lab with these hooks: OpenArchive / OpenRead / CloseArchive
slots of the ZIP archiver table (`patch_bytes`, expected pointers). Workers
read and decode members into buffers; OpenRead wraps the game's Io and serves
the buffer. Same safeguards as the lab: the local header is cross-checked with
the central directory; CRC-32 is computed over the whole output; at open the
game's own entry (method, CRC, sizes) must match; anything else goes to the
original Io. An Io that is not the archiver's own (its read is not the ZIP Io
template's, so another plugin in the openRead chain made it) is left as it came
and counted in `skips`. Differences from the lab:

- Prefetch starts at plugin load, in first-use order, instead of when the game
  mounts an archive.
- A buffer leaves the memory budget when the game takes it; a second open of the
  same member reads through the original path.
- DEFLATE uses the game's own `tinfl_decompress` (pure miniz code, worker-owned
  state) instead of zlib, so there is no new dependency; CRC-32 comes from
  `ntdll!RtlComputeCrc32`.
- The member list is an access profile learned per mod set
  (`<key>.zip.txt`, "archive\tmember"); a game-folder base layer is shipped
  (`plugin/profiles/<build>.zip.txt`, 2 523 members of 120 DLC archives).

Results (EU4 1.37.5, the lab's mod set):

- Learning start: 2 740 opens, 2 523 unique members, the same counts as the
  lab's observer run.
- Verify start `sb-ram-verify-1`: 2 523 served, 13 474 byte comparisons with
  the game's reads, 0 mismatches; 217 second opens read by the game itself.
- On: all 1 478 MB decoded ~0.6–0.7 s after load (decode 4.7–5.3 s summed over
  8 below-normal workers). The main thread's ZIP read time fell from 2 748 ms
  to 1.2 ms (`sb-ram-on-prof-1`).
- Series `sb-ram-ab3` (3 + 3 interleaved, warm, learned profiles kept):
  **12.24 s** median (11.98 / 12.24 / 12.50) vs 15.16 s without
  `ram_prefetch` (15.14 / 15.16 / 15.66); the ranges do not overlap.
  `setup.log`, `error.log` and `system.log` are identical between the two
  variants.
- Memory: with a 2 GB budget the whole profile is resident before the game
  takes the first member (peak not-yet-taken 1 478 MB).
- Budget (`[ram_prefetch] budget_mb` in `config.toml`, 64–8192 MB, override
  `EU4SB_RAM_PREFETCH_BUDGET_MB`): workers wait while the not-yet-taken bytes
  would exceed it. Series `sb-budget-1` (3 × 3 interleaved, warm):
  - 2048 MB: 11.97 s median (11.70 / 11.97 / 12.22); everything decoded after
    669 ms.
  - 1024 MB: 11.95 s (11.70 / 11.95 / 12.22); everything decoded after 2.7 s,
    and the budget was full at its peak.
  - 512 MB: 12.23 s (11.68 / 12.23 / 12.47); 3 members were not ready in time.

  1024 and 2048 MB are equal within the noise, so the default is **1024 MB**.

Next: cold-start check with all modules. The first attempt after a reboot
(15.10, `sb-cold-all-1`, 74.6 s) ran with a stale Anvil 0.1.0 build that
skipped the plugin (manifest requires `>=0.2.0`), so it measured Anvil alone.
### Real game folder

Anvil and the plugin installed in the Steam game folder (no junction copy),
`eu4.exe` started there with Steam running and the launcher's working
directory, fresh plugin data (shipped base layers), removed after each start
(lab harness `anvil-smoke.ps1 -RealGameFolder`; warm, one start each):

| Start | Running application |
| --- | ---: |
| without Anvil (`sb-real-vanilla-1`) | 33.60 s |
| Anvil + plugin, first start (`sb-real-1`) | 14.91 s |
| Anvil + plugin, again (`sb-real-2`) | 11.91 s |

In the first start `open_warmup` took 5.5 s (these paths had not been opened
since the reboot); in the second 74 ms. All modules loaded, `ram_prefetch`
served 1 478 MB with the 1 GB budget; `setup.log`, `error.log` and
`system.log` are identical to the start without Anvil.

Through the Paradox launcher (`sb-launcher-1`, `-3`, `-4`, `-5`): Steam opened
the launcher and Play was clicked through UI automation. `eu4.exe` was started
by `Paradox Launcher` and the plugin loaded with all default modules each
time, with fresh plugin data (shipped base layers). Starts are timed from the
game process's creation:

| Start | Running application | `open_warmup` | `ram_prefetch` workers |
| --- | ---: | ---: | ---: |
| `sb-launcher-1` | 17.77 s | 6 093 ms | 6 865 ms |
| `sb-launcher-3` | 17.27 s | 5 556 ms | 6 709 ms |
| `sb-launcher-4` | 13.81 s | 100 ms | 5 381 ms |
| `sb-launcher-5` | 13.72 s | 89 ms | 5 449 ms |

The game logs are identical to the start without Anvil, and the launcher left
`dlc_load.json` unchanged.

- **Slow warm-up:** the slow `open_warmup` runs were the first starts after a
  break. A direct start shows the same (`sb-real-1`: 5.5 s), so it is not
  launcher-specific.
- **Launcher slower with warm files:** 13.7–14.8 s, against ~11.9 s for direct
  starts. Launcher starts load the Steam overlay (`gameoverlayrenderer64.dll`,
  `steamclient64.dll`, checked 8 s after the process appears); a direct start
  (`sb-real-3`, 11.97 s) loads neither. That the overlay causes the difference
  is a hypothesis.
- **Plugin gain through the launcher:** without Anvil 30.87 s and 30.08 s
  (`sb-launcher-van-1`, `-van-2`), interleaved with `sb-launcher-6` at
  14.79 s; the game logs are identical.
- **Click timing:** a Play click while the launcher was still syncing at
  start-up did not launch the game (`sb-launcher-2`).

### Gameplay

`sb-play-2`: Anvil and the plugin in the game folder, the 1719 Russia save,
five in-game years at speed 5 played through UI automation (37 popups
answered), then exit through the game menu. The game wrote 5 yearly autosaves
and showed no crash, error dialog or broken graphics. `error.log` holds only
the mod-script errors already seen without the plugin. `sb-load-1`: the
1724.1.1 autosave written in that session loads correctly. The starting save
was unchanged after both sessions, and the game folder was clean.

Still open: the cold start with the plugin.

## 6b. Plugin API 2 for Anvil 1.0 (D)

Bellows moved to Anvil's plugin API 2 (Anvil design §5, §8, §9, §11) before
Anvil 1.0 and is released together with it; API 1 is gone, so this release
needs Anvil 1.0 (`api = 2`, `anvil = ">=1.0.0"`, `affects_gameplay = false`).

- **Symbols.** `plugin/symbols.toml` replaces `src/build.hpp`: 44 symbols for
  `eu4-1.37.5-steam-win64`, each with the bytes the module used to check
  itself. PhysFS functions are `export` symbols instead of `GetProcAddress`.
  Globals and struct offsets the modules read come from `values` on code that
  uses them: the game root and its date offset, the trigger registry, the
  keyword dictionary and the run-time token vector, the range walk's map
  object, bonus value and its two float constants (the values equal the RVAs
  of `build.hpp`). The ZIP entry offsets (0x46, 0x48, 0x50, 0x58) and the other
  struct layouts stay constants in code. `plugin/symbols.lock` comes from
  `anvil check plugin --exe <eu4.exe>` on the Steam 1.37.5 executable (SHA-256
  `9AD3EFE1…771A`); CI checks that it matches `symbols.toml`.
- **Verification moved to Anvil.** Anvil checks every symbol before the DLL
  loads; a mismatch skips the whole plugin with the symbol and byte in the log.
  Up to 0.7.0 a mismatch turned one module off.
- **Changes** (C++ wrapper `anvil.hpp`): IAT slots → `replace_import`; the
  `exists_index` vtable slot and the ZIP archiver/Io slots → `swap_pointer`
  (each call reads the chain's `previous`); call sites → `redirect_call`
  with one detour per site, so each passes on through its own `next`; range
  hooks → `hook_function` with typed `HookOf<sym::…>`. The verifyPath stub
  (`alloc_near_image` + `patch_bytes` over `call [r9+68h]; mov ebp,eax`) is a
  `replace_block` on the 6-byte block: the callback calls `SB_VerifyPathStat`
  with rcx/rdx/r8/r9 and writes eax and ebp.
- **One module fails alone.** Changes requested in `load()` are staged and
  enabled together after it returns. A refused change throws `anvil::Error`
  out of that module's `Install`; its `sb::Undo` removes the changes the module
  had already requested, and the other modules load.
- **Readiness.** `[[dependencies]] anvil-game ^1`: the `anvil-game.ready`
  handler sets `sb::g_gameReady` (the hot paths read it like the old marker
  byte) and starts a thread for the profiles and the report, since the event
  runs on the game's main thread.
- **Modules.** Since 2.0 every feature is an Anvil module (`[[modules]]` in
  `plugin/plugin.toml`, Anvil ADR 0011 and 0013, Anvil 1.23), and its switch is the only
  one: `load()` asks `Host::module(name)` for its handle and installs the module through
  it, so its changes have the module as their owner and the player turns it on or off in
  Anvil Manager or the overlay (`enabled_modules` / `disabled_modules`). A module Anvil
  reports off is not installed. `group` orders the modules (Start-up, Loading, Simulation,
  Saving, For testing). `verifypath_session` is a module without code of its own: it lets
  `verifypath_listing`'s hooks go on after the ready event.
- **Diagnostics.** One module, off by default, holds the lab's tools as its settings: the
  seven profiles (installed through the Diagnostics handle when chosen) and, as advanced
  settings, a `<module>_check` per feature that had a `verify` mode, which makes that module
  run as `verify` (`src/module_switch.hpp`). With Diagnostics off, no profile or check runs,
  whatever the settings say.
- **Retired settings.** The mode settings of 1.x (`<module>` = on / off / verify,
  `verifypath_session` = on / off) are `[retired.<name>]` in `plugin/settings.toml`
  (ADR 0013, point 4): at the first start of 2.0 Anvil turns `off` into `disabled_modules`
  and, for a module off by default, `on` / `verify` into `enabled_modules`, before it
  resolves the modules, and removes the values from the player's file. Bellows itself writes
  no `anvil.toml`.
- **Settings.** `plugin/settings.toml`: every setting names its module (`module`):
  `mimalloc_scope` (until the main menu or the whole session), `ram_prefetch_budget_mb`
  (int, 64–8192), `frame_pacing_interval_ms`, `frame_pacing_input`,
  `frame_pacing_outer_fps` (int, 0–60, 0 off), `frame_pacing_hud_ms` (int, 0–1000, 0 off), `save_compress_threads`
  (bool, `save_compress_parallel` of 1.x, retired) and the Diagnostics settings. All are `restart = true` except
  `frame_pacing_interval_ms` and `frame_pacing_input`, which change while the game runs (see
  frame_pacing). Overrides are `ANVIL_BELLOWS_<NAME>`.
- **No migrations from 0.7.0 and earlier.** 1.x moved `anvil/data/bellows/config.toml` to
  `settings.toml`, moved `anvil/data/eu4-startup-boost/` to `anvil/data/bellows/` and named a
  set `EU4SB_<NAME>` with its replacement; 2.0 does none of it. A `config.toml` still in the
  data folder gets one info line at each start (it is no longer read) and stays as it is.
- **Build.** The `AnvilPlugin` CMake package (`anvil_add_plugin`, `anvil gen`,
  the plugin folder in `build/plugin/bellows/`), from the SDK archive of a
  pinned Anvil release (`SB_ANVIL_VERSION` with its SHA-256; 1.0.0 since
  [#28](https://github.com/happy-dwarf-team/bellows/issues/28)).
- **Not run in the game yet** at the time of the port: unit tests, a load test
  of `bellows.dll` against a stand-in host (`tests/test_plugin_load.cpp`), and
  `anvil check --game` on a copy of `eu4.exe` (Bellows after `anvil-game`, no
  overlap).

## 6c. Start-up benchmark participant (D)

Anvil's start-up benchmark (Anvil `docs/spec/benchmark-v1.md`) runs starts of
the game without and with a plugin, each quitting itself once the game is
ready, and reports the times. Bellows takes part through the core service
`anvil.benchmark` v1 of Anvil 1.4 (`src/benchmark.hpp`); the manifest keeps
`anvil = ">=1.0.0"`, and on an older Anvil the lookup returns nothing and every
call does nothing.

- **Fields.** `load()` declares them all, whatever the modules' modes: every
  module's mode in the packed `int` fields `modes.0`, `modes.1`, …
  (`src/mode_slots.hpp`), a readable `<module>.mode` (enum `off` / `on` /
  `verify` / `startup` / `failed`) only for `mimalloc`, `frame_pacing` and
  `never_throttle`, and the
  numbers of the module's `anvil.log` lines as `int` counters: the LogStats
  counters (`requests`, `hits`, `misses`, `skips`, `verifications`,
  `mismatches`, and the one printed as "extra" under a name of its own, such
  as `exists_index.listings`), `open_warmup.*` and `ram_prefetch.*` with their
  finish times in `ms` and the profile they used as an enum
  (`open_warmup.profile`: `learned` / `base_and_mods` / `all_list`;
  `ram_prefetch.profile`: `none` / `learned` / `base`). A module that is off
  or did not report leaves its fields `null`. A name keeps its meaning; a new
  meaning gets a new name. The log lines are unchanged.
- **Packed modes** (Bellows 3.0, #353). Anvil takes at most 128 fields from a
  plugin, and 2.x used them all with one `.mode` per module, so 30 modules
  had none. Now every module of `plugin.toml`'s `[[modules]]` has a slot of
  3 bits: slot *i* is bits `3 × (i mod 17)` of `modes.<i div 17>`, valued
  0 `off`, 1 `on`, 2 `verify`, 3 `startup`, 4 `failed`; a field written in
  octal is one digit per module, its last slot first. 17 slots (51 bits) keep
  a field below 2^53, which a JSON reader parsing numbers as doubles reads
  exactly. The slot list is append-only: a new module takes the next slot
  wherever it stands in `plugin.toml`, and a removed module keeps its slot,
  which reads `off`. `tests/test_plugin_load.cpp` pins the slots of 3.0 and
  checks that every module has one. The Diagnostics profiles are settings,
  not modules, and have no slot; `anvil.log`'s `[bellows] modules:` line
  still names every mode.
- **When.** The modes are set in `load()`; the other values on the
  ready-report thread, next to each module's log line. `done()` ends that
  thread, after the profiles are saved and every report is made.
- **Learning.** `open_warmup` without a learned profile for the mod set
  (`base_and_mods` or `all_list`), or `ram_prefetch` building its first
  profile, calls `learning("new_mod_set")`: the start is discarded and
  replaced.
- **Open cost.** `open_warmup` reports the files it opened and its wall time
  (`open_cost(opened, finish_time)`); in the arm with Bellows this is the
  start's open cost that tells warm starts from cold ones. Without a finished
  warm-up there is none, and the Manager falls back to Anvil's measurement.
- **Tests.** `tests/test_plugin_load.cpp` gives the plugin a stand-in service
  that refuses what Anvil refuses (names, kinds, limits, a set before declare
  or after `done()`) and checks the modes, some counters and the single
  `done()`; the `old` scenario has no service.

## 6d. The GOG build 1.37.5.2 (D)

Anvil 1.7 knows the GOG `eu4.exe` 1.37.5.2 (`eu4-1.37.5.2-gog-win64`,
SHA-256 `D29CF745…5319`) and lets one `symbols.toml` list several builds
(Anvil design §5.2, [anvil#160](https://github.com/happy-dwarf-team/anvil/issues/160)).
Bellows declares both builds and needs Anvil 1.7 (`anvil = ">=1.7.0"`, SDK
1.7.0): an older Anvil rejects the `builds` key and skips the plugin.

- **Same code, other addresses.** Every symbol was matched to the same
  instructions in the GOG executable: functions through `.pdata` and their
  disassembly with addresses masked, leaf code by the gap between two matched
  functions, pointer slots by the matched target and the neighbouring slots.
  The function `modifier_merge` hooks has a twin whose first bytes are the
  same (the one that subtracts a modifier list), so whole bodies were
  compared. 72 symbols keep their bytes
  and only move; 20 differ only in RIP-relative or call displacements (and
  one absolute table address in `nested_frame_threshold`) and get their bytes
  per build. No value with a size differs, and the numbers in the functions
  around every symbol are the same apart from addresses, so the struct
  layouts written in the modules (`range_witness`, `trigger_intern`,
  `token_dict_profile`, `metascript_*`, `modifier_merge`, the ZIP entry) hold
  on both builds, as do the sizes the code relies on (a province 0x2E10
  bytes, the map, the game root's province and country arrays). The offsets that do differ
  in that code (the application at `+0xB48`/`+0xB38`, the session's speed
  object at `+0x418`/`+0x408`) are not ones Bellows reads.
- **Profiles.** The shipped base layers are lists of files in the game
  folder, so `plugin/profiles/eu4-1.37.5.2-gog-win64.txt` and `.zip.txt` are
  the same lists under the GOG build's name. Files of DLCs a copy does not
  have are skipped, as on Steam.
- **Lock.** `anvil check plugin --exe` once with each build's `eu4.exe`
  writes `symbols.lock` format 2 with one check per build.
- **Live check (2026-11-02).** A copy of the GOG game (folders as junctions,
  without Steam's environment), Anvil 1.7.0 from its release, Bellows and
  Tongs from their branches, `range_witness = "verify"` and
  `save_compress = "verify"`, a private profile with `compress_autosave =
  yes`. Anvil: `game build: eu4-1.37.5.2-gog-win64`, 4 loaded, 0 failed, 0
  skipped; every start-up module ran (`open_warmup` with the GOG base layer:
  11 175 opened, 238 files of DLCs this copy lacks failed; `ram_prefetch`
  2 433 of 2 523 members failed for the same reason) with 0 mismatches in
  their verifications. The Russia 1719 save, loaded from the menu, ran at
  speed 5 to 1720-01-03 (292 days, 23.8 s): `range_witness` 96 453 calls,
  86 946 answers compared, 0 disagreements, 0 differing values;
  `modifier_merge` 63 verifications, 0 mismatches; the autosave of
  1720-01-01 (3 members, 61.6 MB gamestate) the same bytes as the game's own
  compression, and a valid zip.

## 7. Open questions (Q)

None at the moment. Work after 1.0 (`save_compress_threads`
on by default, the GOG build 1.37.5.0) is listed at the end of
[#90](https://github.com/happy-dwarf-team/bellows/issues/90).

Answered: since 0.11.0 `startup` is the default and `mimalloc` has stayed a
Bellows module. With `startup` the year was not separable from `off` (series
below), so the cost in play that would have called for a plugin of its own
was not found. The question and the series:

- Whether `mimalloc` should be its own plugin (it stays active during play,
  unlike the start-up-only modules). In the lab (Russia 1719, year 1720 at
  speed 5, interleaved), the year took 22.06 s with `mimalloc = on` and
  20.84 s with it off (+5.9%, n = 5 and 6). The `startup` mode hands new
  blocks back to the Windows heap at the game-ready event, before a save is
  loaded; frees and sizes still go to the block's owner, and a realloc of a
  mimalloc block moves it to the Windows heap. Whether that keeps the start-up
  gain without the cost in play is measured before the default changes.
  First lab run of `startup` (11 valid trials per arm, interleaved): the year at
  21.28 s (not separable from `off`), start-up 12.52 s against 13.58 s with
  `off`, but 0.3 GiB more commit than `on` from the first save load and
  +0.37 GiB at each further load. Nothing allocates from mimalloc after the
  switch, so nothing ran its delayed purge; `mi_collect(true)` on the main
  thread at the ready and session events now returns those pages (offline:
  261 → 20 MiB for blocks of live threads freed on another thread). With it
  the year was no longer slower than with `off` (21.23 against 21.69 s), but
  the first save loaded from the in-game menu still added 0.46 GiB:
  anvil-game 1.5 published no session event there (Anvil 1.5.2 and later
  do, and Bellows needs 1.23). So the frees of
  mimalloc blocks after the switch are counted as well, and the next frame
  collects once 64 MiB were freed since the last collect. With that, commit
  stayed within 0.08 GiB of `on` through four in-game loads to 1740. A third
  series had `startup` 10.5% slower than `off` (p = 0.084); the deciding
  interleaved series (66 trials, with and without the frame handler, and
  `off` on the same DLL, with other processes' CPU load recorded per trial)
  did not repeat it: −0.4% (p = 0.60), and the handler +0.6% (p = 0.79).
  Over all series `startup` was +0.5% against `off` (n = 66 and 53,
  p = 0.42) and `on` +5.3% (p = 0.033). `startup` is the default since
  0.11; a `config.toml` of 0.7.0 that says `on` (its default then) migrates
  to the new default. The start-up gain (about 1.1 s against `off`) was
  measured on the first `startup` build, before the collects.
- Large blocks stay in the Windows heap, in both modes (anvil#426). The game
  reads some large tables past their end without a bounds check: `owns` with
  a province id beyond the map reads the province array (0x2E10 bytes a
  province) at that id. A player's mod used `owns = 5075` on the
  4942-province map. Without Bellows the read hit other committed memory and
  gave a wrong answer; in mimalloc the array ended in an arena whose space
  after it was only reserved, and the game crashed at that event every time.
  The lab reproduced both with a test event on the vanilla map (Russia 1719):
  with `mimalloc` on, the owner field of province 5075 lay in reserved memory
  and the event crashed at the same address; with it off, it lay in another
  committed block and the event passed. Since then a block of 1 MiB or more,
  or a realloc to that size, goes to the Windows heap, so such tables keep the
  layout they have without Bellows. A read past a table can still fault there,
  as it can without Bellows. A smaller table read past its end reads a
  neighbouring mimalloc block where the Windows heap held its own neighbour:
  both answers are wrong, but they differ. In `"menu"` this reaches only data
  loaded at start-up; in `"session"` (the M&T 3.0 profile) it reaches the
  loaded game state too.
