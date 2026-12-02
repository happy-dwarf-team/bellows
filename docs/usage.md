# Using Bellows

Every module, the settings and profiles, what a release keeps compatible, updating from older
versions, troubleshooting and notes for mod authors. The short version is on the
[plugin's page](https://anvil.happydwarf.dev/plugins/bellows/).

## Modules

Each feature is an Anvil module with one switch: in Anvil Manager (**Plugins** tab, under
Bellows), in the Anvil overlay, or in `anvil/anvil.toml` (see [Settings](#settings)). Turning a
module on or off moves you to the Custom settings profile. The groups only set the order. The
Manager shows one sentence per module; the tables below say more, and
[design.md](design.md) has each module's design, check and lab numbers.

The **Default** column: **on** (on unless you turn it off), **profiles** (turned on by both
settings profiles), **mt3** (turned on by the M&T 3.0 profile only), **off** (off until you turn
it on).

### Start-up

| Module | Default | What it does |
| --- | --- | --- |
| **Faster memory allocator** (`mimalloc`) | on | A faster memory allocator for the game's C runtime until the main menu (`mimalloc_scope = "menu"`); later allocations use the Windows heap. `session` keeps it for the whole session, which made the simulation about 5% slower in the lab. |
| **File warm-up** ([`open_warmup`](design.md#open_warmup-and-access-profiles)) | on | Opens the files the game will need ahead of it on parallel threads, from a profile learned per mod set. Meant for the first start after a reboot, when every first open of a file is slow (61 → 15 s in the lab's build before the plugin). The first start after a reboot with the plugin has not been measured, so Bellows makes no claim for it. |
| **RAM prefetch** ([`ram_prefetch`](design.md#ram_prefetch)) | on | Reads and unpacks the DLC archive members the game will need into RAM on worker threads, learned per mod set. Uses up to 1 GB of extra RAM during start-up and at most a quarter of the free memory (`ram_prefetch_budget_mb`). |
| **Path check cache** (`verifypath_listing`) | on | Answers PhysFS path checks from directory listings until the main menu is up; `verifypath_session` keeps it on after that. Its check found 0 differences in about 650,000 answers on three saves. |
| **Lookups from listings** ([`listing_lookup`](design.md#listing_lookup-start-up)) | on | When the game looks for a file again in each mod folder, or tries to open one that is not there, answers from the listings Bellows already reads; the game still opens every existing file. Needs `verifypath_listing`. About 3.2 s less to the main menu on Anbennar, nothing measurable on the base game ([PhysFS lookups from listings](measurements.md#physfs-lookups-from-listings)). Every 256th answer is also asked of the game, and a difference turns the module off. |
| **File existence index** (`exists_index`) | on | Answers "does this file exist" for the modifier icon check. |
| **Trigger profile lookup** (`trigger_intern`) | on | Faster lookup of each trigger in the game's trigger profile at the end of loading: about 0.4 s instead of 0.6 s. If you turned it off in 0.3.0 or earlier, it stays off; turn it on in Anvil Manager. |
| **Parameter substitution** (`metascript_subst`) | on | Single-pass `$parameter$` substitution in scripted effects. |
| **Conditional blocks** (`metascript_blocks`) | on | Single-pass resolution of the `[[parameter] ...]` blocks of scripted effects and triggers. Matters for mods with large scripted effects, such as Anbennar. |
| **Missing-file cache** ([`attr_cache`](design.md#attr_cache)) | off | Remembers "file not found" answers for game and mod files during start-up. Off because it saves only about 0.1 s next to the other modules. |
| **Keyword cache** ([`token_dict_cache`](design.md#token_dict_cache)) | on | Caches the script tokenizer's keyword lookups (about 0.4 s). |
| **Localisation index** ([`loc_index`](design.md#loc_index-start-up)) | profiles | Stores a localisation key that a mod defines again without walking the whole table from the start; the table and the collision report come out the same. Matters for mods with hundreds of thousands of keys: Europa Expanded: Renewed 62.4 → 40.9 s in the lab. |

### Loading

| Module | Default | What it does |
| --- | --- | --- |
| **Dated lists while loading** ([`history_add`](design.md#history_add-loading)) | on | Adds an entry the game just read to a dated list without first walking the whole list; the list comes out the same. The gain grows with the square of the list: about 0.5 s of "Continue" with the lab's 10 mods (38,000 entries), almost nothing on vanilla (4,300). See [Loading a save](measurements.md#loading-a-save). |
| **Number reading** ([`fixed_read`](design.md#fixed_read-start-up-and-loading-prototype)) | profiles | Reads plain decimal numbers such as `1124.689` or `-0.5` in scripts and saves without the C runtime's `sscanf`, which the game calls twice per number. Anything else (octal, hex, a sign, text after the number) still goes to the game's code; the values are the same. Matters most for big mods' saves, which hold millions of numbers. |
| **Checksum after the databases** ([`checksum_defer`](design.md#checksum_defer-loading)) | off | Starts the version checksum (the code in brackets next to the version on the main menu) once the databases are loaded, instead of letting the two take turns on the file system. The same files, order and checksum, ready before the main menu. About 1 s less to the main menu on Anbennar, nothing measurable on the base game ([The checksum after the databases](measurements.md#the-checksum-after-the-databases)). |
| **Path checks after start-up** ([`verifypath_session`](design.md#verifypath_session-loading)) | on | Keeps `verifypath_listing` answering after the main menu, so loading a save finds its textures sooner. A listing is read again once it is 30 s old. Needs `verifypath_listing`. See [Loading a save](measurements.md#loading-a-save). |

### Simulation

| Module | Default | What it does |
| --- | --- | --- |
| **Country range check** ([`range_witness`](design.md#range_witness-simulation)) | on | Answers the country range check from the province that was in range last time, instead of walking all the country's provinces again. Lab: a year at speed 5 in 20.6 s instead of 27.6 s. Its check writes the first mismatches to `range_witness_mismatches.tsv`. |
| **Frame pacing at speed 5** ([`frame_pacing`](design.md#frame_pacing-simulation)) | on | At speed 5, while you do nothing, draws frames from inside the daily tick every 100 ms instead of the game's 50 ms (`frame_pacing_interval_ms`), and at once when a key press, click or wheel turn waits (`frame_pacing_input = "draw"`). The map updates about 16 instead of 22 times a second; the simulation is the same. Lab: a year in 20.8 s instead of 23.4 s, on Anbennar 48.4 s instead of 55.4 s ([A year of Anbennar at speed 5](measurements.md#a-year-of-anbennar-at-speed-5)); a real key press handled after 21.6 ms instead of 56.8 ms (median). |
| **Online service pacing** ([`pops_pacing`](design.md#pops_pacing-simulation)) | on | At speed 5 in single player, runs the game's Paradox online-service callbacks every 500 ms instead of twice a frame. What those services bring (Paradox account, friends and chat, telemetry, the news feed, their file storage) can arrive up to 500 ms later; nothing is lost. Achievements and Workshop mods do not go through them. Multiplayer, pauses, menus and other speeds keep the game's rate. Lab: about 1 s less sleep per game year. |
| **Full speed while minimized** ([`never_throttle`](design.md#never_throttle-simulation)) | off | While a single-player game runs at speed 5, sets the game's own flag (the one the console's `timer start` sets) that skips the 100 ms wait per frame of a minimized window. A minimized year takes about 40–60% less time and more processor time per second (about 1.1 cores instead of 0.5–0.7); a visible window does not wait anyway. The simulation is the same. Pauses, menus, other speeds and multiplayer keep the game's waits; the module clears the flag within a second and never clears one the game set itself. See [Minimized at speed 5](measurements.md#minimized-at-speed-5). |
| **Modifier merge index** ([`modifier_merge`](design.md#modifier_merge-simulation)) | on | Adds large modifier lists (each country's modifiers to every unit's, in the monthly update) with an index instead of a scan per entry: the same entries, order, values and memory growth. Lab: 1.08 µs a merge instead of 10.1 µs, 1.5 million merges compared with the game's, all the same; the year 1720 in 19.45 s instead of 20.64 s (medians, p = 0.02), 1821 in the same direction but not conclusive. |
| **Port table** ([`port_table`](design.md#port_table-simulation)) | on | Rebuilds a country's nearest-port table from one list of its ports, instead of walking its provinces and relations again for every province of the map; the table and the distances stay the game's. Compares every 32nd rebuild with the game's function and goes back to it after a mismatch. Lab: 1,961 rebuilds compared (1720, 1821, Anbennar, the GOG build), 0 differences; a year of 1821 spends 2.0 s in the table instead of 3.1 s. |
| **Province modifier view** ([`province_modifier_view`](design.md#province_modifier_view-simulation)) | on | Reads one value from a province's modifiers in place, instead of copying the whole list first, as each country's daily knowledge refresh does for every province it owns. The same value. |
| **AI army search memo** ([`army_search_memo`](design.md#army_search_memo-simulation)) | on | In the AI's daily search for each army, works out once whether modifier `0xE0` lets it ignore forts' zones of control and what its speed modifier is, instead of for every move. The same answers. Lab: 183 million answers compared on the 1719 and an 1821 save, 0 differences; 99.6–99.8% answered from the memo. |
| **AI conquest list scan** ([`conquer_scan`](design.md#conquer_scan-simulation-prototype)) | profiles | Builds the AI's daily list of provinces worth conquering without the provinces the game's first tests reject (sea, no controller area, the country's own, undiscovered), skips the always-empty list of a free city that is not militarist, and runs the rest on one thread or on the game's worker pool, whichever has been cheaper lately. The same list. Lab, by the module's clocks: on Anbennar about 1 s less a game year (the list in about 300 µs instead of 490 µs, 5,300 times a year, and about 180 µs once those provinces and lists are left out); on the base game, which rebuilds it rarely, about the game's time. Days/s stayed within the runs' spread. |
| **Diplomacy change scan** ([`diplo_scan`](design.md#diplo_scan-simulation-prototype)) | profiles | The game checks every day the "changed" mark of each of a country's relations, one per tag (about 1,900 on Anbennar), to clear the few that are set. A changed relation also marks its country, so the module skips the countries that are not marked. It keeps the marks the diplomacy view reads. |
| **Monthly relation updates** ([`relation_month`](design.md#relation_month-simulation-prototype)) | profiles | The 1st of each month is about 3% faster on Anbennar. Each month every country calls, for each relation, the truce update, the spy network decay, the expiry of timed opinions and the end of war reparations and casus belli; for most pairs none of them changes anything. The module makes the calls in the game's order and leaves one out only when the game's own tests on the same fields would return without a write. |
| **Single modifier reset** ([`modifier_reset_once`](design.md#modifier_reset_once-simulation-prototype)) | profiles | A country's modifier recalculation empties its modifier list (about a dozen heap blocks freed and rebuilt), runs the faction, advisor and princes updates, then empties the list again. The module leaves out the second emptying when nothing on that thread touched the list in between. A few µs per recalculation; no gain is claimed in days per second. |
| **Province flag index** ([`province_flag_index`](design.md#province_flag_index-simulation-prototype)) | mt3 | An `every_province` or `any_province` whose limit starts with `has_province_flag = <name>` tests every province of the map (4,000 and more in big mods). The module keeps, per flag, the provinces that may hold it and visits only those, in the game's order; each still runs the game's limit and body, so the effects and the result are the game's. Matters for mods that run such walks over the map every month. |
| **Script variable read** ([`variable_read`](design.md#variable_read-simulation-prototype)) | mt3 | Reads a province's or country's script variable (`check_variable`, `is_variable_equal`, `which = <variable>`) without the two small heap lists the game builds for every read; the lookup stays the game's. Matters for mods that use variables at scale (MEIOU and Taxes: thousands per province). Lab, MEIOU and Taxes 1.1.1360, a game year, three runs a setting: the 2 January pulse 12.7 → 8.3 s, 1 February 4.6 → 4.2 s. |
| **Per-thread slot lookup** ([`ets_lookup`](design.md#ets_lookup-simulation-prototype)) | mt3 | Finds a thread's own counters and pointers without the game's call into `tbb.dll` for the thread id, and reads a country's cached modifiers without that lookup when its answer cannot change the result. Matters for mods with many modifier and variable reads (MEIOU and Taxes). |
| **Province view icon leak** ([`province_view_leak`](design.md#province_view_leak-interface)) | profiles | While a province view is open, the game builds one or two hidden modifier icons (core cost, hostile attrition) on every update and never deletes them. They stay in the interface for the session and every frame walks them, so the game gets slower the longer you play, most visibly while paused. The module deletes them right after the game drops them, through the game's own code. Nothing in the simulation reads them. |
| **Knowledge refresh index** ([`knowledge_index`](design.md#knowledge_index-simulation-prototype)) | profiles | A country's daily refresh of what it knows of each other country walks every province of that country for a shared culture group, a core, a claim and a colonial claim. The module answers these from the country's lists of cores and claims, a culture-group index and the neighbours of its own and its subjects' provinces, and skips the rest of a pair's update when it would do nothing. Rare cases (a papal colonial grant, a refresh during a province change, a save load or the game's setup) go to the game. Every 256th refresh is checked, and a difference leaves every refresh to the game. |

### Saving

| Module | Default | What it does |
| --- | --- | --- |
| **Save compression** ([`save_compress`](design.md#save_compress-saving)) | on | For compressed saves (`compress_autosave = yes` and the like): the game's own zlib, call for call, with a CRC-32 computed eight bytes at a time instead of one. The file is the game's, byte for byte. Lab, the 1719 save: an autosave in 0.831 s (0.823–0.842) instead of 0.873 s (0.871–0.900). With `save_compress_threads = true` the gamestate is compressed in 1 MiB chunks on several threads (0.612 s, 0.575–0.637): a valid save that the game and other tools read, but with other compressed bytes than the game's. |
| **Script variable save** ([`variable_write`](design.md#variable_write-saving-prototype)) | profiles | Writes a save's `variables={ ... }` blocks without `snprintf` and in one write per block instead of five per line. The file is the game's, byte for byte. Matters for mods that use variables at scale (MEIOU and Taxes: 12 million variables in a save of 1361, most of the save's time); the base game has few. |
| **Skip transfer compression** ([`transfer_skip`](design.md#transfer_skip-loading)) | on | In single player, "Continue" of a text save no longer compresses the whole file at level 9 for a multiplayer transfer nobody receives. Hosted multiplayer keeps it (seen in the game on 15 November 2026: a client received that copy and started the game). Lab, 5 runs per setting: the 64.5 MB save of 1821 in 8.95 s (8.55–9.23) instead of 10.91 s (10.78–11.06), a 40 MB vanilla save of 1450 in 4.47 s (4.35–4.99) instead of 5.84 s (5.70–6.14). Compressed saves have no such copy. |

### For testing

| Module | Default | What it does |
| --- | --- | --- |
| **Diagnostics** (`diagnostics`) | off | The lab's tools: ten profiles and probes, and a check for each module that has one (see [Diagnostics](#diagnostics)). With it off, none of their code runs. |

### Diagnostics

The Diagnostics module holds the lab's tools. Each of its settings is off until you choose it:

- ten profiles and probes: `zip_profile`, `token_dict_profile`, `range_profile`, `tick_profile`,
  `army_search_profile`, `score_probe`, `monthly_probe`, `province_loop_probe`, `alloc_probe` and
  `stat_probe`. What each one records is in its description in
  [`plugin/settings.toml`](../plugin/settings.toml);
- under Advanced, `<module>_check` ("Check: <name>") for every module except `mimalloc`,
  `open_warmup`, `verifypath_session`, `frame_pacing` and `never_throttle`: the module runs the
  game's own code as well and counts differences. A check runs while Diagnostics and its module
  are on, and makes the module slower.

These are lab tools: their names, counters and output files may change in any release (see
[Compatibility](#compatibility)).

## Settings

**Modules.** Besides Anvil Manager and the overlay, you can turn a module (`[[modules]]` in
[`plugin/plugin.toml`](../plugin/plugin.toml)) on or off in `anvil/anvil.toml` by its name
`bellows.<module>`:

```toml
disabled_modules = ["bellows.frame_pacing"]   # on by default, turned off
enabled_modules = ["bellows.never_throttle"]  # off by default, turned on
```

A module that is off runs no code at all. A choice applies at the next start. Every module gives
the game's own answers (`affects_gameplay = false`), so ironman and multiplayer change nothing.

**Settings of a module.** A few modules have options, shown under the module:

| Module | Setting | Values |
| --- | --- | --- |
| `mimalloc` | `mimalloc_scope` | `menu` (default: until the main menu, then the Windows heap) or `session` (the whole session, which made the simulation about 5% slower in the lab) |
| `ram_prefetch` | `ram_prefetch_budget_mb` | 64–8192 (default 1024) |
| `frame_pacing` | `frame_pacing_interval_ms` | 0–1000 (default 100); 0 keeps the game's own interval, and so does any value up to the game's 50 ms |
| `frame_pacing` | `frame_pacing_input` | `draw` (default) or `wait`, the 0.12.0 behaviour |
| `save_compress` | `save_compress_threads` | `false` (default) or `true`: large members on several threads; a valid save whose compressed bytes differ from the game's |
| `diagnostics` | the profiles and checks | `true` or `false`, see [Diagnostics](#diagnostics) |

The defaults, labels and descriptions are in [`plugin/settings.toml`](../plugin/settings.toml). Your
values go into `anvil/data/bellows/settings.toml`, one line each, only those that differ from the
default:

```toml
ram_prefetch_budget_mb = 2048
save_compress_threads = true
```

`frame_pacing_interval_ms` and `frame_pacing_input` apply at once when you change them in the
Anvil panel (Ctrl+Shift+F12) while `frame_pacing` is on; 0 ms turns its effect off until you set
another value. Every other setting applies at the next start. For one start, an environment
variable `ANVIL_BELLOWS_<NAME>` overrides a setting, for example
`ANVIL_BELLOWS_RAM_PREFETCH_BUDGET_MB=2048`; Anvil logs each override. The plugin writes its
counters to `anvil/anvil.log` when the game is ready.

**Settings profile.** The first setting, `profile`, picks which modules and values apply. `auto`
(Automatic, the default) takes the profile made for a mod in your playset, else `default`; Anvil
Manager and the overlay show which one it chose and why. You can also pick a profile yourself, or
`custom` for your own choices. Under a profile, its modules and values apply and your own module
lists and values are kept aside; changing any option or module switches to Custom, starting from
that profile. A player who changed a module or a setting before profiles existed gets Automatic as
well: to keep those choices, choose Custom. Bellows has two profiles:

| Profile | For | Turns on, besides the modules that are on by default |
| --- | --- | --- |
| `default` | the base game and any mod without a profile of its own | `text_lexer`, `fixed_read`, `conquer_scan`, `diplo_scan`, `relation_month`, `knowledge_index`, `loc_index`, `variable_write`, `province_view_leak`, `modifier_reset_once`; `border_distance_pairs`, `modifier_merge_dense` |
| `mt3` | Meiou and Taxes 3.0 (Workshop 2630437525, version 3.x) | Default's, plus `province_flag_index`, `variable_read` and `ets_lookup` |

Each module and value a profile turns on was checked in the lab: every call compared with the
game's own code over a save load and months of play at speed 5, with no difference, and the same
play was not slower.

- `default` was checked on the base game, Anbennar, Ante Bellum, Europa Expanded: Renewed and
  Imperium Universalis (Dev); `modifier_reset_once` on the base game, Anbennar and Meiou and Taxes
  3.0 only, and the other mods get it through Default.
- `mt3` was checked on Meiou and Taxes 3.0.

A mod gets a profile of its own only when a module or value should differ from Default for it. In
normal play each module still compares a sample of its calls with the game's own code, and goes
back to the game's code for good after a difference. The modules the profiles leave off either
change what the game writes, are the player's choice, or have not been checked enough yet.

**Languages.** The Anvil panel and Anvil Manager show the labels and descriptions of these
settings and Bellows' description in the player's language: French, German, Spanish, Simplified
and Traditional Chinese, Japanese, Korean or Polish, from
[`plugin/translations/`](../plugin/translations/). The translations are drafts that native speakers
have not checked yet; a correction is welcome in an issue or a pull request.

### Compatibility

From 3.0 on, every 3.x release keeps these as they are, so a `settings.toml` and an `anvil.toml`
written for 3.0 mean the same in any later 3.x:

- the id of every module (`bellows.<module>` in `anvil.toml`);
- `mimalloc_scope`, `ram_prefetch_budget_mb`, `frame_pacing_interval_ms`, `frame_pacing_input`
  and `save_compress_threads`, with their ranges and values;
- `profile` and the ids of its profiles (`default`, `mt3`);
- the oldest Anvil Bellows needs (Anvil 1.28).

A release that renames or removes one of these, gives a value another meaning or needs a newer
Anvil is a new major version. A module's default, what a profile sets and the mods a profile is
for may still change in a minor release, after the checks in
[docs/release-gate.md](release-gate.md); the changelog says so. Not covered: the Diagnostics
module's settings (lab tools), and the wording of the lines and counters Bellows writes to
`anvil/anvil.log`, the fields it adds to the Benchmark report and the modules' `.tsv` files, which
may change in any release.

## Updating from older versions

- **From EU4 Startup Boost** (Bellows' old name, plugin id `eu4-startup-boost`, up to 0.5.0):
  delete `<EU4>/anvil/plugins/eu4-startup-boost/` and `anvil/data/eu4-startup-boost/`, then
  install Bellows ([README](../README.md#install)). Anvil does not load the old plugin (plugin
  API 1). Bellows does not move the old folder's settings and learned profiles: it learns the
  profiles again at the first start of each mod set. The exported `EU4SB_*` counters keep their names.
- **From 1.x:** a module you turned off in 1.x stays off, and one that is off by default
  (`attr_cache`, `never_throttle`, `checksum_defer`) stays on if you set it to `on` or `verify`;
  Anvil moves these choices to `anvil.toml` once and says so in `anvil/anvil.log`
  ([design §6b](design.md#6b-plugin-api-2-for-anvil-10-d)). Choose again:
  `mimalloc_scope = "session"` (was `mimalloc = "on"`) and `save_compress_threads = true` (was
  `save_compress_parallel = "on"`). A profile set to `on` (`tick_profile = "on"`) warns at every
  start until you set it to `true` or remove it. A 1.x variable such as
  `ANVIL_BELLOWS_EXISTS_INDEX=off` does nothing now: use `disabled_modules`.
- **From 0.7.0 or earlier:** `anvil/data/bellows/config.toml` and the `EU4SB_<NAME>` variables are
  no longer read. Choose the settings again in Anvil Manager (or update through any 1.x release
  first), then delete the old file; until then `anvil/anvil.log` notes it at each start.

## Troubleshooting

- **Was Bellows loaded?** `anvil/anvil.log` has one line per start with every module and its mode,
  e.g. `modules: mimalloc=startup, open_warmup=on, …`. A module shown as `FAILED` turned itself off
  (the line above it says why), and the game went on without it. `listing_lookup` shows `off`
  while `verifypath_listing` is off, and the line ends with `verifypath_session`. When Anvil skips
  the whole plugin (another game build, an unapproved Workshop version), the log and the overlay
  (Ctrl+Shift+F12) say so, and the game starts as without Bellows.
- **Turn one module off** to see whether it causes a problem: in Anvil Manager or the overlay
  under Bellows, or with `disabled_modules = ["bellows.range_witness"]` in `anvil/anvil.toml`. It
  applies at the next start.
- **Not faster?** `open_warmup` and `ram_prefetch` learn what a mod set needs during one start and
  pay off from the next. Each mod set has its own profile in `anvil/data/bellows/profiles/`;
  deleting that folder makes Bellows learn again. The Benchmark tab (see
  [Measure your own](measurements.md#measure-your-own)) gives a fair number.
- **A module counted `mismatches` above 0** in `anvil/anvil.log` or in its `.tsv` file in
  `anvil/data/bellows/`: one of its answers differed from the game's. The modules that compare a
  sample in `"on"` mode then go back to the game's code for the rest of the session (the log says
  so). Please report it with the log and the `.tsv` file: it is the report the comparisons exist
  for.
- **Reporting a problem:** a
  [bug report](https://github.com/happy-dwarf-team/bellows/issues/new?template=bug_report.yml)
  with `anvil/anvil.log` of that start, `anvil/data/bellows/settings.toml`, the mods of the
  playset, and whether it happens with Bellows removed. To ask first, post in `#help-and-bugs` on
  the team's [Discord server](https://discord.happydwarf.dev/) with the Bellows tag; what the team
  confirms there is tracked in an issue.

## For mod authors

- **Nothing to do.** Bellows reads your mod as the game does and gives the game's own answers.
  `setup.log`, `error.log` and `system.log` are the same with and without it (the lab compares
  them on every start-up series), so a script error your mod has shows up as it would without
  Bellows.
- **Files must not change while the game starts.** `verifypath_listing` and `exists_index` answer
  path checks from directory listings read once during start-up, and `attr_cache` (off by default)
  remembers "not found". A file that a tool writes into the game or mod folders while the game is
  loading may be missed, and one it deletes may still be found, until the next start. Edit your
  files between starts, or turn those modules off while you develop.
- **After the main menu is up** the start-up modules stop, except `verifypath_session` (on by
  default): a file added or deleted in the game or mod folders counts after at most 30 s. Turn it
  off while you develop if you need new files to count at once. Mods in the game's user folder
  (Documents) are not affected.
- **Learned profiles** are per mod set (the enabled mods in `dlc_load.json` and the game build),
  not per mod version. After an update of your mod the profile adds the new files on the next
  start and drops the ones that are gone, so the first start after an update may gain a little
  less.
- **Large scripted effects and triggers** with `$parameter$` and `[[parameter]]` blocks are where
  `metascript_subst` and `metascript_blocks` save the most (about 10 s of Anbennar's start-up);
  the text they produce is the game's.
