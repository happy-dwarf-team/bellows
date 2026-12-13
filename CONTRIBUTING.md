# Contributing to Bellows

The conventions are the same as in
[Anvil](https://github.com/happy-dwarf-team/anvil/blob/main/CONTRIBUTING.md);
this file lists what differs.

## Pull requests and titles

Every change goes to `main` through a squash-merged pull request whose title is
a [Conventional Commit](https://www.conventionalcommits.org/) (checked by the
`pr-title` workflow); the title becomes the commit on `main` and the changelog
entry. Types and their effect on the version:

| Type                                  | Release | Changelog                          |
| ------------------------------------- | ------- | ---------------------------------- |
| `feat`                                | minor   | Features                           |
| `fix`, `perf`, `revert`               | patch   | Bug Fixes / Performance / Reverts  |
| `build`                               | patch   | Build                              |
| `docs`, `refactor`, `test`, `ci`, `chore` | none | hidden                           |

A release is proposed only when the changelog would get a visible entry;
commits of hidden types alone never start one and ship with the next release.

Scopes: the module name (`ram_prefetch`, `attr_cache`, `open_warmup`,
`exists_index`, `trigger_intern`, `metascript_subst`, `mimalloc_heap`,
`verifypath_listing`, `zip_reader`, …), `settings`, `symbols`, `plugin`
(manifest, packaging), `profiles`. A module that is off by default and changes
game behaviour when enabled is still a `feat`; say so in the description.
Breaking changes (a setting renamed or removed, a value that means something
else, a higher Anvil requirement) take `!` and a `BREAKING CHANGE:` paragraph;
before 1.0.0 they bump the minor version, from 1.0.0 the major. What counts is
the list the plugin's page promises players
([What stays the same in every 3.x release](https://anvil.happydwarf.dev/plugins/bellows/#what-stays-the-same-in-every-3x-release)): the module ids,
`mimalloc_scope`, `ram_prefetch_budget_mb`, `frame_pacing_*` and
`save_compress_threads` with their ranges and values, `profile` and the ids of its profiles, and the Anvil requirement. The diagnostics
(`zip_profile`, `token_dict_profile`, `range_profile`, `tick_profile`,
`army_search_profile`, `score_probe`, `monthly_probe`, `province_loop_probe`, `alloc_probe`, `stat_probe`,
`parfor_probe`), log lines, counters,
Benchmark fields and `.tsv` files are outside it: changing them is a `feat`
or `fix` without `!`. A new default for a module is not breaking either; say
it in the title.

Performance claims in a pull request follow the measurement rules of the lab:
same save/mod set, interleaved runs, median and spread, and what was not
measured.

## A new module or value and its profiles

A new module comes in one pull request together with its entries in the
profiles of `plugin/settings.toml`: `default` (the base game and every mod
without a profile of its own) and `mt3` (Meiou and Taxes 3.0). The same applies
to a setting value a profile sets (an entry of `values`, such as
`modifier_merge_dense`, or a number, such as `save_compress_threads`), to a pull
request that puts an existing module or value into a profile, and to one that
changes a value a profile already sets. Below, "module" means either.

The draft opens with a module card:

- **What it solves:** the game function it answers (by address), when the game
  calls it, and what makes that call cost more.
- **Where a gain is expected:** mod sets, late game (more countries, provinces,
  units or script data), player actions (open views, the ledger, map modes),
  weaker computers (fewer cores).
- **How it is checked:** the module's own check, or the stand-in of condition 1
  below. A module that keeps answers lists every field the replaced function
  reads, and for each the field of its key that covers it.
- **Per profile:** the saves, the target measurement chosen before any run, and
  the number of runs per side. Plan wide from the start: add a late save when
  the gain should grow with game age, and a run on fewer cores when the module
  concerns threads.

Modules are built to be switched on. Before the merge the pull request's body
answers, in one line: "Default: on/off in Default and in M&T (`mt3`), because
…". A module is on in a profile when that profile's evidence shows conditions 1
and 3 below on every save the card names for it: it is exact and nothing gets
slower. A gain on its target (condition 2) is welcome and reported, but not
required: a module that costs nothing goes on even where its gain is too small
to measure. A module is off in a profile only for a named cost:

- it is not exact (condition 1 finds a difference, or cannot be shown);
- a measured regression: condition 3 or the target is slower on some save;
- an untested risk in multiplayer or ironman;
- lab-only code: a diagnostic or a probe.

An off module merges off, and the body and its section in
[docs/design.md](docs/design.md) name the cost. The conditions:

1. **Exact:** the game comes out the same, shown twice.
   - The module's check, comparing each of its answers with the game's own code
     over the save's load and the measured days, finds 0 differences.
   - A fixed-seed pair: the same save played with the same `-seed` and the same
     commands, with the module and without it, draws the same random numbers,
     line by line, and ends with the same game checksum. `-seed` runs the AI's
     daily work on one thread, so a module in that work has its check as the
     proof. Where a module has no check (a start-up, loading or save-time
     module, or a value that changes only timing), the pair stands in for it. A
     save-time module also writes a save that the game loads back to the same
     checksum as the save written without it.
2. **Its target (reported):** the measurement named in the card, with its
   verdict: faster (the whole interval of the difference below zero, not only
   the median), not slower, or inconclusive. Slower is a regression and keeps
   the module off. Where the target hardly runs on a save, the card says so and
   the target is not judged there.
3. **Not slower overall:** the whole daily tick over the measured days is at
   most 2 % slower anywhere in its interval. On the Russia save of 17 March 1719
   the arms run in separate game processes; on the other saves the in-process
   switch below may take their place. A start-up module is also judged on
   the start-up time to the main menu, a loading module on the load time, and a
   save-time module on the whole save (from the save command until the file is
   written) and on the days around an autosave.

Each module gets its own answer: an arm with several new modules on shows
progress and decides nothing. Whether the modules add up to a slowdown is a
question for the release: its Default against the last release's, in separate
processes with every module on from the start and without `-seed`, at most 2 %
slower anywhere in the interval. When it is slower, switch the new modules off by
halves to find which.

**Saves for `default`.** Default has to hold for any mod, so its evidence covers
at least three sets: the base game, Anbennar and Ante Bellum. Conditions 1 and 3
hold on each of them; condition 2 is reported for each. A set where the module
has too little work for its target to be resolved is named as such in the card
before the runs, with the target's size there. `mt3` needs a Meiou and Taxes 3.0
save.

**How a verdict is computed.** The two arms' runs are interleaved (B, X, X, B,
…, never more than two runs of one arm in a row) on one computer, with at least
four valid runs per arm. The difference is X's median against B's median, in %
of B's median, with a 90 % bootstrap interval. Faster: the whole interval is
below 0. Not slower: the interval's upper end is at most +2 %. A whole-tick
interval entirely above +2 % rejects the module. Anything else is
inconclusive: add runs, and never call it "in the noise". A profile whose
condition 1 or 3 is still not shown after the added runs stays off, and the body
says which measurement is missing.

**The seed.** Every run of a module's series loads the same save with the same
`-seed`, with the AI's ties broken by a fixed rule, and records the random draw
count at its end. So both arms play the same game, and the count shows it: a run
whose count differs from the others of its series is left out, and on a save where
the runs without the module agree, it is a sign that the module changes the game.
The price is that `-seed` runs the AI's daily work on one thread: such a series
does not see what a module costs or gains through the AI's threads. Hence:

- A module that acts on the threaded AI work has conditions 2 and 3 measured
  without `-seed` and in separate game processes on every save: without the seed
  the in-process switch is the less precise of the two.
- Without `-seed` the counts differ by design, and Meiou and Taxes 3.0 games
  differ even with it. Those runs stay in, and the result says so; a Meiou and
  Taxes run more than 0.1 % from its series' median count is still left out.

The evidence, with n per arm and each interval, is in the pull request's body
and in a row of [docs/measurements.md](docs/measurements.md). A profile that is
off is left out of `plugin/settings.toml` in that pull request, and the module's
section in docs/design.md says which profile and why: the named cost, or the
measurement still missing.

**The in-process switch.** `BELLOWS_LAB_AB` ([Diagnostics](#diagnostics)) turns
one module off and on by blocks of 5 game days inside one game; half the games
start with it on, half off. Differences between two games last the whole game, so
a comparison inside one needs far fewer of them. Its interval counts for
condition 3 under these rules:

- Both arms leave out the heavy days: the first day after the load, every day
  that enters or leaves 1 or 2 January, and every switch day. They are reported
  on their own. Days into the 1st of a month stay in, in a column of their own.
- A game runs 181 days, clear of the next new year. Start with 8 games per module
  and save.
- What a module leaves behind (a warm cache, memory) reaches the days with it off
  and hides part of a slowdown. So a module's first switched series is on the
  1719 save, next to its series in separate processes: when the two intervals do
  not overlap, the switch does not measure that module.
- Load time, memory and start-up work come from separate processes.
- A save gets its first verdict only after a series there that switches nothing
  (`none`) shows no difference.
- A module that acts on the threaded AI work keeps separate processes (above).
- Only a module that keeps nothing between calls, or drops it when switched, can
  be switched. Modules that work at a save, and targets that run only on 2 January
  or at the start of a month, keep separate processes.

## Versions and releases

[release-please](https://github.com/googleapis/release-please) maintains a
`chore(main): release x.y.z` pull request that bumps `version.txt`, the
`version` in `plugin/plugin.toml` and `workshop/descriptor.mod`, and
`CHANGELOG.md`. Merging it tags `vX.Y.Z` and creates a **draft** GitHub
release; the release workflow then builds the tag and attaches
`bellows-windows-x64.zip` (the `bellows/` plugin folder) and `SHA256SUMS.txt`
with a build provenance attestation to the draft. Once they are attached and
the release has passed the checks in [docs/release-gate.md](docs/release-gate.md),
publish the draft on GitHub: that makes the release public, rebuilds
anvil.happydwarf.dev and happydwarf.dev (`website.yml`) and, when it is turned
on, publishes the Steam Workshop mod (see [docs/workshop.md](docs/workshop.md)).

Before it attests the zip, the release workflow stops when release-please
released another commit than the one the run started from (two pushes close
together), and when the zip's `plugin.toml` has another `id`, `version` or
`repository` than the plugin folder, the tag and this repository: Anvil's team's
list could not list such a release. Releases are immutable (a repository
setting): once published, a release's assets and tag cannot change, so a broken
release is fixed by a new version.

Do not edit `version.txt`, the manifest or descriptor `version` or `CHANGELOG.md` by hand;
CMake refuses to configure when `version.txt` and `plugin/plugin.toml`
disagree. To force a version, put `Release-As: x.y.z` in a commit body.

## Building and testing

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The build uses the Anvil SDK's CMake package: `anvil_add_plugin` reads
`plugin/plugin.toml`, runs `anvil gen` on `plugin/symbols.toml`
(`symbols.gen.hpp`, `sym::<name>`) and `plugin/settings.toml`
(`settings.gen.hpp`, `cfg::<name>`), and lays out `build/plugin/bellows/`.
The package is the SDK archive of the Anvil release `SB_ANVIL_VERSION`,
checked against `SB_ANVIL_SDK_SHA256` (`CMakeLists.txt`); move to a newer
release on purpose, in its own pull request. The Evidence of a pull request
that changes the pin (or plugin.toml's `anvil` requirement) says "all modules
available" and quotes the output of
`ctest --test-dir build -C Release -R plugin_load_available -V`: the module
table and its last line. A green CI alone does not show it: a module that
turns itself off still lets the other tests pass. `-DAnvilPlugin_DIR=<sdk>/cmake`
builds against an unpacked SDK archive instead, or against an SDK installed
from a local Anvil checkout (`cmake --install <anvil build> --component sdk`).

The code uses the C++ wrapper (`anvil/anvil.hpp`): typed symbols, so a
detour that does not match the `signature` in `symbols.toml` does not
compile, and `anvil::Error` for a refused change, which `sb::Undo` turns into
"this module off" (see `src/common.hpp`). Detours the game calls directly
must not throw.

`ctest` also loads `bellows.dll` against a stand-in host
(`tests/test_plugin_load.cpp`) and runs `anvil check plugin` (the schemas and
`symbols.lock`). `plugin_load_available` is that host as the pinned Anvil
release, with every module of plugin.toml and every Diagnostics profile turned
on: it fails when any of them is `off` or `FAILED` after the load, when the
load logs `module off`, `needs Anvil` or any warning (the warm-up threads'
lines about the machine's EU4 folders do not count), or when plugin.toml asks
for a newer Anvil than the pin. A new module needs nothing added to it.

`test_metascript_subst` can also check the module and its reference against
the game's own answers: a corpus the lab writes by running the game's
function under a CPU emulator. Set `BELLOWS_METASCRIPT_CORPUS` to the file
before `ctest`; without it that part is skipped, as in CI (the corpus comes
from `eu4.exe` and is not in this repository).

`test_fixed_read` does the same with `SB_FIXED_READ_GAME_CORPUS`: the
game's own answers of `0x170F620` (returned value and out value) for edge
cases, a grid of number shapes, random texts and the number tokens of saves.
`SB_FIXED_READ_CORPUS` is a different file, a plain list of tokens, and
prints how many of them the module answers and the time per token.

`test_trade_downstream` does the same with `BELLOWS_TRADE_DOWNSTREAM_CORPUS`:
the game's own answers of `0xB5BD90` on the base game's trade graph and on
generated acyclic graphs.

`test_modifier_lookup` does the same with `BELLOWS_MODIFIER_VALUE_CORPUS`:
the game's own answers of `0x8E6BD0` on generated modifier lists.

`test_naval_bases` does the same with `BELLOWS_NAVAL_BASES_CORPUS`: the
game's own results of the distance loop of `0x2E3E10` on generated province
lists and pixels.

`test_rough_travel` does the same with `BELLOWS_ROUGH_TRAVEL_CORPUS`: the
game's own values of `0x96C400` on generated pixel pairs and map widths.

## Diagnostics

The `diagnostics` module (off by default) holds the lab's tools. With it off,
none of their code runs. Each tool is a setting of the module, off until chosen;
its description in [`plugin/settings.toml`](plugin/settings.toml) says what it
records:

- eleven profiles and probes: `zip_profile`, `token_dict_profile`, `range_profile`,
  `tick_profile`, `army_search_profile`, `score_probe`, `monthly_probe`,
  `province_loop_probe`, `alloc_probe`, `stat_probe` and `parfor_probe`;
- under Advanced, `<module>_check` ("Check: <name>") for every module except
  `mimalloc`, `open_warmup`, `verifypath_session`, `frame_pacing`,
  `never_throttle` and `save_wake` (it changes only how long a helper thread
  sleeps, so its condition 1 is a fixed-seed pair). A check runs while Diagnostics and its module are on: the
  module also runs the game's own code, counts differences and gets slower.
  `"verify"` in the design notes and the measurement record means this check.

One lab tool has no setting, since the settings are at Anvil's limit: the
in-process A/B switch (`src/modules/lab_ab.cpp`). With
Diagnostics on and `BELLOWS_LAB_AB=<module>:<block days>:<phase>` in the game's
environment, it switches one module off and on again by blocks of game days at
the start of a day, so one game process measures both arms; phase 0 starts with
the module on, phase 1 with it off, and a batch alternates the phase between
processes. Only `none` (switches nothing, for an A/A), `ets_lookup`, `trade_access`, `core_expiry`, `separatism_end` and
processes. Only `none` (switches nothing, for an A/A), `ets_lookup`, `trade_access`, `core_expiry`, `land_maintenance` and
`parfor_pool` (which forgets its measured costs at each switch) can be switched;
any other name, a module that is off or runs its check, or `parfor_pool` with
`parfor_tasks` or `parfor_probe` on is refused with a warning. `lab_ab.tsv`
lists the first day and every switch day (the arm from that day on, the time the
change took); a switch day belongs to neither arm. What its results count for is
in [A new module or value and its profiles](#a-new-module-or-value-and-its-profiles).

## Game addresses

Every address, expected code, pointer target and export the modules use is
declared once in `plugin/symbols.toml`; a module refers to it as
`sym::<name>`. Anvil verifies the whole file before it loads the DLL and skips
the plugin on any mismatch, so a symbol is declared only with bytes validated
in the lab. Prefer `values` on code that reads a global or an offset over
writing the number in C++ again.

**Game code and names.** This repository holds no code of eu4.exe and no
names from its debug symbols. `symbols.toml` verifies each address with
`sha256` and `size`, not with the game's bytes; write `bytes` while you work
and run Anvil's `tools/symbols-to-digest.py` before you commit. Name the
game's functions, classes and fields by their address and what they do,
unless eu4.exe itself shows the name (its RTTI or its own log and assert
texts). Our own symbol keys, addresses, offsets and signatures are fine.

After a change to `plugin/symbols.toml`, run the check against the real game
(it only reads `eu4.exe`) with the `eu4.exe` of each build in `builds`
(Steam 1.37.5, GOG 1.37.5.2 and 1.37.5.0) and commit the rewritten
`plugin/symbols.lock`:

```powershell
build\_deps\anvil-build\Release\anvil.exe check plugin --exe "<EU4>\eu4.exe"
```

(with `-DAnvilPlugin_DIR`, `anvil.exe` is in the SDK's `bin/`;
`build/anvil-tool-Release.txt` names the one the build uses). CI fails when
`symbols.lock` does not match `symbols.toml`.
