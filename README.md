# Bellows

[![build](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/happy-dwarf-team/bellows)](https://github.com/happy-dwarf-team/bellows/releases/latest)
[![Steam Workshop](https://img.shields.io/badge/Steam%20Workshop-Bellows-1b2838?logo=steam)](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170)
[![License: MIT](https://img.shields.io/github/license/happy-dwarf-team/bellows)](LICENSE)

**Faster Europa Universalis IV start-up, simulation and saves.** Bellows is an
[Anvil](https://github.com/happy-dwarf-team/anvil) plugin. The game starts faster
and years pass sooner at speed 5. It changes no game files and no rule, and in
the Diagnostics module's checks the modules' answers match the game's own. A game can still come out
differently, see [AI ties and multiplayer](#ai-ties-and-multiplayer). Like a
smith's bellows, it gets the forge hot sooner.

**Install guide:
[anvil.happydwarf.dev/plugins/bellows](https://anvil.happydwarf.dev/plugins/bellows/).**
Players can also subscribe on the
[Steam Workshop](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170).
The team's other tools for EU4 are on [happydwarf.dev](https://happydwarf.dev/).

Bellows needs **Anvil 1.28 or newer** (each feature is an Anvil module with its own switch, and
Anvil picks a settings profile for your mods, see [Settings](#settings); Bellows has more than the
32 modules older Anvil allows; Bellows 2.x runs on Anvil 1.23 and later, Bellows 1.8 on Anvil 1.7
to 1.22) and EU4 1.37.5 (Steam, Windows
64-bit), 1.37.5.2 or 1.37.5.0 (GOG, Windows 64-bit). Anvil checks every game address against `eu4.exe`
before it loads Bellows ([`plugin/symbols.toml`](plugin/symbols.toml),
[design §6d](docs/design.md#6d-the-gog-build-13752-d)). On another build, or on
any mismatch, it skips the plugin, gives the reason in `anvil/anvil.log`, and the
game starts normally.

Settings, their values and the Anvil requirement stay the same in every 1.x
release (see [Compatibility](#compatibility)). What 1.0 was checked against is in
[#90](https://github.com/happy-dwarf-team/bellows/issues/90). See also the
[releases](https://github.com/happy-dwarf-team/bellows/releases),
[CHANGELOG.md](CHANGELOG.md) and the design notes in [docs/design.md](docs/design.md).

Formerly **EU4 Startup Boost** (plugin id `eu4-startup-boost`, up to 0.5.0): see
[Updating from EU4 Startup Boost](#updating-from-eu4-startup-boost).

## Measured

EU4 1.37.5 (Steam, Windows 64-bit, 10 UI/graphics/music mods), warm start to
the main menu (`Running application` in `system.log`), original `eu4.exe`,
Anvil 1.8.0 and Bellows 0.19.0 from the release files (checksums and build
attestations checked), Bellows with default settings and the profiles it
learned on an earlier start, 5 interleaved starts each with the order turned
every round, 3 November 2026:

| Setup | Starts | Median |
| --- | --- | ---: |
| Anvil without plugins | 40.99 / 39.73 / 40.81 / 47.69 s | 40.90 s |
| Anvil + anvil-game | 41.36 / 40.63 / 40.48 / 40.80 / 46.91 s | 40.80 s |
| Anvil + anvil-game + Bellows 0.19.0 | 12.76 / 12.49 / 12.47 / 13.31 / 12.81 s | **12.76 s** |

So about 28 s less, a start a little over three times as fast. Bellows needs
the standard plugin anvil-game, which on its own made no difference. One
start without plugins (55.05 s) ran while a build used the same processor
and is left out; the fifth round without Bellows (46.91 s and 47.69 s) was
slower for a reason not found and is kept. Unlike the 0.10.0 series, the
starts did not wait for an idle processor. The first start with the profile
shipped in the release was not timed cleanly in this series.

The game's `setup.log`, `error.log` and `system.log` were the same, apart
from times and counts, in every round with and without Bellows. With default
settings the modules also compare a sample of their answers with the game's
own code (about 45,700 comparisons per start): 0 differences, and no module
`FAILED`.

Earlier: Bellows 0.10.0 on Anvil 1.5.0 (October 2026, 3 starts each, every
start after 15 s of an idle processor) took 12.28 s against 39.51 s with
anvil-game alone.

### A big mod set: Anbennar

Anbennar with Proper 2K UI Enhanced and P2KE Patch - Anbennar (the Workshop
items as of 26 October 2026), warm start to the main menu, original
`eu4.exe`, Anvil 1.5.2 and Bellows 0.14.0 from the release files, Bellows with
default settings and the profiles it learned on earlier starts, 5 interleaved
starts each, in a separate game profile with no other game running:

| Setup | Starts | Median |
| --- | --- | ---: |
| Without Anvil | 85.32 / 87.19 / 84.64 / 85.29 / 86.01 s | 85.32 s |
| Anvil + anvil-game + Bellows 0.14.0 | 22.42 / 21.81 / 21.83 / 22.47 / 23.01 s | **22.42 s** |

About 10 s of that gain comes from `metascript_blocks` (0.14.0), which matters
for Anbennar's large scripted effects and makes no difference on the 10-mod set
above. The game's logs were the same in all five pairs of starts. The first
start after a reboot was not measured on this mod set.

### A year at speed 5

Every default setting together, against the same game without Bellows: EU4 1.37.5
(Steam), original `eu4.exe`, the game's main thread on one processor and 8 workers in
both of its pools. Two years at speed 5: 1720, from the save of Russia on 17 March 1719
warmed up to 1 January 1720, and the year from 1 March 1821 on an autosave of a late
game, in observer mode. Anvil 1.13.0, anvil-game and Tongs (which drives the run) were
in all three setups. One game per run, interleaved, each after a check that the
processor was idle, 7 November 2026. Bellows was 1.3.0 from the release files: once with
its defaults, and once with `port_table`, `province_modifier_view`, `army_search_memo`
and `pops_pacing` set to `on`, which is what the defaults became in 1.4.

| Setup | Year 1720, sorted | Median | Year from March 1821, sorted | Median |
| --- | --- | ---: | --- | ---: |
| Without Bellows | 24.95 / 25.55 / 27.10 / 27.44 / 27.98 / 30.86 s | 27.27 s | 33.79 / 34.05 / 36.81 s | 34.05 s |
| With Bellows, the defaults of 1.3 | 18.41 / 18.68 / 19.21 / 19.60 / 19.77 / 20.27 s | 19.41 s | 22.21 / 24.83 / 25.04 / 25.30 s | 24.94 s |
| With Bellows, default settings | 16.16 / 16.57 / 16.77 / 16.94 / 17.04 / 17.35 s | **16.86 s** | 19.06 / 20.57 / 21.60 / 22.19 s | **21.09 s** |

So more than a third less in both years. The four modules together, against the
defaults of 1.3, took 13.1% off 1720 (exact permutation test of the medians, p = 0.013)
and 15.4% off 1821 (p = 0.057 with four games each, so not below 0.05, though the ranges
do not overlap). That number is for the four together and says nothing about each of them.

All modules reported 0 differences from the game's own answers. Two games of 1720 in
which an event held the game paused were thrown out, as the method requires, and the
series reached its time limit with 3 or 4 games of 1821 per setup. In 1720 five of the six
games without Bellows ran after the other setups' first round, so that row is weaker
than the comparison of the two Bellows rows. This is one machine and two saves: your
years will differ with your processor and your campaign.

### A year of Anbennar at speed 5

`frame_pacing` alone, on and off, on the Anbennar mod set above (the same three
Workshop items): a save of Verne on 11 November 1444, warmed up to 1 January 1445,
then the year 1445 at speed 5. EU4 1.37.5 (Steam), original `eu4.exe`, Anvil 1.13.0,
anvil-game and Tongs 0.26.1 (which drives the run), and a build of Bellows with the
defaults proposed for 1.4 (`port_table`, `province_modifier_view`, `army_search_memo`
and `pops_pacing` on as well) plus `tick_profile`, the same in both setups except
`frame_pacing`. One game per run, interleaved (on, off, off, on, on, off, off, on),
each after a check that the processor was idle, 7 November 2026:

| Setup | Year 1445 | Median |
| --- | --- | ---: |
| `frame_pacing = "off"` | 54.15 / 53.42 / 57.90 / 56.69 s | 55.42 s |
| `frame_pacing` on (default) | 46.52 / 46.98 / 49.87 / 54.60 s | **48.42 s** |

So about 7 s (13%) less, about as much as on the base game. The ranges overlap by one
run (the slowest with `frame_pacing`, 54.60 s, against the fastest without, 53.42 s),
and with four runs each a permutation test of the medians gives p = 0.09: the
direction is clear, the size is not pinned down. In `tick_profile`, frames drawn
inside the daily tick took 7.9 s of the year without `frame_pacing` and 1.8 s with
it (medians). No run was paused during the year; in one run `tick_profile` missed
11 of 364 days, the year's time is complete.

What differs from the 1720 series: the game ran on processors 1–7 with its main
thread on one of them and 6 workers in each pool, not 8, and the year was not
compared with the game without Bellows. This is one machine, one graphics card and
resolution, and one save: how much a frame costs decides how much `frame_pacing`
saves, so your years will differ.

### Minimized at speed 5

`never_throttle` off and on, with the game window minimized for the measured year,
on the base game (the save of Russia, the year 1720) and on the Anbennar mod set
above (the year 1445). EU4 1.37.5 (Steam), original `eu4.exe` started from a copy
of the game folder, Anvil 1.13.0, anvil-game and Tongs 0.26.1, a build of Bellows
with the 1.4 defaults apart from `never_throttle`. Five games per setup and save,
interleaved, 9 November 2026 (the visible games in a separate series):

| Save | Window | `never_throttle` off | `never_throttle` on |
| --- | --- | --- | --- |
| Russia, 1720 | minimized | 81.35–83.86 s, median 82.94 s | 30.23–35.79 s, median **34.37 s** |
| | visible | 20.52–50.39 s, median 23.68 s | 21.70–33.82 s, median 24.13 s |
| Anbennar, 1445 | minimized | 105.69–110.08 s, median 107.11 s | 61.78–66.47 s, median **65.26 s** |
| | visible | 42.69–48.39 s, median 46.03 s | 42.54–52.06 s, median 44.67 s |

So a minimized year takes 59% less on the base game and 39% less on Anbennar; the
ranges do not overlap, and a permutation test of the medians gives p = 0.048 on
each save, the lowest possible with five games each. A minimized game at speed 5
used 1.15 cores instead of 0.49 (base game) and 1.16 instead of 0.73 (Anbennar),
about the same processor time for the year in less wall time. Paused and minimized
for 30 s after the year, it used 0.077 against 0.074 and 0.034 against 0.035 cores,
and the flag was cleared in every game.

With the window visible the game does not wait, and the module changes nothing
there: the medians differ by +1.9% (base game) and −3.0% (Anbennar), the ranges
overlap and the permutation tests give p = 1.0 and 0.71. Other work on the same
computer slowed two visible base-game years (50.39 s off, 33.82 s on); the
medians do not move with them. The game ran on processors 1–7 with its main thread on one
of them and 6 workers in each pool. Not measured: a window covered but not
minimized, full screen with alt-tab, laptops on battery, multiplayer.

### The checksum after the databases

`checksum_defer` off (`"verify"`, which hooks the same functions and only logs
times) and `"on"`, warm starts to the main menu (`Running application` in
`system.log`), EU4 1.37.5 (Steam), original `eu4.exe` started from a copy of the
game folder on processors 1–7, Anvil 1.13.0 and anvil-game, Bellows defaults
apart from these settings and the profiles it learned on a warm-up start. Five
starts per setting, in the order `off on on off off on on off off on`, after one
warm-up start, 9 November 2026:

| Mod set | Bellows build | `checksum_defer` off | `"on"` | Difference |
| --- | --- | --- | --- | ---: |
| Anbennar (above) | 1.4.1 + the module | 21.89–22.53 s, median 22.09 s | 20.69–21.05 s, median **20.98 s** | −1.11 s |
| | 1.5 + `never_throttle = "on"` + the module | 22.08–26.10 s, median 22.56 s | 21.22–23.41 s, median **21.55 s** | −1.01 s |
| Base game | 1.4.1 + the module | 11.54–11.80 s, median 11.58 s | 11.29–11.62 s, median 11.47 s | −0.12 s |
| | 1.5 + `never_throttle = "on"` + the module | 11.69–12.82 s, median 11.72 s | 11.29–11.68 s, median 11.44 s | −0.28 s |

On Anbennar the databases load 2.3–2.5 s sooner and the events and the rest of the
start take 1.2–1.3 s longer, since the checksum now runs alongside them. In the
first series the ranges do not overlap; in the second two slow starts (26.10 s
off, 23.41 s on) make them overlap, and a permutation test of the medians gives
p = 0.24. On the base game the checksum takes about 2 s and the databases barely
wait for it: in the second series 0.27 s of the 0.28 s comes before the checksum
starts, so it is not the module.

The checksum ended before the main menu was ready in every start with `"on"`,
1.0–1.4 s before on the base game and 3.0–3.3 s before on Anbennar, and the menu
took it in its next poll, about 2 s after `Running application`, as without the
module. `setup.log`, `error.log` and `system.log` had the same lines in every start
of a mod set. Every capture of the main menu showed the same version code, `(1824)`
on Anbennar and `(491d)` on the base game, and none showed `Calculating
Version...`. Multiplayer compares that code, and ironman and achievements use it,
so they get the same value. Not measured: the first start after a reboot or a slow
disk (the margin before the menu is smallest on the base game), other mod sets,
and multiplayer with the module on.

### PhysFS lookups from listings

`listing_lookup` off (the default before 2.1) and `"on"`, warm starts to the main menu
(`Running application` in `system.log`), EU4 1.37.5 (Steam), original `eu4.exe`
started from a copy of the game folder on processors 1–7, Anvil 1.13.0 and
anvil-game, Bellows defaults otherwise and the profiles it learned on a warm-up
start. Five starts per setting, in the order `off on on off off on on off off on`,
after one warm-up start, 10 November 2026:

| Mod set | `listing_lookup` off | `"on"` | Difference |
| --- | --- | --- | ---: |
| Anbennar (above) | 21.94–22.37 s, median 22.08 s | 18.71–19.53 s, median **18.86 s** | −3.23 s |
| Base game | 11.35–11.99 s, median 11.65 s | 11.32–11.62 s, median 11.58 s | −0.07 s |

On Anbennar the ranges do not overlap (permutation test of the medians
p = 0.048): the start before the application is created is 1.1 s shorter and the
databases 1.6 s, while the events take as long as before. Each start with
`"on"` answered about 71,000 of the file system's second looks at a mod folder
and skipped about 28,000 opens of files that are not there. On the base game
without mods nothing reaches the module, and the medians differ within the
spread (p = 0.24). `setup.log`, `error.log` and `system.log` had the same lines in
every start of a mod set, and every capture of the main menu showed the same
version code, `(1824)` on Anbennar and `(491d)` on the base game. One start per
mod set with `"verify"`, which asks the game every time and returns its answer,
compared about 100,000 answers on Anbennar and 5,500 on the base game: 0
differences. Not measured: the first start after a reboot, other mod sets, the
GOG build in the game (its addresses are checked against both GOG builds), and
`listing_lookup` together with `checksum_defer = "on"`.

### Loading a save

"Continue" on the main menu until the game is ready, EU4 1.37.5 (Steam), original
`eu4.exe`, Anvil 1.9.0, a build of Bellows from before 1.2 with default settings
apart from the settings shown, each run a new start of the game, interleaved, 4 November 2026:

| Save | Setup | Runs | Median (range) |
| --- | --- | ---: | --- |
| 1821, text, 64.5 MB, 10 mods | Bellows 1.1 defaults | 5 | 8.55 s (8.32–8.88) |
| | + `verifypath_session` | 5 | 6.79 s (6.72–7.09) |
| | + `history_add` as well | 5 | **6.27 s** (6.13–6.92) |
| 1450, text, 40 MB, vanilla | Bellows 1.1 defaults | 3 | 4.43 s (4.28–4.86) |
| | + both | 3 | **4.22 s** (4.15–4.40) |

The game's `setup.log`, `error.log`, `system.log` and `game.log` were the same
apart from times and counts, and so were the game's random count and its own
values for three countries, the player and three provinces read after the load.
A compressed save, a first load after a reboot, multiplayer and the GOG build were
not timed.

### Bellows 1.6.0 against the game without it

The current releases, Bellows with default settings, against the same game without
Bellows, 10 November 2026. Without Bellows means Anvil 1.18.0 and anvil-game, and in
the years also Tongs 0.30.0, which drives the run. With Bellows is the same plus Bellows 1.6.0
from the release files, with no setting changed. Every series ran 5 games per setup
in the order without, with, with, without, without, with, with, without, without, with,
each after a check that the processor was idle, without the game's `-seed` option.

**This is a different setup from the series in "A year at speed 5" above, so do not
compare their seconds.** Those years ran with the game's main thread alone on one
processor and 8 workers in both of its pools. These ran the way the game runs on its
own on this machine:

- the game on processors 1–7, its main thread on processor 4, placed there by the game
  itself, and 6 workers in each pool, as the game chose them;
- EU4 1.37.5 (Steam), original `eu4.exe`, started from a copy of the game folder with a
  separate game profile for each series;
- one machine.

| Series | Without Bellows | With Bellows | Difference |
| --- | --- | --- | ---: |
| The year 1720 at speed 5 (save of Russia on 17 March 1719, warmed up to 1 January 1720, window on top) | 35.12 s (33.91–38.61) | **21.29 s** (20.50–21.86) | **39% less** |
| Warm start of the base game, no mods, to the main menu (`Running application`) | 24.58 s (24.33–24.86) | **11.69 s** (11.38–11.92) | **52% less** |
| The year 1445 of Anbennar at speed 5 (the Anbennar mod set above, save of Verne on 11 November 1444, observer mode) | 50.00 s (48.16–53.38) | 45.69 s (41.38–51.26), 4 games | 8.6% less, ranges overlap |

Medians, with the fastest and slowest game in brackets.

- **The base game.** Both ranges are apart in the year and in the start (exact
  permutation test of the medians: p = 0.048 for each, the smallest five games each
  allow).
  - Every year ran 365 days without a pause, at speed 5 throughout.
  - The game's logs were the same, apart from times and counts, in all 10 starts.
  - The modules reported 0 differences from the game's own answers.
- **Anbennar.** The gain is small and uncertain: the slowest game with Bellows took
  longer than the fastest without, and p = 0.095. Two games with Bellows did not reach
  the year and are not counted:
  - in one, the lab's driver found the lobby's save list empty;
  - the other was the lab's own mistake (it started with the wrong game profile).

The start was warm: a start after a reboot was not timed. The Steam build only, no
multiplayer.

### Measure your own

Anvil Manager (`AnvilManager.exe` in the game folder) has a **Benchmark** tab
since Anvil 1.5. It starts the game again and again, without Bellows and with it
in turn. Each start quits by itself once the game is ready, and nothing in your
saves, mods or `anvil.toml` changes. The tab shows the median and spread per
setup, and separately any cold starts (after a reboot) the series contained. You
can send the report to the Anvil project, after seeing exactly what is sent, or
copy it into a
[performance report](https://github.com/happy-dwarf-team/bellows/issues/new?template=performance_report.yml).
Bellows 0.10.0 and newer adds its module states and counters to the report.

Benchmark times run to `anvil-game.ready`, the end of start-up, so they are
about 1.5 s longer than the times above, which stop at `Running application`.

## Modules

Each feature is a module, and its switch is the only one: Anvil Manager (Plugins tab, under
Bellows) or the Anvil overlay turns it on or off. The groups are only for order. What a module
says in the Manager is one sentence; the details are here.

### Start-up

| Module | What it does |
| --- | --- |
| **Faster memory allocator** (`mimalloc`) | Faster memory allocator for the game's C runtime until the main menu (`mimalloc_scope = "menu"`, the default; later allocations use the Windows heap), or for the whole session (`session`, which made the simulation about 5% slower in the lab) |
| **File warm-up** (`open_warmup`) | Opens the files the game will need ahead of it on parallel threads, from a profile learned per mod set (meant for the first start after a reboot, when every first open of a file is slow: 61 → 15 s in the lab's build before the plugin; the first start after a reboot with the plugin has not been measured, so Bellows makes no claim for it) |
| **RAM prefetch** (`ram_prefetch`) | Reads and unpacks the DLC archive members the game will need into RAM on worker threads (learned per mod set; uses up to 1 GB of extra RAM during start-up and at most a quarter of the memory free at that moment, setting `ram_prefetch_budget_mb`) |
| **Path check cache** (`verifypath_listing`) | Answers PhysFS path checks from directory listings until the main menu is up; Path checks after start-up (`verifypath_session`) keeps it on after that. Its check compares every answer, also after the main menu: 0 differences in about 650,000 answers on three saves. Lab: see [Loading a save](#loading-a-save) |
| **Lookups from listings** (`listing_lookup`) | **On by default since 2.1.** Once a file path passed PhysFS's checks, the game asks each mod folder once more whether the file is there, and tries to open it in every folder that has its parent folder, also where the file is not. With the module on (and `verifypath_listing` on) both answers for files that are not there come from the directory listings Bellows already reads; every existing file is still opened by the game. Matters for big mod sets that replace folders: lab, about 3.2 s less to the main menu on Anbennar, nothing measurable on the base game; the game's logs and the checksum on the menu were the same in every start. Every 256th answer is also asked of the game, and a difference turns the module off; its check asks every time. See [PhysFS lookups from listings](#physfs-lookups-from-listings) |
| **File existence index** (`exists_index`) | Answers "does this file exist" for the modifier icon check |
| **Trigger profile lookup** (`trigger_intern`) | Faster lookup of each trigger in the game's trigger profile at the end of loading (~0.4 s instead of ~0.6 s for the game's own code with the shipped trigger profile; a `config.toml` written by 0.3.0 or earlier turned it off; 1.x carried that choice into `settings.toml`, and 2.x keeps it from there, so turn it on in Anvil Manager. 2.x no longer reads `config.toml`) |
| **Parameter substitution** (`metascript_subst`) | Single-pass `$parameter$` substitution in scripted effects |
| **Conditional blocks** (`metascript_blocks`) | Single-pass resolution of the `[[parameter] ...]` blocks of scripted effects and triggers (matters for mods with large scripted effects, e.g. Anbennar) |
| **Missing-file cache** (`attr_cache`) | Remembers "file not found" answers for game and mod files during start-up (off by default: ~0.1 s left next to the other modules) |
| **Keyword cache** (`token_dict_cache`) | Caches the script tokenizer's keyword lookups (~0.4 s) |
| **Localisation index** (`loc_index`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Stores a localisation key that a mod defines again, and lists the hash collisions, without walking the whole table from the start; the table and the report come out the same (Europa Expanded: Renewed 62.4 → 40.9 s in the lab). Matters for mods with hundreds of thousands of keys (Europa Expanded: Renewed); the base game and smaller mods barely reach it |

### Loading

| Module | What it does |
| --- | --- |
| **Dated lists while loading** (`history_add`) | **On by default since 1.2.** Adds an entry the game just read to a dated list without first walking the whole list to see whether that new entry is in it; the list comes out the same. The gain grows with the square of the list, so it depends on the mods: about 0.5 s of "Continue" with the lab's 10 mods (38,000 entries, 154 million list steps), almost nothing on vanilla (4,300 entries, 2 million steps). Its check lets the game walk and compares: 0 differences. See [Loading a save](#loading-a-save) |
| **Number reading** (`fixed_read`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Reads plain decimal numbers such as `1124.689` or `-0.5` in scripts and saves without the C runtime's `sscanf`, which the game calls twice per number; anything else (octal, hex, a sign, text after the number) still goes to the game's code, and the values are the same. Matters most for big mods' saves, which hold millions of numbers. Its check runs the game's code on every number and compares |
| **Checksum after the databases** (`checksum_defer`) | **Off by default.** At start-up the game reads the files of its version checksum (the code in brackets next to the version on the main menu) while it loads its databases, and the two take turns on the file system. With the module on, the checksum starts once the databases are loaded: the same files in the same order and the same checksum, ready before the main menu is. Lab: about 1 s less to the main menu on Anbennar, nothing measurable on the base game; the game's logs and the checksum on the menu were the same in every start. Its check only logs the times. See [The checksum after the databases](#the-checksum-after-the-databases) |
| **Path checks after start-up** (`verifypath_session`) | On by default since 1.2. Keeps `verifypath_listing` answering after the main menu is up, so loading a save finds its textures sooner; a listing is then read again once it is 30 s old. Needs `verifypath_listing`. Lab: see [Loading a save](#loading-a-save) |

### Simulation

| Module | What it does |
| --- | --- |
| **Country range check** (`range_witness`) | Answers the country range check from the province that was in range last time instead of walking all of the country's provinces again; same answers as the game's code (lab: a year at speed 5 in 20.6 s instead of 27.6 s). Its check compares every answer with the game's and writes the first mismatches to `range_witness_mismatches.tsv` |
| **Frame pacing at speed 5** (`frame_pacing`) | **On by default since 0.15.** At the fastest speed, draws frames from inside the daily tick less often while you do nothing (setting `frame_pacing_interval_ms`, 100 ms; the game's own is 50 ms), and at once when a key press, click or wheel turn waits (`frame_pacing_input = "draw"`). The simulation is the same; the map updates about 16 instead of 22 times a second at speed 5 while you do nothing (lab: a year at speed 5 in 20.8 s instead of 23.4 s, on Anbennar 48.4 s instead of 55.4 s, see [A year of Anbennar at speed 5](#a-year-of-anbennar-at-speed-5); a key press at speed 5 handled after 21 ms instead of 51.5 ms in the median, a real key press after 21.6 ms instead of 56.8 ms) |
| **Online service pacing** (`pops_pacing`) | **On by default since 1.4.** At the fastest speed in single player, runs the game's Paradox online-service callbacks every 500 ms instead of twice a frame; with nothing to deliver, each run makes the main thread sleep 1 ms. The simulation is the same. What those services bring (Paradox account, friends and chat, telemetry, the news feed, their file storage) can arrive up to 500 ms later while the game runs at that speed; nothing is left out for good. Achievements and Workshop mods do not go through them. Multiplayer, pauses, menus and other speeds keep the game's rate. Its check runs them as the game does and counts what would be left out. Lab: its counters show about 1 s less sleep per game year. See [A year at speed 5](#a-year-at-speed-5) |
| **Full speed while minimized** (`never_throttle`) | **Off by default.** While a single-player game runs at speed 5, sets the game's own flag (the one the console's `timer start` sets) that skips the main loop's waits: with the window minimized the game otherwise waits 100 ms a frame. A minimized year then takes about 40–60% less time; with the window visible both waits are already 0 ms, so nothing changes. The simulation is the same; only the pace changes, as with `frame_pacing`. A minimized game at speed 5 uses more processor time per second (lab: about 1.1 cores instead of 0.5–0.7). Pauses, menus, other speeds and multiplayer keep the game's waits; the module clears the flag within a second and never clears one the game set itself. See [Minimized at speed 5](#minimized-at-speed-5) |
| **Modifier merge index** (`modifier_merge`) | **On by default.** Adds large modifier lists (each country's modifiers to every unit's in the monthly update) with an index instead of a scan per entry: the same entries, order, values and memory growth as the game's code. Its check runs the game's merge and compares. Lab: 10.1 µs a merge against 1.08 µs, so about 0.7 s less in the merge per game year (about 3% of a year at speed 5 in 1720, 2% in 1821); 1.5 million merges compared with the game's, all the same. SIMULATION: the year 1720 in 19.45 s instead of 20.64 s (medians, p = 0.02); in 1821 the same direction, not conclusive |
| **Port table** (`port_table`) | **On by default since 1.4.** Rebuilds a country's table of the nearest port from one list of its ports instead of walking its provinces and relations again for every province of the map; the table and the distances stay the game's. Its check runs the game's function and compares every cell; without it the module does that for every 32nd rebuild (3 and 5 times in the lab's years of 1720 and 1821, which had 118 and 187 rebuilds) and goes back to the game's function after a mismatch. Lab: 1,961 rebuilds compared on saves of 1720 and 1821, two Anbennar saves and the GOG build, 0 differences; by the module's clocks a year of 1821 spends 2.0 s in the table instead of 3.1 s. See [A year at speed 5](#a-year-at-speed-5) |
| **Province modifier view** (`province_modifier_view`) | **On by default since 1.4.** Reads one value from a province's modifiers in place instead of copying the whole list first (the daily knowledge refresh of every country does this for each province it owns): the same value as the game's code. Its check runs the game's copy and compares. See [A year at speed 5](#a-year-at-speed-5) |
| **AI army search memo** (`army_search_memo`) | **On by default since 1.4.** In the AI's daily search for each army, in a path search and when a unit's moves from a province are listed, works out once whether modifier `0xE0` lets the army ignore forts' zones of control and what its speed modifier is, instead of for every move (each of these builds a modifier list from the army's regiments): the same answers. Its check runs the game's check for every move and compares. Lab: 183 million answers compared with the game's on the 1719 save and an 1821 save, 0 differences; 99.6–99.8% of the checks answered from the memo. See [A year at speed 5](#a-year-at-speed-5) |
| **AI conquest list scan** (`conquer_scan`) | Since 2.2. **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Builds the AI's daily list of provinces worth conquering without the provinces the game's first tests answer with 0 (sea, no controller area, the country's own, undiscovered), and skips the list of a free city that is not militarist, which is always empty; the rest runs either on one thread or on the game's worker pool, whichever has been cheaper lately: the same list. Its check runs the game's loop and both ways, compares the lists and times all three. Lab, by the module's clocks: on Anbennar about 1 s less a game year from 11.11.1444 to 1.3.1447 (the list took about 300 µs instead of about 490 µs, 5,300 times a year); leaving out those provinces and lists took it to about 180 µs (about 0.55 s less a year, 0 differences when every list was checked); on the base game, which rebuilds it rarely, the pool way takes about the game's time. Days/s stayed within the runs' spread |
| **Diplomacy change scan** (`diplo_scan`) | Since 2.2. **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Every day the game reads the "changed" mark of each of a country's diplomatic relations, one per tag (about 1,900 on Anbennar), to clear the few that are set. Every change of a relation also marks its country, so the module skips the countries that are not marked; it keeps the marks the diplomacy view reads and gives each back when the view asks. Its check counts the set marks of every skipped country and times the game's scan of it |
| **Monthly relation updates** (`relation_month`) | Since 2.3. **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. On Anbennar the 1st of each month is about 3 % faster. Every month each country walks its relations, one per tag, and for each calls the truce update, the spy network decay and the expiry of timed opinions; a living country also checks, for every other country, the end of war reparations and of casus belli. For most pairs none of these calls changes anything. The module runs both walks itself, in the game's order and with every call that can change something, and leaves out a call only when the game's own tests on the same fields would return without a write. Its check makes every call as well and counts the calls that wrote anything |
| **Single modifier reset** (`modifier_reset_once`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. When the game recalculates a country's modifiers it empties the country's modifier list (freeing and rebuilding about a dozen heap blocks and their names), runs the faction, advisor and princes updates, and then empties the same list again before it adds every contribution. The module leaves the second emptying out when nothing on that thread emptied or filled the list in between (a change of the leading faction recalculates the country inside the first call, so the game's second emptying runs then). Its check compares the list and its values with a copy taken after the first emptying. A small saving per recalculation (a few µs); no gain is claimed in days per second. |
| **Province flag index** (`province_flag_index`) | **On in the M&T 3.0 settings profile** (see [Settings](#settings)), off in Default; to turn it on there, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. An `every_province` or `any_province` whose limit starts with `has_province_flag = <name>` makes the game test every province of the map (4,000 and more in big mods) for the flag. The module keeps, per flag, the set of provinces that may hold it and visits only those, in the game's order; each visited province still runs the game's limit and body, so the effects, their order and the result are the game's. Mods that recalculate a value over the map with such walks every month spend most of that month in them. Its check visits every province as the game does and counts the ones the index would have skipped |
| **Script variable read** (`variable_read`) | **On in the M&T 3.0 settings profile** (see [Settings](#settings)), off in Default; to turn it on there, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Reads a province's or country's script variable for a scope (`check_variable`, `is_variable_equal`, `which = <variable>`) without the two small heap lists the game builds for every read; the lookup itself stays the game's. Its check runs the game's read every time and compares. Matters for mods that script with variables at scale (MEIOU and Taxes: thousands per province); the base game barely uses them. Lab, MEIOU and Taxes 1.1.1360 for a game year, three runs a setting: the 2 January pulse 12.7 → 8.3 s, 1 February 4.6 → 4.2 s |
| **Per-thread slot lookup** (`ets_lookup`) | **On in the M&T 3.0 settings profile** (see [Settings](#settings)), off in Default; to turn it on there, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Needs Anvil 1.28.0. The game finds a thread's own counters and pointers through a lookup that calls into `tbb.dll` for the thread id; the module answers the common case with the id read directly, and reads a country's cached modifiers without the lookup when its answer cannot change the result. Its check runs the game's code every time and compares. Matters for mods with many modifier and variable reads (MEIOU and Taxes). |
| **Province view icon leak** (`province_view_leak`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. While a province view is open, the game rebuilds its modifier list on every update only to compare it with the one shown, and each time builds one or two hidden modifier icons (core cost, hostile attrition) that it never shows and never deletes. Their windows stay in the interface for the rest of the session, and every frame walks them, so the game gets slower the longer you play, most visibly while paused. The module deletes these icons right after the game drops them, through the game's own deleting code. Nothing in the simulation reads them. See [docs/design.md](docs/design.md#province_view_leak-interface) |
| **Knowledge refresh index** (`knowledge_index`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. A country's refresh of what it knows of each other country walks every province of that country to find a shared culture group, a core, a claim and a colonial claim. The module answers these four from the country's own lists of cores and claims (each entry confirmed by the province), a culture-group index rebuilt every day, after a culture or owner change, a tag switch and a save load, and the neighbours of its own and its subjects' provinces; it also skips the rest of a pair's update when every branch of it would do nothing, and runs such pairs in a row in one place instead of stopping at each. Countries with a papal colonial grant, a nested refresh and a refresh during a province change, a save load or the game's setup go to the game. Its check runs the game's walk and pair update as well and compares the four bits, the relation rows and, every 8th time, both countries whole; in `on` every 256th refresh is checked, and a difference leaves every walk or pair update to the game |

### Saving

| Module | What it does |
| --- | --- |
| **Save compression** (`save_compress`) | **On by default since 0.18.** For compressed saves (`compress_autosave = yes` and the like): compresses each member of the save with the game's own zlib, call for call as the game does, but computes its CRC-32 eight bytes at a time instead of one; the file is byte for byte the game's. Its check runs the game's own compression as well, writes its result and compares the two members byte for byte. Lab, the 1719 save with `compress_autosave = yes`, 6 autosaves per setting in interleaved games: an autosave took 0.831 s (0.823–0.842) instead of 0.873 s (0.871–0.900); its check found 0 differences in 10 members. `save_compress_threads` (off by default; `save_compress_parallel = "on"` before 2.0) compresses large members (the gamestate) in 1 MiB chunks on several threads instead: a valid archive with the same members, which the game loads and other tools read, but with other compressed bytes than the game's (its check decodes each member again before writing it). An autosave then took 0.612 s (0.575–0.637), the gamestate 80–95 ms on 7 threads instead of about 300 ms |
| **Script variable save** (`variable_write`) | **On in both settings profiles** (see [Settings](#settings)); to turn it off, use its switch under Bellows on the **Plugins** page of Anvil Manager, which moves you to Custom. Writes the `variables={ ... }` blocks of a save (a province's or country's script variables, one `name=value` line each, in name order) by sorting small entries that point at the game's own names and formatting each value without `snprintf`, then hands the whole block to the save's memory file in one write instead of five per line. The file is the game's, byte for byte. Its check writes each block the game's way as well and compares the bytes. Matters for mods that script with variables at scale (MEIOU and Taxes: 12 million variables in a save of 1361, most of the save's time); the base game has few |
| **Skip transfer compression** (`transfer_skip`) | **On by default since 1.1.** In single player, "Continue" of a text save no longer compresses the whole file at level 9 for a multiplayer transfer nobody receives; the game loads the same file as before. Hosted multiplayer is left as it is (seen in the game on 15 November 2026: a client received that copy and started the game). Its check keeps the game's copy and checks that it is the save, that the load does not use it and that nothing is sent. Lab, interleaved runs, 5 per setting, click on "Continue" to the game ready: the 64.5 MB save of 1821 8.95 s (8.55–9.23) instead of 10.91 s (10.78–11.06), a 40 MB vanilla save of 1450 4.47 s (4.35–4.99) instead of 5.84 s (5.70–6.14). Compressed saves have no such copy and do not change |

### For testing

| Module | What it does |
| --- | --- |
| **Diagnostics** (`diagnostics`) | Off by default. The lab's tools, as settings of this module: ten profiles and probes and a "Check: ..." for each feature that has one (see [Diagnostics](#diagnostics)). With it off, none of their code runs |

### Diagnostics

The Diagnostics module (off by default) holds the lab's tools. Its settings, each off until you
choose it:

- ten profiles and probes: `zip_profile`, `token_dict_profile`, `range_profile`, `tick_profile` (time of
  each stage of the daily, monthly and yearly tick per game day), `army_search_profile` (calls,
  time and repeated answers of the AI army search), `score_probe` (how often the inputs of the AI
  search's scoring functions repeat within a game day), `monthly_probe` (time of the monthly tick's
  loops, modifier merges and random draws per context, and the modifier and estate recalculations per
  call site and day class), `province_loop_probe` (provinces walked and passed by the script loops over
  provinces, and the provinces' flag counts), `alloc_probe` (heap calls per day class, thread and size),
  `stat_probe` (file attribute queries that still reach the system, by caller);
- under Advanced, a check for each feature that had a `verify` mode in 1.x and for
  `conquer_scan` and `diplo_scan` (new in 2.2), `relation_month` (new in 2.3), `modifier_reset_once`, `province_flag_index`, `variable_read`, `knowledge_index`, `variable_write`, `ets_lookup` and `province_view_leak`, `<module>_check`
  ("Check: <name>"): the module runs the game's own code as well and counts differences.
  `mimalloc`, `open_warmup`, `verifypath_session`, `frame_pacing` and `never_throttle` have none. A check runs
  while Diagnostics and its module are on. It makes the module slower.

They are tools for the lab: their names, counters and output files may change in any release
(see [Compatibility](#compatibility)).

## AI ties and multiplayer

Bellows changes no rule, and the checks (`verify` in 1.x) found the modules' answers equal to the
game's. A game can still come out differently in single player, and not all of
it is explained yet.

The known cause is a tie: when the AI chooses between options with exactly the same score, for
example two leaders with the same pips for one army, or two countries its
diplomacy rates the same, the game breaks the tie by where the two objects lie
in memory. The `mimalloc` module (on by default) and Bellows' own memory use
change where the game's objects end up, so such a tie can go the other way
than in a game without Bellows. The choice is as valid as the game's own, just
the other of two equal options, and from then on that game takes its own
course. Two computers without Bellows lay out memory differently too, so the
same happens between them.

Ties do not explain everything. In the lab, runs of one vanilla save of 1444
sometimes became a different game with the same seed, also with no Bellows at
all. Those runs used the game's `-seed` option, which also runs the AI's daily
work on one thread; the year timings in this README ran without it, as a
player's game does. In every case we traced, one AI command landed on the other side of the
game's daily tick, so the order depends on timing. Bellows makes that happen
more often: in a planned series at speed 2, 11 of 30 runs with default settings
went the other way, against 1 of 30 without Bellows (sign test over paired
blocks, p = 0.002), each time at the same point of that save. That is one save,
one speed and one computer, and we don't know how often it happens over a whole
campaign. The series ran the defaults of 1.2. The defaults of 1.4, which have not
changed since, went through a stricter check instead: at speed 5 with `-seed`, so the
AI's daily work runs on one thread, and with a lab plugin that breaks the known ties by a
stable rule instead of the memory address. On the save of Russia of 17 March 1719, over 60
game days, every run gave the same random draws and the same commands, byte for byte: six
without Bellows, and two with Bellows 1.4.1 at its defaults and one more without, 9 November
2026. That shows the default modules change no draw of the game. It does not show that a
game without `-seed`, where timing matters, comes out the same. Both orders are normal
games.

In multiplayer the known ties are safe. The host's AI makes these choices and sends them
to every player as commands, so every game gets the same choices whoever runs Bellows.
In the lab the host ran Bellows with default settings and the other computer ran
no Bellows: 233 game days on 0.17.0 and 231 on the code of 1.3.0, at speed 3
because the other computer could not keep up at 5. With the defaults of 1.4 the
same test ran 203 game days at speed 3. In all three runs the game's usual
out-of-sync check, the one players get, which compares the random-number count
and seed, reported nothing; a single extra random draw on the host was shown to
trip it within 2 game days. The runs did not use `-hardoos`, which compares all
140 checksums of the game state, so they do not show that the whole state stayed
the same. All used one save of 1444, and none had Bellows on the other computer.
Details in [bellows#79](https://github.com/happy-dwarf-team/bellows/issues/79)
and the [design notes](docs/design.md#4-correctness-safeguards-d).

## Settings

**Modules.** Each module of the tables above is an Anvil module (`[[modules]]` in
[`plugin/plugin.toml`](plugin/plugin.toml)), and its switch is the only one. You turn it on or
off in Anvil Manager (Plugins tab, under Bellows), in the Anvil overlay, or in `anvil/anvil.toml`
by its name `bellows.<module>`:

```toml
disabled_modules = ["bellows.frame_pacing"]   # on by default, turned off
enabled_modules = ["bellows.never_throttle"]  # off by default, turned on
```

A module that is off runs no code at all. A choice applies at the next start. Every module
gives the game's own answers (`affects_gameplay = false`), so ironman and multiplayer
change nothing.

**Settings of a module.** A few modules have options, shown under the module:

| Module | Setting | Values |
| --- | --- | --- |
| `mimalloc` | `mimalloc_scope` | `menu` (default: until the main menu, then the Windows heap) or `session` (the whole session, which made the simulation about 5% slower in the lab) |
| `ram_prefetch` | `ram_prefetch_budget_mb` | 64–8192 (default 1024) |
| `frame_pacing` | `frame_pacing_interval_ms` | 0–1000 (default 100); 0 keeps the game's own interval, and so does any value up to the game's 50 ms |
| `frame_pacing` | `frame_pacing_input` | `draw` (default) or `wait`, the 0.12.0 behaviour |
| `save_compress` | `save_compress_threads` | `false` (default) or `true`: large members on several threads; a valid save whose compressed bytes differ from the game's |
| `diagnostics` | the profiles and checks | `true` or `false`, see [Diagnostics](#diagnostics) |

The defaults, labels and descriptions are in
[`plugin/settings.toml`](plugin/settings.toml). Your values go into
`anvil/data/bellows/settings.toml`, one line each, only those that differ from the
default, for example:

```toml
ram_prefetch_budget_mb = 2048
save_compress_threads = true
```

**Settings profile.** The first setting, `profile`, picks which modules and values apply.
`auto` (Automatic, the default) takes the profile made for a mod in your playset, else
`default`; Anvil Manager and the overlay show which one it chose and why. You can also pick a
profile yourself, or `custom` for your own choices. Under a profile, its modules and values apply
and your own module lists and values are kept aside; changing any option or module switches to
Custom, starting from that profile. Bellows has two profiles:

| Profile | For | Turns on, besides the modules that are on by default |
| --- | --- | --- |
| `default` | the base game and any mod without a profile of its own | `text_lexer`, `fixed_read`, `conquer_scan`, `diplo_scan`, `relation_month`, `knowledge_index`, `loc_index`, `variable_write`, `province_view_leak`, `modifier_reset_once`; `border_distance_pairs`, `modifier_merge_dense` |
| `mt3` | Meiou and Taxes 3.0 (Workshop 2630437525, version 3.x) | Default's, plus `province_flag_index`, `variable_read` and `ets_lookup` |

Each module and value a profile turns on was checked in the lab: every call compared with the game's
own code over a save load and months of play at speed 5, with no difference, and the same play was not
slower. `default` was checked on the base game, Anbennar, Ante Bellum, Europa Expanded: Renewed and
Imperium Universalis (Dev); `mt3` on Meiou and Taxes 3.0. `modifier_reset_once` was checked on the base game, Anbennar and Meiou and Taxes 3.0 only; the other mods get it through Default. A mod gets a profile of its own only when a
module or value should differ from Default for it. In normal play each module still compares a sample
of its calls with the game's own code and goes back to the game's code for good after a difference. The
modules the profiles leave off either change what the game writes, are the player's choice, or have not
been checked enough yet.

A player who changed a module or a setting before profiles existed gets Automatic as well: to
keep those choices, choose Custom.

**From 1.x.** 1.x had a setting of the same name as each module (`on`, `off`, `verify`). At the
first start of 2.0, Anvil 1.23 reads them from your `settings.toml` once: `off` turns the module
off (`disabled_modules`), and for a module that is off by default (`attr_cache`,
`never_throttle`, `checksum_defer`) `on` or `verify` turns it on (`enabled_modules`). Then it
removes them from the file and says so in `anvil/anvil.log`. `verifypath_session = "off"` turns
that module off the same way. Not carried over: `mimalloc = "on"` (choose `session` again) and
`save_compress_parallel = "on"` (removed; set `save_compress_threads = true`); `verify` is a check of the Diagnostics module now.
A profile you set to `on` in 1.x (`tick_profile = "on"` and the like) shows a warning at every start until you
remove that line or set it to `true`. A script that turned a feature off for one start with an environment
variable of 1.x (`ANVIL_BELLOWS_EXISTS_INDEX=off`) does nothing now: put the module in `disabled_modules` instead.

The Anvil panel and Anvil Manager show the labels and descriptions of these settings and Bellows' description in the player's
language: French, German, Spanish, Simplified and Traditional Chinese, Japanese, Korean or
Polish, from [`plugin/translations/`](plugin/translations/). The translations are drafts that native speakers
have not checked yet; a correction is welcome in an issue or a pull request.

`frame_pacing_interval_ms` and `frame_pacing_input` apply at once when you change
them in the Anvil panel (Ctrl+Shift+F12) while `frame_pacing` is on; 0 ms turns
its effect off until you set another value. Every other setting applies at the
next start. For one start, an environment variable
overrides it: `ANVIL_BELLOWS_<NAME>`, for example
`ANVIL_BELLOWS_RAM_PREFETCH_BUDGET_MB=2048`. Anvil logs each override. The plugin writes
its counters to `anvil/anvil.log` when the game is ready.

**From 0.7.0 or earlier:** Bellows 2.0 no longer reads
`anvil/data/bellows/config.toml` or the `EU4SB_<NAME>` variables. Choose the
settings again in Anvil Manager, or update through any 1.x release first, which
moves them to `settings.toml`. While the old file is there, `anvil/anvil.log`
says at each start that it is no longer read; delete it once the settings are
chosen.

### Compatibility

From 3.0 on, every 3.x release keeps these as they are, so a
`settings.toml` and an `anvil.toml` written for 3.0 mean the same in any later 3.x:

- the id of every module (`bellows.<module>` in `anvil.toml`);
- `mimalloc_scope`, `ram_prefetch_budget_mb`, `frame_pacing_interval_ms`,
  `frame_pacing_input` and `save_compress_threads`, with their ranges and values;
- `profile` and the ids of its profiles (`default`, `mt3`);
- the oldest Anvil Bellows needs (Anvil 1.28).

A release that renames or removes one of these, gives a value another
meaning or needs a newer Anvil is a new major version. 3.0 needs Anvil 1.28, the first that loads
more than 32 modules and has settings profiles. 2.0 made each module's switch the only one, retired
the module settings of 1.x (Anvil carries their `off` over once) and needed Anvil 1.23. A module's
default, what a profile sets and the mods a profile is for may still change in
a minor release, after the checks in [docs/release-gate.md](docs/release-gate.md);
the changelog says so. Not covered: the Diagnostics module's settings (the profiles and the
checks), which are lab tools, and the wording of the
lines and counters Bellows writes to `anvil/anvil.log`, the fields it adds to
the Benchmark report and the modules' `.tsv` files, which may change in any
release.

## Troubleshooting

- **Was Bellows loaded?** `anvil/anvil.log` has one line per start with every
  module and its mode, e.g. `modules: mimalloc=startup, open_warmup=on, …`. A
  module shown as `FAILED` turned itself off (the line above it says why) and
  the game went on without it. `listing_lookup` shows `off` while Path check
  cache (`verifypath_listing`) is off, and the line ends with
  `verifypath_session`. When Anvil skips the whole plugin (another game
  build, an unapproved Workshop version), the log and the overlay (Ctrl+Shift+F12) say
  so, and the game starts as without Bellows.
- **Turn one module off** to see whether it causes a problem: in Anvil Manager or the
  overlay under Bellows, or with `disabled_modules = ["bellows.range_witness"]` in
  `anvil/anvil.toml`; it applies at the next start.
- **Not faster?** `open_warmup` and `ram_prefetch` learn what a mod set needs
  during one start and pay off from the next; each mod set has its own profile
  in `anvil/data/bellows/profiles/`. Deleting that folder makes Bellows learn
  again. The Benchmark tab (see [Measure your own](#measure-your-own)) gives a
  fair number.
- **A module counted `mismatches` above 0** in `anvil/anvil.log` or in its
  `.tsv` file in `anvil/data/bellows/`: one of its answers differed from the
  game's. The modules that compare a sample in `"on"` mode then go back to the
  game's code for the rest of the session (the log says so). Please report it
  with the log and the `.tsv` file; it is the report the comparisons exist for.
- **Reporting a problem:** a
  [bug report](https://github.com/happy-dwarf-team/bellows/issues/new?template=bug_report.yml)
  with `anvil/anvil.log` of that start, `anvil/data/bellows/settings.toml`, the
  mods of the playset, and whether it happens with Bellows removed. To ask
  first, post in `#help-and-bugs` on the team's
  [Discord server](https://discord.happydwarf.dev/) with the Bellows tag; what
  the team confirms there is tracked in an issue.

## For mod authors

- Nothing to do: Bellows reads your mod as the game does and gives the game's
  own answers. `setup.log`, `error.log` and `system.log` are the same with and
  without it (the lab compares them on every start-up series), so a script
  error your mod has shows up as it would without Bellows.
- **Files must not change while the game starts.** `verifypath_listing` and
  `exists_index` answer path checks from directory listings read once during
  start-up, and `attr_cache` (off by default) remembers "not found". A file
  that a tool writes into the game or mod folders while the game is loading
  may be missed, and one it deletes may still be found, until the next start.
  Edit your files between starts, or turn those modules off while you develop.
- **After the main menu is up** the start-up modules stop, with one exception:
  with `verifypath_session` (on by default since 1.2), a file added or deleted in
  the game or mod folders counts after at most 30 s. Turn it off while you develop
  if you need new files to count at once. Mods in the game's user folder
  (Documents) are not affected.
- Learned profiles are per mod set (the enabled mods in `dlc_load.json` and
  the game build), not per mod version. After an update of your mod the
  profile adds the new files on the next start and drops the ones that are
  gone, so the first start after an update may gain a little less.
- Large scripted effects and triggers with `$parameter$` and `[[parameter]]`
  blocks are where `metascript_subst` and `metascript_blocks` save the most
  (about 10 s of Anbennar's start-up); the text they produce is the game's.

## Install / uninstall

[Install Anvil](https://anvil.happydwarf.dev/docs/install/) 1.28 or newer first. It
includes the `anvil-game` plugin Bellows needs. Then
[install the plugin](https://anvil.happydwarf.dev/docs/install-plugins/) one of
these ways:

- click **Install** next to Bellows on the **Catalog** tab of Anvil Manager. To
  uninstall, click **Remove** on the **Plugins** tab.
- subscribe to the
  [Steam Workshop mod](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170)
  and approve it. To uninstall, unsubscribe.
- extract `bellows-windows-x64.zip` from the
  [latest release](https://github.com/happy-dwarf-team/bellows/releases/latest)
  into `<EU4>/anvil/plugins/`. `SHA256SUMS.txt` next to the archive holds its
  checksum. To uninstall, delete the `bellows` folder.

If something does not work, see
[Troubleshooting](https://anvil.happydwarf.dev/docs/troubleshooting/).

### Updating from EU4 Startup Boost

Delete `<EU4>/anvil/plugins/eu4-startup-boost/` and `anvil/data/eu4-startup-boost/`,
and extract Bellows as above. Anvil does not load the old plugin (plugin API 1).
Bellows 2.0 does not move the old folder's settings and learned profiles any
more (1.x did): it learns the profiles again at the first start of each mod set.
The exported `EU4SB_*` counters keep their names.

## Building

Visual Studio 2022 (or Build Tools) with the C++ workload, CMake ≥ 3.28, Git
(fetches mimalloc 3.5.3, toml++ 3.4.0 and the Anvil SDK).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --component plugin --prefix dist
```

The plugin folder as Anvil loads it is `build/plugin/bellows/`. The Anvil SDK
(the `AnvilPlugin` CMake package, its headers and `anvil.exe`) is the SDK
archive of the Anvil release `SB_ANVIL_VERSION` in `CMakeLists.txt` (1.28.0),
downloaded by the first configure and checked against its SHA-256. Use an
unpacked SDK archive, or one installed from a local Anvil checkout, with
`-DAnvilPlugin_DIR=<sdk>/cmake`. After changing
`plugin/symbols.toml`, see [CONTRIBUTING.md](CONTRIBUTING.md#game-addresses).

Contributions, the commit convention and the release process: see
[CONTRIBUTING.md](CONTRIBUTING.md).

## Steam Workshop

Bellows is also a Steam Workshop mod. Anvil 1.3 and newer loads plugins from
enabled mods after the player approves each version. The mod is the `workshop/`
folder, and a published release publishes it. How that works, and how to set it
up: [docs/workshop.md](docs/workshop.md).

## License

MIT, see [LICENSE](LICENSE). Bundles mimalloc (MIT, Microsoft) and zlib (zlib License, Jean-loup Gailly and Mark Adler). Bellows is an
unofficial community project, not affiliated with or endorsed by Paradox Interactive.
