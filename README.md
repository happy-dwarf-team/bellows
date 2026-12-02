# Bellows

[![build](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/happy-dwarf-team/bellows)](https://github.com/happy-dwarf-team/bellows/releases/latest)
[![Steam Workshop](https://img.shields.io/badge/Steam%20Workshop-Bellows-1b2838?logo=steam)](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170)
[![License: MIT](https://img.shields.io/github/license/happy-dwarf-team/bellows)](LICENSE)

**Faster Europa Universalis IV start-up, simulation and saves.** Bellows is an
[Anvil](https://github.com/happy-dwarf-team/anvil) plugin. In the lab the game reaches the main
menu a little over three times as fast, and a year at speed 5 takes more than a third less time.
It changes no game files and no rule, and in the Diagnostics module's checks the modules' answers
match the game's own. A game can still come out differently: see
[AI ties and multiplayer](#ai-ties-and-multiplayer). Like a smith's bellows, it gets the forge hot
sooner.

**Install guide: [anvil.happydwarf.dev/plugins/bellows](https://anvil.happydwarf.dev/plugins/bellows/).**
You can also subscribe on the
[Steam Workshop](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170). The team's
other tools for EU4 are on [happydwarf.dev](https://happydwarf.dev/).

## Requirements

- EU4 1.37.5 (Steam) or 1.37.5.2 / 1.37.5.0 (GOG), Windows 64-bit.
- **Anvil 1.28 or newer**, with its standard plugin `anvil-game`, which comes with Anvil.

Before it loads Bellows, Anvil checks every game address Bellows uses against `eu4.exe`
([`plugin/symbols.toml`](plugin/symbols.toml),
[design §6d](docs/design.md#6d-the-gog-build-13752-d)). On another build, or on any mismatch, it
skips the plugin, writes the reason to `anvil/anvil.log`, and the game starts normally.

Changes are in [CHANGELOG.md](CHANGELOG.md) and the
[releases](https://github.com/happy-dwarf-team/bellows/releases); the design notes are in
[docs/design.md](docs/design.md).

## Install

[Install Anvil](https://anvil.happydwarf.dev/docs/install/) 1.28 or newer first. Then
[install the plugin](https://anvil.happydwarf.dev/docs/install-plugins/) one of these ways:

- Click **Install** next to Bellows on the **Catalog** tab of Anvil Manager. To uninstall, click
  **Remove** on the **Plugins** tab.
- Subscribe to the
  [Steam Workshop mod](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170) and
  approve it. To uninstall, unsubscribe.
- Extract `bellows-windows-x64.zip` from the
  [latest release](https://github.com/happy-dwarf-team/bellows/releases/latest) into
  `<EU4>/anvil/plugins/`. `SHA256SUMS.txt` next to the archive holds its checksum. To uninstall,
  delete the `bellows` folder.

If something does not work, see [Troubleshooting](#troubleshooting) and Anvil's
[troubleshooting page](https://anvil.happydwarf.dev/docs/troubleshooting/).

### Updating from older versions

- **From EU4 Startup Boost** (Bellows' old name, plugin id `eu4-startup-boost`, up to 0.5.0):
  delete `<EU4>/anvil/plugins/eu4-startup-boost/` and `anvil/data/eu4-startup-boost/`, then
  install Bellows as above. Anvil does not load the old plugin (plugin API 1). Bellows does not
  move the old folder's settings and learned profiles: it learns the profiles again at the first
  start of each mod set. The exported `EU4SB_*` counters keep their names.
- **From 1.x:** a module you turned off in 1.x stays off, and one that is off by default
  (`attr_cache`, `never_throttle`, `checksum_defer`) stays on if you set it to `on` or `verify`;
  Anvil moves these choices to `anvil.toml` once and says so in `anvil/anvil.log`
  ([design §6b](docs/design.md#6b-plugin-api-2-for-anvil-10-d)). Choose again:
  `mimalloc_scope = "session"` (was `mimalloc = "on"`) and `save_compress_threads = true` (was
  `save_compress_parallel = "on"`). A profile set to `on` (`tick_profile = "on"`) warns at every
  start until you set it to `true` or remove it. A 1.x variable such as
  `ANVIL_BELLOWS_EXISTS_INDEX=off` does nothing now: use `disabled_modules`.
- **From 0.7.0 or earlier:** `anvil/data/bellows/config.toml` and the `EU4SB_<NAME>` variables are
  no longer read. Choose the settings again in Anvil Manager (or update through any 1.x release
  first), then delete the old file; until then `anvil/anvil.log` notes it at each start.

## Measured

Every series ran on one lab machine with the original `eu4.exe`, in interleaved runs. Your times
will differ with your processor, your mods and your campaign.

Warm start to the main menu (`Running application` in `system.log`). EU4 1.37.5 (Steam) with
10 UI/graphics/music mods; Anvil 1.8.0 and Bellows 0.19.0 from the release files (checksums and
build attestations checked); default settings and the profiles Bellows learned on an earlier
start; 5 starts per setup, the order turned every round; 3 November 2026:

| Setup | Starts | Median |
| --- | --- | ---: |
| Anvil without plugins | 40.99 / 39.73 / 40.81 / 47.69 s | 40.90 s |
| Anvil + anvil-game | 41.36 / 40.63 / 40.48 / 40.80 / 46.91 s | 40.80 s |
| Anvil + anvil-game + Bellows 0.19.0 | 12.76 / 12.49 / 12.47 / 13.31 / 12.81 s | **12.76 s** |

About 28 s less, a start a little over three times as fast. anvil-game, which Bellows needs, made
no difference on its own.

- The game's `setup.log`, `error.log` and `system.log` were the same, apart from times and counts,
  in every round. The modules' sample checks (about 45,700 comparisons per start) found
  0 differences, and no module was `FAILED`.
- Left out: one start without plugins (55.05 s) that ran while a build used the processor. Kept:
  the slower fifth round without Bellows (46.91 s and 47.69 s), for a reason not found.
- The starts did not wait for an idle processor. The first start with the profile shipped in the
  release was not timed cleanly.

### A big mod set: Anbennar

Anbennar with Proper 2K UI Enhanced and P2KE Patch - Anbennar (Workshop items as of 26 October
2026), warm start to the main menu, Anvil 1.5.2 and Bellows 0.14.0 from the release files, default
settings and learned profiles, 5 starts each in a separate game profile with no other game
running:

| Setup | Starts | Median |
| --- | --- | ---: |
| Without Anvil | 85.32 / 87.19 / 84.64 / 85.29 / 86.01 s | 85.32 s |
| Anvil + anvil-game + Bellows 0.14.0 | 22.42 / 21.81 / 21.83 / 22.47 / 23.01 s | **22.42 s** |

About 10 s of the gain comes from `metascript_blocks`, which matters for Anbennar's large scripted
effects and not for the 10-mod set above. The game's logs were the same in all five pairs. The
first start after a reboot was not measured.

### A year at speed 5

Every default setting together against the game without Bellows, at speed 5: the year 1720 (the
save of Russia of 17 March 1719, warmed up to 1 January 1720) and the year from 1 March 1821 (an
autosave of a late game, in observer mode). EU4 1.37.5 (Steam), the main thread on one processor,
8 workers in both pools; Anvil 1.13.0, anvil-game and Tongs (which drives the run) in every setup;
one game per run, each after a check that the processor was idle; 7 November 2026. Bellows 1.3.0
from the release files, with its defaults and with `port_table`, `province_modifier_view`,
`army_search_memo` and `pops_pacing` also `on` (the defaults since 1.4):

| Setup | Year 1720, sorted | Median | Year from March 1821, sorted | Median |
| --- | --- | ---: | --- | ---: |
| Without Bellows | 24.95 / 25.55 / 27.10 / 27.44 / 27.98 / 30.86 s | 27.27 s | 33.79 / 34.05 / 36.81 s | 34.05 s |
| With Bellows, the defaults of 1.3 | 18.41 / 18.68 / 19.21 / 19.60 / 19.77 / 20.27 s | 19.41 s | 22.21 / 24.83 / 25.04 / 25.30 s | 24.94 s |
| With Bellows, default settings | 16.16 / 16.57 / 16.77 / 16.94 / 17.04 / 17.35 s | **16.86 s** | 19.06 / 20.57 / 21.60 / 22.19 s | **21.09 s** |

More than a third less in both years.

- The four modules together took 13.1% off 1720 against the defaults of 1.3 (exact permutation
  test of the medians, p = 0.013) and 15.4% off 1821 (p = 0.057 with four games each, though the
  ranges do not overlap). The number says nothing about each module alone.
- All modules reported 0 differences from the game's own answers.
- Two games of 1720 in which an event held the game paused were thrown out, as the method
  requires. The series reached its time limit with 3 or 4 games of 1821 per setup.
- In 1720, five of the six games without Bellows ran after the other setups' first round, so that
  row is weaker than the comparison of the two Bellows rows.

### A year of Anbennar at speed 5

`frame_pacing` on and off on the Anbennar mod set above: a save of Verne of 11 November 1444,
warmed up to 1 January 1445, then the year 1445 at speed 5. Anvil 1.13.0, anvil-game and Tongs
0.26.1; a build of Bellows with the defaults proposed for 1.4 plus `tick_profile`, the same in both
setups except `frame_pacing`. The game on processors 1–7, its main thread on one of them, 6 workers
in each pool; order on, off, off, on, on, off, off, on, each after an idle check; 7 November 2026:

| Setup | Year 1445 | Median |
| --- | --- | ---: |
| `frame_pacing = "off"` | 54.15 / 53.42 / 57.90 / 56.69 s | 55.42 s |
| `frame_pacing` on (default) | 46.52 / 46.98 / 49.87 / 54.60 s | **48.42 s** |

About 7 s (13%) less, about as much as on the base game. The direction is clear, the size is not:
the ranges overlap by one run (54.60 s with against 53.42 s without), and a permutation test of
the medians gives p = 0.09.

- In `tick_profile`, frames drawn inside the daily tick took 7.9 s of the year without
  `frame_pacing` and 1.8 s with it (medians).
- No run was paused during the year. In one run `tick_profile` missed 11 of 364 days; the year's
  time is complete.
- Not compared with the game without Bellows. One graphics card and resolution: what a frame costs
  decides how much `frame_pacing` saves.

### Minimized at speed 5

`never_throttle` off and on, with the window minimized for the measured year, on the base game
(Russia, 1720) and on the Anbennar mod set (1445). The game started from a copy of the game folder
on processors 1–7 (main thread on one, 6 workers in each pool); Anvil 1.13.0, anvil-game, Tongs
0.26.1, a build of Bellows with the 1.4 defaults apart from `never_throttle`. Five games per setup
and save, 9 November 2026; the visible games in a separate series:

| Save | Window | `never_throttle` off | `never_throttle` on |
| --- | --- | --- | --- |
| Russia, 1720 | minimized | 81.35–83.86 s, median 82.94 s | 30.23–35.79 s, median **34.37 s** |
| | visible | 20.52–50.39 s, median 23.68 s | 21.70–33.82 s, median 24.13 s |
| Anbennar, 1445 | minimized | 105.69–110.08 s, median 107.11 s | 61.78–66.47 s, median **65.26 s** |
| | visible | 42.69–48.39 s, median 46.03 s | 42.54–52.06 s, median 44.67 s |

- **Minimized:** 59% less on the base game, 39% less on Anbennar. The ranges do not overlap;
  p = 0.048 on each save, the lowest five games allow. The game used 1.15 cores instead of 0.49
  (base game) and 1.16 instead of 0.73 (Anbennar): about the same processor time in less wall time.
- **Paused and minimized** for 30 s after the year: 0.077 against 0.074 and 0.034 against
  0.035 cores. The flag was cleared in every game.
- **Visible:** the game does not wait, and the module changes nothing: medians +1.9% (base game)
  and −3.0% (Anbennar), the ranges overlap, p = 1.0 and 0.71. Other work on the computer slowed
  two visible base-game years (50.39 s off, 33.82 s on); the medians do not move with them.
- Not measured: a window covered but not minimized, full screen with alt-tab, laptops on battery,
  multiplayer.

### The checksum after the databases

`checksum_defer` off (`"verify"`, which hooks the same functions and only logs times) and `"on"`.
Warm starts to the main menu, EU4 1.37.5 (Steam) from a copy of the game folder on processors 1–7,
Anvil 1.13.0 and anvil-game, Bellows defaults otherwise with the profiles learned on a warm-up
start. Five starts per setting in the order `off on on off off on on off off on`, after one
warm-up start, 9 November 2026:

| Mod set | Bellows build | `checksum_defer` off | `"on"` | Difference |
| --- | --- | --- | --- | ---: |
| Anbennar (above) | 1.4.1 + the module | 21.89–22.53 s, median 22.09 s | 20.69–21.05 s, median **20.98 s** | −1.11 s |
| | 1.5 + `never_throttle = "on"` + the module | 22.08–26.10 s, median 22.56 s | 21.22–23.41 s, median **21.55 s** | −1.01 s |
| Base game | 1.4.1 + the module | 11.54–11.80 s, median 11.58 s | 11.29–11.62 s, median 11.47 s | −0.12 s |
| | 1.5 + `never_throttle = "on"` + the module | 11.69–12.82 s, median 11.72 s | 11.29–11.68 s, median 11.44 s | −0.28 s |

- **Anbennar:** the databases load 2.3–2.5 s sooner; the events and the rest of the start take
  1.2–1.3 s longer, since the checksum now runs alongside them. The ranges do not overlap in the
  first series; in the second, two slow starts (26.10 s off, 23.41 s on) make them overlap
  (p = 0.24).
- **Base game:** the checksum takes about 2 s and the databases barely wait for it. In the second
  series 0.27 s of the 0.28 s comes before the checksum starts, so it is not the module.
- With `"on"` the checksum was done before the main menu was ready in every start (1.0–1.4 s
  before on the base game, 3.0–3.3 s on Anbennar). The menu took it in its next poll, about 2 s
  after `Running application`, as without the module.
- The game's three logs had the same lines in every start of a mod set. Every capture of the main
  menu showed the same version code, `(1824)` on Anbennar and `(491d)` on the base game, never
  `Calculating Version...`. Multiplayer compares that code, and ironman and achievements use it.
- Not measured: the first start after a reboot or on a slow disk (the margin before the menu is
  smallest on the base game), other mod sets, multiplayer with the module on.

### PhysFS lookups from listings

`listing_lookup` off and `"on"`, in the same conditions as the checksum series, 10 November 2026:

| Mod set | `listing_lookup` off | `"on"` | Difference |
| --- | --- | --- | ---: |
| Anbennar (above) | 21.94–22.37 s, median 22.08 s | 18.71–19.53 s, median **18.86 s** | −3.23 s |
| Base game | 11.35–11.99 s, median 11.65 s | 11.32–11.62 s, median 11.58 s | −0.07 s |

- **Anbennar:** the ranges do not overlap (p = 0.048). The start before the application is created
  is 1.1 s shorter and the databases 1.6 s; the events take as long as before. Each start with
  `"on"` answered about 71,000 of the file system's second looks at a mod folder and skipped about
  28,000 opens of files that are not there.
- **Base game** without mods: nothing reaches the module; the medians differ within the spread
  (p = 0.24).
- The game's three logs had the same lines in every start of a mod set, and the main menu showed
  the same version code. One start per mod set with `"verify"`, which asks the game every time and
  returns its answer, compared about 100,000 answers on Anbennar and 5,500 on the base game:
  0 differences.
- Not measured: the first start after a reboot, other mod sets, the GOG build in the game (its
  addresses are checked against both GOG builds), `listing_lookup` with `checksum_defer = "on"`.

### Loading a save

"Continue" on the main menu until the game is ready. EU4 1.37.5 (Steam), Anvil 1.9.0, a build of
Bellows from before 1.2 with default settings apart from those shown, each run a new start of the
game, 4 November 2026:

| Save | Setup | Runs | Median (range) |
| --- | --- | ---: | --- |
| 1821, text, 64.5 MB, 10 mods | Bellows 1.1 defaults | 5 | 8.55 s (8.32–8.88) |
| | + `verifypath_session` | 5 | 6.79 s (6.72–7.09) |
| | + `history_add` as well | 5 | **6.27 s** (6.13–6.92) |
| 1450, text, 40 MB, vanilla | Bellows 1.1 defaults | 3 | 4.43 s (4.28–4.86) |
| | + both | 3 | **4.22 s** (4.15–4.40) |

The game's `setup.log`, `error.log`, `system.log` and `game.log` were the same apart from times
and counts, and so were the game's random count and its values for three countries, the player
and three provinces read after the load. Not timed: a compressed save, a first load after a
reboot, multiplayer, the GOG build.

### Bellows 1.6.0 against the game without it

Bellows 1.6.0 from the release files with no setting changed, against Anvil 1.18.0 and anvil-game
alone; in the years both setups also ran Tongs 0.30.0, which drives the run. 5 games per setup in
the order without, with, with, without, without, with, with, without, without, with, each after an
idle check, without the game's `-seed` option, 10 November 2026.

**Do not compare these seconds with "A year at speed 5".** That series ran the main thread alone
on one processor with 8 workers in both pools. This one ran the game as it runs on its own on this
machine: processors 1–7, the main thread on processor 4 (placed there by the game), 6 workers in
each pool as the game chose them, started from a copy of the game folder with a separate game
profile for each series.

| Series | Without Bellows | With Bellows | Difference |
| --- | --- | --- | ---: |
| The year 1720 at speed 5 (save of Russia on 17 March 1719, warmed up to 1 January 1720, window on top) | 35.12 s (33.91–38.61) | **21.29 s** (20.50–21.86) | **39% less** |
| Warm start of the base game, no mods, to the main menu (`Running application`) | 24.58 s (24.33–24.86) | **11.69 s** (11.38–11.92) | **52% less** |
| The year 1445 of Anbennar at speed 5 (the Anbennar mod set above, save of Verne on 11 November 1444, observer mode) | 50.00 s (48.16–53.38) | 45.69 s (41.38–51.26), 4 games | 8.6% less, ranges overlap |

Medians, with the fastest and slowest game in brackets.

- **Base game:** the ranges are apart in the year and in the start (p = 0.048 for each, the
  smallest five games allow). Every year ran 365 days at speed 5 without a pause, the game's logs
  were the same apart from times and counts in all 10 starts, and the modules reported
  0 differences.
- **Anbennar:** the gain is small and uncertain (the slowest game with Bellows took longer than
  the fastest without, p = 0.095). Two games with Bellows did not reach the year and are not
  counted: in one the lab's driver found the lobby's save list empty, the other started with the
  wrong game profile (the lab's mistake).
- Warm starts only, the Steam build only, no multiplayer.

### Measure your own

The **Benchmark** tab of Anvil Manager (`AnvilManager.exe` in the game folder) starts the game
again and again, with and without Bellows in turn. Each start quits by itself once the game is
ready, and nothing in your saves, mods or `anvil.toml` changes. The tab shows the median and spread
per setup, and any cold starts (after a reboot) separately. Bellows adds its module states and
counters to the report. You can send the report to the Anvil project, after seeing exactly what is
sent, or copy it into a
[performance report](https://github.com/happy-dwarf-team/bellows/issues/new?template=performance_report.yml).
Benchmark times run to `anvil-game.ready`, the end of start-up, so they are about 1.5 s longer than
the times above, which stop at `Running application`.

## Modules

Each feature is an Anvil module with one switch: in Anvil Manager (**Plugins** tab, under
Bellows), in the Anvil overlay, or in `anvil/anvil.toml` (see [Settings](#settings)). Turning a
module on or off moves you to the Custom settings profile. The groups only set the order. The
Manager shows one sentence per module; the tables below say more, and
[docs/design.md](docs/design.md) has each module's design, check and lab numbers.

The **Default** column: **on** (on unless you turn it off), **profiles** (turned on by both
settings profiles), **mt3** (turned on by the M&T 3.0 profile only), **off** (off until you turn
it on).

### Start-up

| Module | Default | What it does |
| --- | --- | --- |
| **Faster memory allocator** (`mimalloc`) | on | A faster memory allocator for the game's C runtime until the main menu (`mimalloc_scope = "menu"`); later allocations use the Windows heap. `session` keeps it for the whole session, which made the simulation about 5% slower in the lab. |
| **File warm-up** ([`open_warmup`](docs/design.md#open_warmup-and-access-profiles)) | on | Opens the files the game will need ahead of it on parallel threads, from a profile learned per mod set. Meant for the first start after a reboot, when every first open of a file is slow (61 → 15 s in the lab's build before the plugin). The first start after a reboot with the plugin has not been measured, so Bellows makes no claim for it. |
| **RAM prefetch** ([`ram_prefetch`](docs/design.md#ram_prefetch)) | on | Reads and unpacks the DLC archive members the game will need into RAM on worker threads, learned per mod set. Uses up to 1 GB of extra RAM during start-up and at most a quarter of the free memory (`ram_prefetch_budget_mb`). |
| **Path check cache** (`verifypath_listing`) | on | Answers PhysFS path checks from directory listings until the main menu is up; `verifypath_session` keeps it on after that. Its check found 0 differences in about 650,000 answers on three saves. |
| **Lookups from listings** ([`listing_lookup`](docs/design.md#listing_lookup-start-up)) | on | When the game looks for a file again in each mod folder, or tries to open one that is not there, answers from the listings Bellows already reads; the game still opens every existing file. Needs `verifypath_listing`. About 3.2 s less to the main menu on Anbennar, nothing measurable on the base game ([PhysFS lookups from listings](#physfs-lookups-from-listings)). Every 256th answer is also asked of the game, and a difference turns the module off. |
| **File existence index** (`exists_index`) | on | Answers "does this file exist" for the modifier icon check. |
| **Trigger profile lookup** (`trigger_intern`) | on | Faster lookup of each trigger in the game's trigger profile at the end of loading: about 0.4 s instead of 0.6 s. If you turned it off in 0.3.0 or earlier, it stays off; turn it on in Anvil Manager. |
| **Parameter substitution** (`metascript_subst`) | on | Single-pass `$parameter$` substitution in scripted effects. |
| **Conditional blocks** (`metascript_blocks`) | on | Single-pass resolution of the `[[parameter] ...]` blocks of scripted effects and triggers. Matters for mods with large scripted effects, such as Anbennar. |
| **Missing-file cache** ([`attr_cache`](docs/design.md#attr_cache)) | off | Remembers "file not found" answers for game and mod files during start-up. Off because it saves only about 0.1 s next to the other modules. |
| **Keyword cache** ([`token_dict_cache`](docs/design.md#token_dict_cache)) | on | Caches the script tokenizer's keyword lookups (about 0.4 s). |
| **Localisation index** ([`loc_index`](docs/design.md#loc_index-start-up)) | profiles | Stores a localisation key that a mod defines again without walking the whole table from the start; the table and the collision report come out the same. Matters for mods with hundreds of thousands of keys: Europa Expanded: Renewed 62.4 → 40.9 s in the lab. |

### Loading

| Module | Default | What it does |
| --- | --- | --- |
| **Dated lists while loading** ([`history_add`](docs/design.md#history_add-loading)) | on | Adds an entry the game just read to a dated list without first walking the whole list; the list comes out the same. The gain grows with the square of the list: about 0.5 s of "Continue" with the lab's 10 mods (38,000 entries), almost nothing on vanilla (4,300). See [Loading a save](#loading-a-save). |
| **Number reading** ([`fixed_read`](docs/design.md#fixed_read-start-up-and-loading-prototype)) | profiles | Reads plain decimal numbers such as `1124.689` or `-0.5` in scripts and saves without the C runtime's `sscanf`, which the game calls twice per number. Anything else (octal, hex, a sign, text after the number) still goes to the game's code; the values are the same. Matters most for big mods' saves, which hold millions of numbers. |
| **Checksum after the databases** ([`checksum_defer`](docs/design.md#checksum_defer-loading)) | off | Starts the version checksum (the code in brackets next to the version on the main menu) once the databases are loaded, instead of letting the two take turns on the file system. The same files, order and checksum, ready before the main menu. About 1 s less to the main menu on Anbennar, nothing measurable on the base game ([The checksum after the databases](#the-checksum-after-the-databases)). |
| **Path checks after start-up** ([`verifypath_session`](docs/design.md#verifypath_session-loading)) | on | Keeps `verifypath_listing` answering after the main menu, so loading a save finds its textures sooner. A listing is read again once it is 30 s old. Needs `verifypath_listing`. See [Loading a save](#loading-a-save). |

### Simulation

| Module | Default | What it does |
| --- | --- | --- |
| **Country range check** ([`range_witness`](docs/design.md#range_witness-simulation)) | on | Answers the country range check from the province that was in range last time, instead of walking all the country's provinces again. Lab: a year at speed 5 in 20.6 s instead of 27.6 s. Its check writes the first mismatches to `range_witness_mismatches.tsv`. |
| **Frame pacing at speed 5** ([`frame_pacing`](docs/design.md#frame_pacing-simulation)) | on | At speed 5, while you do nothing, draws frames from inside the daily tick every 100 ms instead of the game's 50 ms (`frame_pacing_interval_ms`), and at once when a key press, click or wheel turn waits (`frame_pacing_input = "draw"`). The map updates about 16 instead of 22 times a second; the simulation is the same. Lab: a year in 20.8 s instead of 23.4 s, on Anbennar 48.4 s instead of 55.4 s ([A year of Anbennar at speed 5](#a-year-of-anbennar-at-speed-5)); a real key press handled after 21.6 ms instead of 56.8 ms (median). |
| **Online service pacing** ([`pops_pacing`](docs/design.md#pops_pacing-simulation)) | on | At speed 5 in single player, runs the game's Paradox online-service callbacks every 500 ms instead of twice a frame. What those services bring (Paradox account, friends and chat, telemetry, the news feed, their file storage) can arrive up to 500 ms later; nothing is lost. Achievements and Workshop mods do not go through them. Multiplayer, pauses, menus and other speeds keep the game's rate. Lab: about 1 s less sleep per game year. |
| **Full speed while minimized** ([`never_throttle`](docs/design.md#never_throttle-simulation)) | off | While a single-player game runs at speed 5, sets the game's own flag (the one the console's `timer start` sets) that skips the 100 ms wait per frame of a minimized window. A minimized year takes about 40–60% less time and more processor time per second (about 1.1 cores instead of 0.5–0.7); a visible window does not wait anyway. The simulation is the same. Pauses, menus, other speeds and multiplayer keep the game's waits; the module clears the flag within a second and never clears one the game set itself. See [Minimized at speed 5](#minimized-at-speed-5). |
| **Modifier merge index** ([`modifier_merge`](docs/design.md#modifier_merge-simulation)) | on | Adds large modifier lists (each country's modifiers to every unit's, in the monthly update) with an index instead of a scan per entry: the same entries, order, values and memory growth. Lab: 1.08 µs a merge instead of 10.1 µs, 1.5 million merges compared with the game's, all the same; the year 1720 in 19.45 s instead of 20.64 s (medians, p = 0.02), 1821 in the same direction but not conclusive. |
| **Port table** ([`port_table`](docs/design.md#port_table-simulation)) | on | Rebuilds a country's nearest-port table from one list of its ports, instead of walking its provinces and relations again for every province of the map; the table and the distances stay the game's. Compares every 32nd rebuild with the game's function and goes back to it after a mismatch. Lab: 1,961 rebuilds compared (1720, 1821, Anbennar, the GOG build), 0 differences; a year of 1821 spends 2.0 s in the table instead of 3.1 s. |
| **Province modifier view** ([`province_modifier_view`](docs/design.md#province_modifier_view-simulation)) | on | Reads one value from a province's modifiers in place, instead of copying the whole list first, as each country's daily knowledge refresh does for every province it owns. The same value. |
| **AI army search memo** ([`army_search_memo`](docs/design.md#army_search_memo-simulation)) | on | In the AI's daily search for each army, works out once whether modifier `0xE0` lets it ignore forts' zones of control and what its speed modifier is, instead of for every move. The same answers. Lab: 183 million answers compared on the 1719 and an 1821 save, 0 differences; 99.6–99.8% answered from the memo. |
| **AI conquest list scan** ([`conquer_scan`](docs/design.md#conquer_scan-simulation-prototype)) | profiles | Builds the AI's daily list of provinces worth conquering without the provinces the game's first tests reject (sea, no controller area, the country's own, undiscovered), skips the always-empty list of a free city that is not militarist, and runs the rest on one thread or on the game's worker pool, whichever has been cheaper lately. The same list. Lab, by the module's clocks: on Anbennar about 1 s less a game year (the list in about 300 µs instead of 490 µs, 5,300 times a year, and about 180 µs once those provinces and lists are left out); on the base game, which rebuilds it rarely, about the game's time. Days/s stayed within the runs' spread. |
| **Diplomacy change scan** ([`diplo_scan`](docs/design.md#diplo_scan-simulation-prototype)) | profiles | The game checks every day the "changed" mark of each of a country's relations, one per tag (about 1,900 on Anbennar), to clear the few that are set. A changed relation also marks its country, so the module skips the countries that are not marked. It keeps the marks the diplomacy view reads. |
| **Monthly relation updates** ([`relation_month`](docs/design.md#relation_month-simulation-prototype)) | profiles | The 1st of each month is about 3% faster on Anbennar. Each month every country calls, for each relation, the truce update, the spy network decay, the expiry of timed opinions and the end of war reparations and casus belli; for most pairs none of them changes anything. The module makes the calls in the game's order and leaves one out only when the game's own tests on the same fields would return without a write. |
| **Single modifier reset** ([`modifier_reset_once`](docs/design.md#modifier_reset_once-simulation-prototype)) | profiles | A country's modifier recalculation empties its modifier list (about a dozen heap blocks freed and rebuilt), runs the faction, advisor and princes updates, then empties the list again. The module leaves out the second emptying when nothing on that thread touched the list in between. A few µs per recalculation; no gain is claimed in days per second. |
| **Province flag index** ([`province_flag_index`](docs/design.md#province_flag_index-simulation-prototype)) | mt3 | An `every_province` or `any_province` whose limit starts with `has_province_flag = <name>` tests every province of the map (4,000 and more in big mods). The module keeps, per flag, the provinces that may hold it and visits only those, in the game's order; each still runs the game's limit and body, so the effects and the result are the game's. Matters for mods that run such walks over the map every month. |
| **Script variable read** ([`variable_read`](docs/design.md#variable_read-simulation-prototype)) | mt3 | Reads a province's or country's script variable (`check_variable`, `is_variable_equal`, `which = <variable>`) without the two small heap lists the game builds for every read; the lookup stays the game's. Matters for mods that use variables at scale (MEIOU and Taxes: thousands per province). Lab, MEIOU and Taxes 1.1.1360, a game year, three runs a setting: the 2 January pulse 12.7 → 8.3 s, 1 February 4.6 → 4.2 s. |
| **Per-thread slot lookup** ([`ets_lookup`](docs/design.md#ets_lookup-simulation-prototype)) | mt3 | Finds a thread's own counters and pointers without the game's call into `tbb.dll` for the thread id, and reads a country's cached modifiers without that lookup when its answer cannot change the result. Matters for mods with many modifier and variable reads (MEIOU and Taxes). |
| **Province view icon leak** ([`province_view_leak`](docs/design.md#province_view_leak-interface)) | profiles | While a province view is open, the game builds one or two hidden modifier icons (core cost, hostile attrition) on every update and never deletes them. They stay in the interface for the session and every frame walks them, so the game gets slower the longer you play, most visibly while paused. The module deletes them right after the game drops them, through the game's own code. Nothing in the simulation reads them. |
| **Knowledge refresh index** ([`knowledge_index`](docs/design.md#knowledge_index-simulation-prototype)) | profiles | A country's daily refresh of what it knows of each other country walks every province of that country for a shared culture group, a core, a claim and a colonial claim. The module answers these from the country's lists of cores and claims, a culture-group index and the neighbours of its own and its subjects' provinces, and skips the rest of a pair's update when it would do nothing. Rare cases (a papal colonial grant, a refresh during a province change, a save load or the game's setup) go to the game. Every 256th refresh is checked, and a difference leaves every refresh to the game. |

### Saving

| Module | Default | What it does |
| --- | --- | --- |
| **Save compression** ([`save_compress`](docs/design.md#save_compress-saving)) | on | For compressed saves (`compress_autosave = yes` and the like): the game's own zlib, call for call, with a CRC-32 computed eight bytes at a time instead of one. The file is the game's, byte for byte. Lab, the 1719 save: an autosave in 0.831 s (0.823–0.842) instead of 0.873 s (0.871–0.900). With `save_compress_threads = true` the gamestate is compressed in 1 MiB chunks on several threads (0.612 s, 0.575–0.637): a valid save that the game and other tools read, but with other compressed bytes than the game's. |
| **Script variable save** ([`variable_write`](docs/design.md#variable_write-saving-prototype)) | profiles | Writes a save's `variables={ ... }` blocks without `snprintf` and in one write per block instead of five per line. The file is the game's, byte for byte. Matters for mods that use variables at scale (MEIOU and Taxes: 12 million variables in a save of 1361, most of the save's time); the base game has few. |
| **Skip transfer compression** ([`transfer_skip`](docs/design.md#transfer_skip-loading)) | on | In single player, "Continue" of a text save no longer compresses the whole file at level 9 for a multiplayer transfer nobody receives. Hosted multiplayer keeps it (seen in the game on 15 November 2026: a client received that copy and started the game). Lab, 5 runs per setting: the 64.5 MB save of 1821 in 8.95 s (8.55–9.23) instead of 10.91 s (10.78–11.06), a 40 MB vanilla save of 1450 in 4.47 s (4.35–4.99) instead of 5.84 s (5.70–6.14). Compressed saves have no such copy. |

### For testing

| Module | Default | What it does |
| --- | --- | --- |
| **Diagnostics** (`diagnostics`) | off | The lab's tools: ten profiles and probes, and a check for each module that has one (see [Diagnostics](#diagnostics)). With it off, none of their code runs. |

### Diagnostics

The Diagnostics module holds the lab's tools. Each of its settings is off until you choose it:

- ten profiles and probes: `zip_profile`, `token_dict_profile`, `range_profile`, `tick_profile`,
  `army_search_profile`, `score_probe`, `monthly_probe`, `province_loop_probe`, `alloc_probe` and
  `stat_probe`. What each one records is in its description in
  [`plugin/settings.toml`](plugin/settings.toml);
- under Advanced, `<module>_check` ("Check: <name>") for every module except `mimalloc`,
  `open_warmup`, `verifypath_session`, `frame_pacing` and `never_throttle`: the module runs the
  game's own code as well and counts differences. A check runs while Diagnostics and its module
  are on, and makes the module slower.

These are lab tools: their names, counters and output files may change in any release (see
[Compatibility](#compatibility)).

## AI ties and multiplayer

Bellows changes no rule, and the checks found the modules' answers equal to the game's. A game can
still come out differently in single player, and not all of it is explained yet.

**Ties.** When the AI chooses between options with exactly the same score (two leaders with the
same pips for one army, or two countries its diplomacy rates the same), the game breaks the tie by
where the two objects lie in memory. The `mimalloc` module (on by default) and Bellows' own memory
use change where the game's objects end up, so such a tie can go the other way than in a game
without Bellows. The choice is as valid as the game's own, the other of two equal options, and
from then on that game takes its own course. Two computers without Bellows lay out memory
differently too, so the same happens between them.

**Timing.** Ties do not explain everything. In the lab, runs of one vanilla save of 1444 sometimes
became a different game with the same seed, also with no Bellows at all. Those runs used the
game's `-seed` option, which also runs the AI's daily work on one thread; the year timings in this
README ran without it, as a player's game does. In every case we traced, one AI command landed on
the other side of the game's daily tick, so the order depends on timing.

- Bellows makes that happen more often: in a planned series at speed 2 with the defaults of 1.2,
  11 of 30 runs went the other way, against 1 of 30 without Bellows (sign test over paired
  blocks, p = 0.002), each time at the same point of that save. That is one save, one speed and
  one computer; we don't know how often it happens over a whole campaign.
- The defaults of 1.4, which have not changed since, went through a stricter check: at speed 5
  with `-seed`, and with a lab plugin that breaks the known ties by a stable rule instead of the
  memory address. On the save of Russia of 17 March 1719, over 60 game days, every run gave the
  same random draws and the same commands, byte for byte: six without Bellows, then two with
  Bellows 1.4.1 at its defaults and one more without, 9 November 2026. That shows the default
  modules change no draw of the game. It does not show that a game without `-seed`, where timing
  matters, comes out the same. Both orders are normal games.

**Multiplayer.** The known ties are safe here: the host's AI makes these choices and sends them to
every player as commands, so every game gets the same choices whoever runs Bellows. In the lab the
host ran Bellows with default settings and the other computer ran none, at speed 3 because the
other computer could not keep up at 5: 233 game days on 0.17.0, 231 on the code of 1.3.0 and 203
with the defaults of 1.4. In all three runs the game's usual out-of-sync check, the one players
get, which compares the random-number count and seed, reported nothing; a single extra random draw
on the host was shown to trip it within 2 game days. The runs did not use `-hardoos`, which compares all 140 checksums
of the game state, so they do not show that the whole state stayed the same. All used one save of
1444, and none had Bellows on the other computer. Details in
[bellows#79](https://github.com/happy-dwarf-team/bellows/issues/79) and the
[design notes](docs/design.md#4-correctness-safeguards-d).

## Settings

**Modules.** Besides Anvil Manager and the overlay, you can turn a module (`[[modules]]` in
[`plugin/plugin.toml`](plugin/plugin.toml)) on or off in `anvil/anvil.toml` by its name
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

The defaults, labels and descriptions are in [`plugin/settings.toml`](plugin/settings.toml). Your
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
[`plugin/translations/`](plugin/translations/). The translations are drafts that native speakers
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
[docs/release-gate.md](docs/release-gate.md); the changelog says so. Not covered: the Diagnostics
module's settings (lab tools), and the wording of the lines and counters Bellows writes to
`anvil/anvil.log`, the fields it adds to the Benchmark report and the modules' `.tsv` files, which
may change in any release.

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
  [Measure your own](#measure-your-own)) gives a fair number.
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

## Building

Visual Studio 2022 (or Build Tools) with the C++ workload, CMake ≥ 3.28, Git (fetches mimalloc
3.5.3, toml++ 3.4.0 and the Anvil SDK).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --component plugin --prefix dist
```

The plugin folder as Anvil loads it is `build/plugin/bellows/`. The Anvil SDK (the `AnvilPlugin`
CMake package, its headers and `anvil.exe`) is the SDK archive of the Anvil release
`SB_ANVIL_VERSION` in `CMakeLists.txt` (1.28.0), downloaded by the first configure and checked
against its SHA-256. To use an unpacked SDK archive, or one installed from a local Anvil checkout,
pass `-DAnvilPlugin_DIR=<sdk>/cmake`. After changing `plugin/symbols.toml`, see
[CONTRIBUTING.md](CONTRIBUTING.md#game-addresses).

The Steam Workshop mod is the `workshop/` folder, and a published release publishes it; how that
works and how to set it up is in [docs/workshop.md](docs/workshop.md). Contributions, the commit
convention and the release process: [CONTRIBUTING.md](CONTRIBUTING.md).

## License

MIT, see [LICENSE](LICENSE). Bundles mimalloc (MIT, Microsoft) and zlib (zlib License, Jean-loup
Gailly and Mark Adler). Bellows is an unofficial community project, not affiliated with or
endorsed by Paradox Interactive.
