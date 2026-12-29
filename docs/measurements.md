# Bellows measurements

The lab's record behind the numbers in the [README](../README.md#measured) and on the
[plugin's page](https://anvil.happydwarf.dev/plugins/bellows/#tested-and-measured): each series
with its conditions, every run, the result, and what was left out or not measured. How each module
works and checks itself is in [design.md](design.md).

## How the series ran

Unless a section says otherwise:

- One lab computer, the original `eu4.exe` 1.37.5 (Steam).
- Interleaved runs, one game start per run, in the order the section gives.
- Start-up: a warm start (not the first after a reboot), from the process start to
  `Running application` in `system.log`. The Benchmark tab of Anvil Manager stops at
  `anvil-game.ready`, about 1.5 s later.
- A year at speed 5: Tongs drives the game. A run in which an event held the game paused is thrown
  out.
- Results are medians; "p" is an exact permutation test of the medians. With five runs per side,
  p = 0.048 is the lowest possible.
- Compare seconds only within one series: the processor setups differ between series.

## Summary

| Series | Date | Result (medians) |
| --- | --- | --- |
| [Start-up with 10 mods](#start-up-with-10-mods) | 3 Nov 2026 | 40.80 s → **12.76 s** (Bellows 0.19.0) |
| [Start-up of Anbennar](#a-big-mod-set-anbennar) | Oct 2026 | 85.32 s → **22.42 s** (Bellows 0.14.0) |
| [A year at speed 5](#a-year-at-speed-5) | 7 Nov 2026 | 1720: 27.27 s → **16.86 s**; from March 1821: 34.05 s → **21.09 s** |
| [A year of Anbennar at speed 5](#a-year-of-anbennar-at-speed-5) | 7 Nov 2026 | `frame_pacing` off 55.42 s, on **48.42 s** |
| [Minimized at speed 5](#minimized-at-speed-5) | 9 Nov 2026 | `never_throttle`: 1720 82.94 s → **34.37 s**; Anbennar 107.11 s → **65.26 s** |
| [The checksum after the databases](#the-checksum-after-the-databases) | 9 Nov 2026 | `checksum_defer`: Anbennar −1.11 s and −1.01 s; base game within the spread |
| [PhysFS lookups from listings](#physfs-lookups-from-listings) | 10 Nov 2026 | `listing_lookup`: Anbennar −3.23 s; base game within the spread |
| [Bellows 3.0 against 2.2.0](#bellows-30-against-220) | 29 Dec 2026 | Days a second at speed 5: Russia 1719 3.63 → **5.13**; base game 1795 10.98 → **16.41**; Meiou and Taxes 1570 2.01 → **4.65** |
| [Loading a save](#loading-a-save) | 4 Nov 2026 | "Continue" of the 1821 save 8.55 s → **6.27 s** |
| [Bellows 1.6.0 against the game without it](#bellows-160-against-the-game-without-it) | 10 Nov 2026 | Base-game start 24.58 s → **11.69 s**; 1720 35.12 s → **21.29 s** |
| [Module by module](#module-by-module) | Oct–Nov 2026 | One module off and on |
| [Comparisons with the game's own code](#comparisons-with-the-games-own-code) | Oct–Nov 2026 | 0 differences in every check listed |

## Start-up with 10 mods

| Condition | Value |
| --- | --- |
| Date | 3 November 2026 |
| Mods | 10 UI, graphics and music mods |
| Anvil, Bellows | Anvil 1.8.0 and Bellows 0.19.0 from the release files (checksums and build attestations checked) |
| Settings | Default; start-up profiles learned on an earlier start |
| Runs | 5 starts per setup, the order turned every round |

| Setup | Starts | Median |
| --- | --- | ---: |
| Anvil without plugins | 40.99 / 39.73 / 40.81 / 47.69 s | 40.90 s |
| Anvil + anvil-game | 41.36 / 40.63 / 40.48 / 40.80 / 46.91 s | 40.80 s |
| Anvil + anvil-game + Bellows 0.19.0 | 12.76 / 12.49 / 12.47 / 13.31 / 12.81 s | **12.76 s** |

About 28 s less: a start a little over three times as fast. anvil-game alone made no difference.

- **Checks:** the game's `setup.log`, `error.log` and `system.log` were the same in every round,
  apart from times and counts. The modules' sample checks (about 45,700 comparisons per start)
  found 0 differences. No module was `FAILED`.
- **Left out:** one start without plugins (55.05 s) that ran while a build used the processor.
  **Kept:** the slower fifth round without Bellows (46.91 s and 47.69 s); the reason was not
  found.
- **Not measured:** the starts did not wait for an idle processor. The first start with the
  profile shipped in the release was not timed cleanly.

## A big mod set: Anbennar

| Condition | Value |
| --- | --- |
| Date | October 2026 (Workshop items as of 26 October 2026) |
| Mods | Anbennar, Proper 2K UI Enhanced, P2KE Patch - Anbennar |
| Anvil, Bellows | Anvil 1.5.2 and Bellows 0.14.0 from the release files |
| Settings | Default; learned start-up profiles |
| Runs | 5 starts per setup, each in a separate game profile, no other game running |

| Setup | Starts | Median |
| --- | --- | ---: |
| Without Anvil | 85.32 / 87.19 / 84.64 / 85.29 / 86.01 s | 85.32 s |
| Anvil + anvil-game + Bellows 0.14.0 | 22.42 / 21.81 / 21.83 / 22.47 / 23.01 s | **22.42 s** |

- About 10 s of the gain comes from `metascript_blocks`, which matters for Anbennar's large
  scripted effects and not for the 10-mod set.
- **Checks:** the game's logs were the same in all five pairs.
- **Not measured:** the first start after a reboot.

## A year at speed 5

| Condition | Value |
| --- | --- |
| Date | 7 November 2026 |
| Saves | The year 1720: the save of Russia of 17 March 1719, warmed up to 1 January 1720. The year from 1 March 1821: an autosave of a late game, observer mode |
| Processors | The main thread on one processor, 8 workers in both pools |
| Plugins | Anvil 1.13.0, anvil-game and Tongs (which drives the run) in every setup |
| Bellows | 1.3.0 from the release files: with its own defaults, and with `port_table`, `province_modifier_view`, `army_search_memo` and `pops_pacing` also on (the defaults of 1.4) |
| Runs | One game per run, each after a check that the processor was idle |

| Setup | Year 1720, sorted | Median | Year from March 1821, sorted | Median |
| --- | --- | ---: | --- | ---: |
| Without Bellows | 24.95 / 25.55 / 27.10 / 27.44 / 27.98 / 30.86 s | 27.27 s | 33.79 / 34.05 / 36.81 s | 34.05 s |
| Bellows, the defaults of 1.3 | 18.41 / 18.68 / 19.21 / 19.60 / 19.77 / 20.27 s | 19.41 s | 22.21 / 24.83 / 25.04 / 25.30 s | 24.94 s |
| Bellows, the defaults of 1.4 | 16.16 / 16.57 / 16.77 / 16.94 / 17.04 / 17.35 s | **16.86 s** | 19.06 / 20.57 / 21.60 / 22.19 s | **21.09 s** |

More than a third less in both years.

- The four modules together took 13.1% off 1720 against the defaults of 1.3 (p = 0.013) and
  15.4% off 1821 (p = 0.057 with four games each; the ranges do not overlap). The number says
  nothing about each module alone.
- **Checks:** all modules reported 0 differences from the game's own answers.
- **Left out:** two games of 1720 in which an event held the game paused. The series reached its
  time limit with 3 or 4 games of 1821 per setup.
- **Weaker row:** in 1720, five of the six games without Bellows ran after the other setups' first
  round, so that row is weaker than the comparison of the two Bellows rows.

## A year of Anbennar at speed 5

| Condition | Value |
| --- | --- |
| Date | 7 November 2026 |
| Mods, save | The Anbennar mod set above; a save of Verne of 11 November 1444, warmed up to 1 January 1445, then the year 1445 |
| Processors | The game on processors 1–7, its main thread on one of them, 6 workers in each pool |
| Plugins | Anvil 1.13.0, anvil-game, Tongs 0.26.1 |
| Bellows | A build with the defaults proposed for 1.4 plus `tick_profile`, the same in both setups except `frame_pacing` |
| Runs | Order on, off, off, on, on, off, off, on, each after an idle check |

| Setup | Year 1445 | Median |
| --- | --- | ---: |
| `frame_pacing = "off"` | 54.15 / 53.42 / 57.90 / 56.69 s | 55.42 s |
| `frame_pacing` on (default) | 46.52 / 46.98 / 49.87 / 54.60 s | **48.42 s** |

About 7 s (13%) less, close to the gain on the base game. The direction is clear, the size is
not: the ranges overlap by one run (54.60 s with against 53.42 s without), p = 0.09.

- In `tick_profile`, frames drawn inside the daily tick took 7.9 s of the year without
  `frame_pacing` and 1.8 s with it (medians).
- No run was paused during the year. In one run `tick_profile` missed 11 of 364 days; the year's
  time is complete.
- **Not measured:** the game without Bellows; other graphics cards and resolutions. What a frame
  costs decides how much `frame_pacing` saves.

## Minimized at speed 5

| Condition | Value |
| --- | --- |
| Date | 9 November 2026 |
| Saves | Russia, the year 1720; the Anbennar mod set, the year 1445 |
| Processors | A copy of the game folder on processors 1–7, the main thread on one, 6 workers in each pool |
| Plugins | Anvil 1.13.0, anvil-game, Tongs 0.26.1 |
| Bellows | A build with the 1.4 defaults apart from `never_throttle` |
| Runs | 5 games per setup and save; the visible games in a separate series |

| Save | Window | `never_throttle` off | `never_throttle` on |
| --- | --- | --- | --- |
| Russia, 1720 | minimized | 81.35–83.86 s, median 82.94 s | 30.23–35.79 s, median **34.37 s** |
| | visible | 20.52–50.39 s, median 23.68 s | 21.70–33.82 s, median 24.13 s |
| Anbennar, 1445 | minimized | 105.69–110.08 s, median 107.11 s | 61.78–66.47 s, median **65.26 s** |
| | visible | 42.69–48.39 s, median 46.03 s | 42.54–52.06 s, median 44.67 s |

| Measure | Base game | Anbennar |
| --- | --- | --- |
| Minimized year | 59% less, p = 0.048 | 39% less, p = 0.048 |
| Processor use while minimized | 1.15 cores instead of 0.49 | 1.16 cores instead of 0.73 |
| Paused and minimized for 30 s after the year | 0.077 against 0.074 cores | 0.034 against 0.035 cores |
| Visible year | +1.9%, p = 1.0 | −3.0%, p = 0.71 |

- A minimized game used about the same processor time in less wall time. The flag was cleared in
  every game.
- A visible window does not wait, so the module changes nothing there. Other work on the computer
  slowed two visible base-game years (50.39 s off, 33.82 s on); the medians do not move with them.
- **Not measured:** a window covered but not minimized, full screen with alt-tab, laptops on
  battery, multiplayer.

## The checksum after the databases

| Condition | Value |
| --- | --- |
| Date | 9 November 2026 |
| Setup | Warm starts from a copy of the game folder on processors 1–7; Anvil 1.13.0 and anvil-game; Bellows defaults otherwise, with profiles learned on a warm-up start |
| Arms | `checksum_defer` off (`"verify"`, which hooks the same functions and only logs times) and `"on"` |
| Runs | 5 starts per setting in the order off on on off off on on off off on, after one warm-up start |

| Mod set | Bellows build | Off | `"on"` | Difference |
| --- | --- | --- | --- | ---: |
| Anbennar | 1.4.1 + the module | 21.89–22.53 s, median 22.09 s | 20.69–21.05 s, median **20.98 s** | −1.11 s |
| | 1.5 + `never_throttle = "on"` + the module | 22.08–26.10 s, median 22.56 s | 21.22–23.41 s, median **21.55 s** | −1.01 s |
| Base game | 1.4.1 + the module | 11.54–11.80 s, median 11.58 s | 11.29–11.62 s, median 11.47 s | −0.12 s |
| | 1.5 + `never_throttle = "on"` + the module | 11.69–12.82 s, median 11.72 s | 11.29–11.68 s, median 11.44 s | −0.28 s |

- **Anbennar:** the databases load 2.3–2.5 s sooner; the events and the rest of the start take
  1.2–1.3 s longer, since the checksum now runs alongside them. The ranges do not overlap in the
  first series. In the second, two slow starts (26.10 s off, 23.41 s on) make them overlap
  (p = 0.24).
- **Base game:** the checksum takes about 2 s and the databases barely wait for it. In the second
  series 0.27 s of the 0.28 s comes before the checksum starts, so it is not the module.
- With `"on"` the checksum was done before the main menu was ready in every start (1.0–1.4 s
  before on the base game, 3.0–3.3 s on Anbennar). The menu took it in its next poll, about 2 s
  after `Running application`, as without the module.
- **Checks:** the game's three logs had the same lines in every start of a mod set. Every capture
  of the main menu showed the same version code, `(1824)` on Anbennar and `(491d)` on the base
  game, never `Calculating Version...`. Multiplayer compares that code, and ironman and
  achievements use it.
- **Not measured:** the first start after a reboot or on a slow disk (the margin before the menu
  is smallest on the base game), other mod sets, multiplayer with the module on.

### Again at 3.0's defaults (5 December 2026)

| Condition | Value |
| --- | --- |
| Setup | Warm starts to the main menu from a copy of the game folder on processors 1–7, a private game profile per mod set; Anvil 1.28.0; Bellows main `1ca21d9` with the modules of each set's profile (Default, or M&T 3.0) |
| Arms | `"verify"` (the same hooks, times only) and `"on"`, interleaved D P P D D P P D after one warm-up start |
| Metrics | The database load (from the task's start to the end of the databases, the module's own log), and the time to the game being ready in the main menu |
| Verdict | 90 % bootstrap interval of the difference of medians, 2 % tolerance, starts of each arm interleaved |

| Mod set | Starts per arm | Databases, verify → on | Ready, verify → on | Verdict |
| --- | ---: | --- | --- | --- |
| Base game | 4 | 3.24 → 3.01 s | 13.07 → 12.84 s | both faster |
| Anbennar | 8 | 5.52 → 4.88 s | 20.03 → 19.83 s | both faster |
| Ante Bellum | 8 | 3.31 → 2.93 s | 13.10 → 13.03 s | databases faster, ready not slower |
| Meiou and Taxes 3.0 | 4 | 6.35 → 6.34 s | 24.25 → 24.26 s | both not slower, no gain |

- The checksum was done 2.0–2.5 s before the menu was ready on the base game, 2.1–2.3 s on Ante
  Bellum, 4.9–5.2 s on Anbennar and 10.5–10.9 s on Meiou and Taxes, in every `"on"` start. No
  `TIMEOUT`.
- Every capture of the main menu showed the same version code in both arms: `(491d)` on the base
  game, `(1824)` on Anbennar, `(cfda)` on Meiou and Taxes 3.0, and one code on Ante Bellum.
- On Meiou and Taxes the task waits the whole database load and the load does not get shorter:
  today's other loading modules have already taken the contention there.
- Hence `checksum_defer` is on in the Default and M&T 3.0 profiles. Not measured: a cold start, a
  slow disk, Europa Expanded: Renewed and Imperium Universalis, multiplayer.

## PhysFS lookups from listings

`listing_lookup` off and `"on"`, in the same conditions as the checksum series, 10 November 2026:

| Mod set | Off | `"on"` | Difference |
| --- | --- | --- | ---: |
| Anbennar | 21.94–22.37 s, median 22.08 s | 18.71–19.53 s, median **18.86 s** | −3.23 s |
| Base game | 11.35–11.99 s, median 11.65 s | 11.32–11.62 s, median 11.58 s | −0.07 s |

- **Anbennar:** the ranges do not overlap (p = 0.048). The start before the application is created
  is 1.1 s shorter and the databases 1.6 s; the events take as long as before. Each start with
  `"on"` answered about 71,000 of the file system's second looks at a mod folder and skipped about
  28,000 opens of files that are not there.
- **Base game** without mods: nothing reaches the module; the medians differ within the spread
  (p = 0.24).
- **Checks:** the game's three logs had the same lines in every start of a mod set, and the main
  menu showed the same version code. One start per mod set with `"verify"` compared about 100,000
  answers on Anbennar and 5,500 on the base game: 0 differences.
- **Not measured:** the first start after a reboot, other mod sets, the GOG build in the game (its
  addresses are checked against both GOG builds), `listing_lookup` with `checksum_defer = "on"`.

## Loading a save

| Condition | Value |
| --- | --- |
| Date | 4 November 2026 |
| Measured | "Continue" on the main menu until the game is ready |
| Plugins | Anvil 1.9.0, a build of Bellows from before 1.2, default settings apart from those shown |
| Runs | Each run a new start of the game |

| Save | Setup | Runs | Median (range) |
| --- | --- | ---: | --- |
| 1821, text, 64.5 MB, 10 mods | Bellows 1.1 defaults | 5 | 8.55 s (8.32–8.88) |
| | + `verifypath_session` | 5 | 6.79 s (6.72–7.09) |
| | + `history_add` as well | 5 | **6.27 s** (6.13–6.92) |
| 1450, text, 40 MB, base game | Bellows 1.1 defaults | 3 | 4.43 s (4.28–4.86) |
| | + both | 3 | **4.22 s** (4.15–4.40) |

- **Checks:** the game's `setup.log`, `error.log`, `system.log` and `game.log` were the same apart
  from times and counts, and so were the game's random count and its values for three countries,
  the player and three provinces read after the load.
- **Not measured:** a compressed save, a first load after a reboot, multiplayer, the GOG build.

## Bellows 1.6.0 against the game without it

| Condition | Value |
| --- | --- |
| Date | 10 November 2026 |
| Setups | Bellows 1.6.0 from the release files, no setting changed, against Anvil 1.18.0 and anvil-game alone; Tongs 0.30.0 in both setups for the years |
| Processors | As the game runs on its own on this computer: processors 1–7, the main thread on processor 4 (placed there by the game), 6 workers in each pool as the game chose them |
| Game | A copy of the game folder with a separate game profile per series; without the game's `-seed` option |
| Runs | 5 games per setup in the order without, with, with, without, without, with, with, without, without, with, each after an idle check |

These seconds are not comparable with [A year at speed 5](#a-year-at-speed-5), which ran the main
thread alone on one processor with 8 workers in both pools.

| Series | Without Bellows | With Bellows | Difference |
| --- | --- | --- | ---: |
| The year 1720 at speed 5 (Russia, warmed up to 1 January 1720, window on top) | 35.12 s (33.91–38.61) | **21.29 s** (20.50–21.86) | **39% less** |
| Warm start of the base game, no mods | 24.58 s (24.33–24.86) | **11.69 s** (11.38–11.92) | **52% less** |
| The year 1445 of Anbennar at speed 5 (save of Verne of 11 November 1444, observer mode) | 50.00 s (48.16–53.38) | 45.69 s (41.38–51.26), 4 games | 8.6% less, ranges overlap |

Medians, with the fastest and slowest game in brackets.

- **Base game:** the ranges are apart in the year and in the start (p = 0.048 each). Every year
  ran 365 days at speed 5 without a pause, the game's logs were the same apart from times and
  counts in all 10 starts, and the modules reported 0 differences.
- **Anbennar:** the gain is small and uncertain (p = 0.095). Two games with Bellows did not reach
  the year and are not counted: in one the lab's driver found the lobby's save list empty; the
  other started with the wrong game profile (the lab's mistake).
- **Not measured:** cold starts, the GOG build, multiplayer.

## Bellows 3.0 against 2.2.0

How much faster the game runs at speed 5 with 3.0's profile than with 2.2.0 as it shipped, with every
module on from the start and no `-seed`: the check a release passes
([CONTRIBUTING.md](../CONTRIBUTING.md)).

| | |
| --- | --- |
| Bellows | 2.2.0: the release `bellows.dll`, its modules' own defaults. 3.0: `main` `2294fff` (after #414), its Default profile; Meiou and Taxes 3.0 with `mt3`, without `province_modifier_heap`, which turns itself off there. `tick_profile` on in both arms; Anvil 1.28.0 |
| Run | An observer game (the AI plays every country) at speed 5, autosave every month |
| Machine | One lab computer (i9-13900KF), process on processors 1–7, main thread on processor 4, 6 + 6 workers |
| Order | Interleaved 2.2 3.0 3.0 2.2 2.2 3.0 3.0 2.2, four runs each, all valid, 29 December 2026 |
| Measured | "Days a second": the whole stretch on the wall clock, with its frames and autosaves. "Work": the daily tick's time without the frames drawn inside it, after the first five days. 90 % intervals of the change of the median, 2 % tolerance |

| Save | Days a second: 2.2.0 | 3.0 | Change (median; interval) | Work: change (median; interval) |
| --- | ---: | ---: | --- | --- |
| Russia, 17 March 1719, 365 days | 3.63 | **5.13** | +41 % (+28 to +50 %) | −29.0 % (−33.7 to −18.2 %) |
| Base game, 1 January 1795, 181 days | 10.98 | **16.41** | +49 % (+46 to +52 %) | −24.9 % (−25.8 to −23.5 %) |
| Meiou and Taxes 3.0, 1 January 1570, 62 days | 2.01 | **4.65** | +132 % (+127 to +135 %) | −42.8 % (−44.4 to −40.1 %) |

- **Every save is faster with 3.0**, in both numbers.
- **The save matters.** On the Russia save one country takes about three quarters of the AI's time, which suits
  3.0's modules. Days a second also count the autosaves, a large part of the time on Meiou and Taxes: with fewer
  autosaves the gain there is smaller.
- **The runs are different games.** Without a seed no two runs play the same days, so the intervals are wide on
  Russia.
- **The same build against the game's own answers:** the two profiles with every check on, eight games on these three
  saves, Anbennar 1700 and Ante Bellum 1710: 0 differences. `transfer_read` and `province_view_leak` had nothing to do
  there.
- **Not measured:** the speed on Anbennar and Ante Bellum with this build, multiplayer, a player country, other machines.

### An earlier build on eleven saves

The same comparison on 5 December 2026 with an unfinished 3.0 (`d107c6b`, after #356), on more saves. Only "work" was
measured, with a fixed `-seed`, which runs the AI on one thread. 60 game days from each save (30 on Meiou and
Taxes), four runs each, interleaved.

| Save | 2.2.0 | 3.0 | Change (median; interval) |
| --- | ---: | ---: | --- |
| Base game 1470 | 3,628 ms | **3,143 ms** | −13.4 % (−14.6 to −10.6 %) |
| Base game 1545 | 3,998 ms | **3,573 ms** | −10.6 % (−14.8 to −8.6 %) |
| Base game 1620 | 3,697 ms | **3,252 ms** | −12.0 % (−14.0 to −8.6 %) |
| Base game 1695 | 4,450 ms | **4,097 ms** | −7.9 % (−9.4 to −5.4 %) |
| Base game 1745 | 6,999 ms | **6,706 ms** | −4.2 % (−6.8 to −2.5 %) |
| Base game 1795 | 7,008 ms | **6,601 ms** | −5.8 % (−6.6 to −2.8 %) |
| Ante Bellum 1444 | 5,159 ms | **4,386 ms** | −15.0 % (−16.7 to −12.6 %) |
| Ante Bellum 1597 | 4,336 ms | **3,823 ms** | −11.8 % (−13.8 to −10.3 %) |
| Anbennar 1444 | 8,568 ms | **7,115 ms** | −17.0 % (−17.7 to −14.9 %) |
| Anbennar 1623 | 7,861 ms | **6,937 ms** | −11.7 % (−12.8 to −9.8 %) |
| Meiou and Taxes 3.0, 1512 (30 days, `mt3`) | 7,065 ms | **3,346 ms** | −52.6 % (−53.4 to −51.1 %) |

The random-draw count was equal in every run of nine saves. Ante Bellum 1444 and Anbennar 1623 had two or three
counts, already within the 2.2.0 runs.

## Module by module

One module off and on, the rest of the settings the same in both arms. Medians unless marked;
runs are off / on.

| Module | Timed | Conditions | Off | On | Runs | Date | Method |
| --- | --- | --- | ---: | ---: | --- | --- | --- |
| `range_witness` | Year 1720 at speed 5 | Russia 1719, 8 workers per pool, only this module on, ABBA; one off run thrown out (event pause) | 27.29 / 27.58 / 27.91 s, mean 27.6 s | 20.68 / 20.48 / 21.02 / 20.05 s, mean **20.6 s** (−25.5%) | 3 / 4 | 18 Oct 2026 | [design](design.md#range_witness-simulation) |
| `frame_pacing` | Year 1720 at speed 5 | Russia 1719, 8 workers per pool, Bellows defaults plus this module, `frame_pacing_input = "draw"`; off arm from two series | 23.4 s (21.1–33.9) | **20.8 s** (19.1–21.4), p = 0.09 | 6 / 4 | 26–28 Oct 2026 | [design](design.md#frame_pacing-simulation) |
| `frame_pacing` | Key press at speed 5 until handled, through Tongs `pause` | As above, sessions ACCA | 51.5 ms (p90 92 ms) | **21 ms** (p90 82 ms) | 120 presses each | 28 Oct 2026 | [design](design.md#frame_pacing-simulation) |
| `frame_pacing` | A real key press (Space through `SendInput`) until handled | Bellows 0.13.0 release build, sessions ABBA | 56.8 ms (p90 114 ms) | **21.6 ms** (p90 66 ms) | 53 presses each | 28 Oct 2026 | [design](design.md#frame_pacing-simulation) |
| `frame_pacing` | Frames a second at speed 5, no input | Russia 1719 / an 1821 save, 30 s windows | 22.5 / 22.7 | 16.4 / 15.8 | — | 28 Oct 2026 | [design](design.md#frame_pacing-simulation) |
| `modifier_merge` | Year 1720 at speed 5 | Russia 1719, 8 workers per pool, Anvil 1.5.2, defaults against defaults plus the module, ABBA ×3 | 20.64 s (19.75–21.61) | **19.45 s** (18.90–20.59), p = 0.02 | 6 / 5 | 1 Nov 2026 | [design](design.md#modifier_merge-simulation) |
| `modifier_merge` | Year from 1 March 1821 | As above, observer mode; late-game years vary by about ±3 s, so not conclusive | 30.17 s (24.49–32.37) | 26.25 s (23.15–31.51), p = 0.40 | 6 / 6 | 1 Nov 2026 | [design](design.md#modifier_merge-simulation) |
| `loc_index` | Warm start to the main menu | Europa Expanded: Renewed | 62.40 s (59.78–63.78) | **40.90 s** (40.78–44.02) | 4 / 4 | 26 Nov 2026 | [design](design.md#loc_index-start-up) |
| `variable_read` | 2 January 1360 / 1 February 1360 / 2 January 1361 / the year | Meiou and Taxes, observer session from 1 January 1360 at speed 5, 6 + 6 workers, main thread on CPU 4, `-seed=12345` with a tie-break plugin | 12.74 / 4.64 / 13.43 / 93.1 s | **8.29 / 4.16 / 8.52** / 91.3 s; the year's ranges overlap | 3 / 3 | 30 Nov 2026 | [design](design.md#variable_read-simulation-prototype) |
| `is_number` | 1 January 1512 to 3 February 1513 (397 days) at speed 5 | Meiou and Taxes 3.0 save of 1512, 6 + 6 workers, main thread on CPU 4, the `mt3` profile's other modules in both arms, interleaved B N N B B N N B; the lab's series rule (n ≥ 4, an interval, 2 % tolerance): faster. The 2 January 1513 tick: 3.09 / 3.13 s, inconclusive | 55.95 s (55.28–60.14), 7.10 days/s | **54.77 s** (54.21–55.90), 7.25 days/s | 4 / 4 | 3 Dec 2026 | [design](design.md#is_number-simulation-prototype) |
| `timed_modifier_skip` | 1 January 1512 to 3 February 1513 (397 days) at speed 5, normal days' tick time / days/s | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile's other modules in both arms, `tick_profile` on, interleaved B X X B B X X B; the lab's series rule (n ≥ 4, an interval, 2 % tolerance): faster (at most −1.29 %) / not slower (at most +1.47 %). Check mode before the series: 2.02 M skips compared, 0 differences | 14.58 s (14.40–15.54), 7.22 days/s | **14.07 s** (13.89–14.29), 7.35 days/s | 4 / 4 | 3 Dec 2026 | [design](design.md#timed_modifier_skip-simulation-prototype) |
| `timed_modifier_skip` | 17 March 1719 to 17 March 1720 at speed 5, normal days' tick time | Russia 1719, Default's modules against Default's plus the module, interleaved, n = 8 per arm: inconclusive (−3.18..+16.85 %); the runs play out differently after a few months (2.76–3.89 days/s within one arm), so Default leaves it out | 88.54 s | 94.6 s | 8 / 8 | 3 Dec 2026 | [design](design.md#timed_modifier_skip-simulation-prototype) |
| `is_number` | 17 March 1719 to 17 March 1720 at speed 5 | Russia 1719, Default's modules against Default's plus `is_number`, `variable_read` and `ets_lookup`, interleaved; inconclusive (−13.6..+18.7 %), runs from 3.45 to 4.71 days/s | 4.05 days/s | 3.83 days/s | 4 / 4 | 3 Dec 2026 | [design](design.md#is_number-simulation-prototype) |
| `govname_select` | 1 January 1512 to 3 February 1513 (397 days) at speed 5 | Meiou and Taxes 3.0 save of 1512, process on processors 1–7, the `mt3` profile's other modules in both arms, the on arm also with `trigger_switch_cache`, interleaved B X X B B X X B B X X B; the lab's series rule: faster (≤ −1.90 %). The 2nd of each month, where the walk runs: 3.471 → **3.201 s** (≤ −4.98 %). Checks on the same save: 23,853 walks, 0 differences | 7.405 days/s | **7.633 days/s** | 6 / 6 | 4 Dec 2026 | [design](design.md#govname_select-simulation-prototype) |
| `timed_modifier_skip` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the province daily segment from `0x75B414` / the whole tick's work | Base game, 1795 save, Default's modules against Default's plus the module; the lab's series rule (n ≥ 4, interleaved, an interval): faster (at most −2.88 %) / not slower (at most +0.66 %) | 107.5 ms / 6,749 ms | **103.4 ms** / 6,752 ms | 14 / 14 | 5 Dec 2026 | [design](design.md#timed_modifier_skip-simulation-prototype) |
| `timed_modifier_skip` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the province daily segment from `0x75B414` / the whole tick's work | Anbennar, 1623 save, as above: faster (at most −11.94 %) / inconclusive (−2.37..+2.03 %) | 200.1 ms | **174.0 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#timed_modifier_skip-simulation-prototype) |
| `trade_power_skip` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the province daily segment from `0x75B414` / the whole tick's work | Base game, 1795 save, as above: faster (at most −1.17 %) / not slower (at most +1.85 %) | 107.9 ms / 6,757 ms | **104.2 ms** / 6,782 ms | 8 / 8 | 5 Dec 2026 | [design](design.md#trade_power_skip-simulation-prototype) |
| `trade_power_skip` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the province daily segment from `0x75B414` / the whole tick's work | Ante Bellum, 1597 save, as above: faster (at most −2.95 %) / not slower (at most +0.70 %) | 103.6 ms / 4,100 ms | **97.19 ms** / 4,011 ms | 8 / 8 | 5 Dec 2026 | [design](design.md#trade_power_skip-simulation-prototype) |
| `trade_power_skip` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the province daily segment from `0x75B414` / the whole tick's work | Anbennar, 1623 save, as above: faster (at most −2.63 %) / inconclusive (−2.32..+2.40 %) | 200.1 ms | **187.9 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#trade_power_skip-simulation-prototype) |
| `ets_lookup` | As above, the whole tick's work | Base game, 1795 save, as above: faster (at most −0.37 %; the province segment at most −1.10 %) | 6,757 ms | **6,649 ms** | 8 / 8 | 5 Dec 2026 | [design](design.md#ets_lookup-simulation-prototype) |
| `ets_lookup` | As above, the whole tick's work | Anbennar, 1623 save, as above: not slower (at most +0.22 %) | 7,231 ms | 7,135 ms | 4 / 4 | 5 Dec 2026 | [design](design.md#ets_lookup-simulation-prototype) |
| `month_loops` | 110 days from 11 November 1444, the monthly post-update segment (4 months) | Europa Expanded: Renewed, Default's modules against Default's plus the module and two others read on their own functions; the lab's series rule (n ≥ 4, interleaved, an interval): faster (at most −52.0 %); the month's country segment not slower | 139.4 ms | **64.8 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#month_loops-simulation-prototype) |
| `is_number` | 145 days of an Imperium Universalis save, the number test `0x6A8C90` timed per call (window from the load / in the ticks) | Default's modules against Default's plus the module and two others read on their own functions; the lab's series rule (n ≥ 4, interleaved, an interval): faster (at most −96.1 % / −94.0 %) | 292.3 / 21.2 ms | **10.9 / 0.6 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#is_number-simulation-prototype) |
| `trigger_switch_cache` | 90 days from 1 January 1512, `0x69EF60` timed per call (window from the load / in the ticks) | Meiou and Taxes 3.0, the `mt3` set against it plus this module and `province_modifier_heap`; the lab's series rule (n ≥ 4, interleaved, an interval): faster (at most −66.9 % / −62.1 %) | 228.4 / 126.0 ms | **71.0 / 43.7 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#trigger_switch_cache-simulation-prototype) |
| `province_modifier_heap` | As above, `0x9F9500` timed per call | As above: faster (at most −9.8 % / −8.0 %); an earlier whole-tick series of the module: not slower (at most +1.69 %) | 2,122 / 1,528 ms | **1,781 / 1,280 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#province_modifier_heap-simulation-prototype) |
| `building_modifier_share` | 1 January to 2 July 1512 (181 days) at speed 5: ticks of the days entered on a 1st (the monthly recalculations), days/s, every tick but the load day | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile's modules (`province_modifier_heap` on) in both arms, `tick_profile` on, interleaved A X X A A X X A; the lab's series rule (n ≥ 4, an interval, 2 % tolerance): month days faster (at most −8.12 %), days/s faster (at most −0.67 %), whole tick not slower (at most +0.34 %). Check mode first: 4,639,431 adds compared, 0 differences | 1.919 s, 7.566 days/s, 13.48 s | **1.712 s**, 7.824 days/s, 13.13 s | 4 / 4 | 5 Dec 2026 | [design](design.md#building_modifier_share-simulation-prototype) |
| `province_flag_test` (setting of `province_flag_index`) | 1 January 1512 to 10 January 1513 (373 days) at speed 5: the two 2 January ticks (1512.1.2 and 1513.1.2, summed), days/s, normal days' ticks, the 1 February tick | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile's modules as of `4f4c11f` in both arms (without `govname_select` and `building_modifier_share`), `tick_profile` on, interleaved B T T B B T T B; the lab's series rule (n ≥ 4, an interval, 2 % tolerance): 2 January faster (at most −2.11 %), days/s faster (at most −1.45 %), normal days not slower (at most +0.38 %), 1 February inconclusive (+1.2 … +10.3 %, about 0.08 s). Check mode first on six mod sets: 0 differences (Meiou and Taxes: 190,884,876 clear-bit answers checked) | 13.81 s, 7.70 days/s | **13.29 s**, 7.90 days/s | 4 / 4 | 5 Dec 2026 | [design](design.md#province_flag_index-simulation-prototype) |
| `mimalloc_scope = "session"` (setting of `mimalloc`) | 1 January to 2 July 1512 (181 days) at speed 5 after a "Continue" load, six compressed monthly autosaves: the time of the days not on a 1st and not overlapping an autosave, days/s, the autosave, the load's main-thread CPU, private bytes after the stretch | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile of `f18c094` in both arms (with `"session"`, `province_modifier_heap` turns itself off), interleaved B S S B B S S B S B B S S B B S; the lab's series rule (n ≥ 4, an interval, 2 % tolerance), metrics fixed before the runs: normal days faster (at most −4.46 %), days/s faster (at most −3.70 %), autosave faster (at most −1.25 %), load faster (at most −0.37 %), private bytes not larger (at most +0.04 %). Base game: a whole session on mimalloc made the year slower (§7 of the design) | 16.93 s (16.25–17.34), 4.688 days/s, 2.695 s, 8.98 s, 7,934 MB | **15.88 s** (15.00–16.78), 4.889 days/s, 2.646 s, 8.31 s, 7,921 MB | 8 / 8 | 6 Dec 2026 | [design](design.md#7-open-questions-q) |
| `country_flag_scan` | 60 days from the save (30 from Meiou and Taxes): the check's calls by flag-vector length times a per-length benchmark of the game's loop and the module's search | Net per save: Anbennar 1623 −86.0 ms (about −1 % of the tick), Meiou and Taxes 3.0 1512 −4.4 ms, base game 1795 −2.6 ms and 1745 −3.5 ms, Ante Bellum 1597 +0.23 ms (+0.004 %); computed, not timed in the game | — | — | 1 run each | 5 Dec 2026 | [design](design.md#country_flag_scan-simulation-prototype) |

| `parfor_pool` | 364 days from the 1444 start at speed 5, days/s | Anbennar 1444, Default's modules against Default's plus the module (one loop in 64 checked, 0 differences), interleaved B X X B B X X B; the lab's series rule: faster (at least +8.7 %) | 7.318 days/s | **8.305 days/s** | 4 / 4 | 4 Dec 2026 | [design](design.md#parfor_pool-simulation-prototype) |
| `parfor_pool` | 60 days from the save, serial AI with a fixed `-seed`, `tick_profile` on: the work outside the AI / the whole tick / the tick's work | Base game, 1470 save, Default's modules (Bellows 1ca21d9) against Default's plus the module, interleaved; the lab's series rule: faster on all three (at most −1.53 % / −1.68 % / −1.51 %); the same random-draw count in every run | 2,043 / 3,686 / 3,334 ms | **1,932 / 3,523 / 3,196 ms** | 6 / 6 | 5 Dec 2026 | [design](design.md#parfor_pool-simulation-prototype) |
| `parfor_pool` | As above | Ante Bellum, 1597 save, as above: faster on all three (at most −6.81 % / −1.49 % / −0.99 %) | 2,422 / 4,553 / 4,020 ms | **2,181 / 4,344 / 3,848 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#parfor_pool-simulation-prototype) |
| `parfor_pool` | 181 days from 1 January 1570 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`) and the module, 8 games, the random-draw counts within 0.007 %: faster (at most −0.85 %) | 99.1 ms | **97.4 ms** | 8 | 11 Dec 2026 | [design](design.md#parfor_pool-simulation-prototype) |
| `modifier_reset_in_place` | 120 days from 1 January 1512 at speed 5, `tick_profile` on: the ticks of the days entered on a 1st / the tick's work | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile's other modules in both arms, interleaved; 42,609 resets in place per run (before bellows#397, so every reset), every 64th compared, 0 differences; the lab's series rule: faster on both (at most −1.87 % / −1.29 %) | 2,273 / 12,400 ms | **2,192 / 11,916 ms** | 5 / 5 | 6 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above, after bellows#397 | As above, on Bellows `0d14eab` with the AI tie-break plugin in both arms; 39,558 of 42,609 resets in place per run (3,051 left to the game because of subjects), 618 compared, 0 differences, random-draw counts within 0.03 % of their median: not slower (at most +1.35 %) / **inconclusive** (−1.58..+2.99 %), so the module left the `mt3` profile | 2,486 / 12,247 ms | 2,430 / 12,302 ms | 5 / 5 | 10 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | 120 days from the save, `tick_profile` on: the serial monthly country update between frames (segments to `0x75DD6F`) / the tick's work | Base game, 1620 save, Default's modules against Default's plus the module, interleaved, 0 differences, the same random-draw count in every run: faster (at most −0.13 %) / not slower (at most +1.73 %) | 567.5 / 6,742 ms | **543.1** / 6,545 ms | 8 / 8 | 6 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above | Ante Bellum, 1597 save, as above: faster (at most −1.26 %) / not slower (at most +0.62 %) | 897.2 / 8,445 ms | **843.2** / 8,103 ms | 4 / 4 | 6 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above | Anbennar, 1623 save, as above: faster (at most −0.66 %) / inconclusive (−1.40..+2.39 %) after the one top-up, so the module stayed out of Default then | 1,015.7 / 14,040 ms | **992.8** / 14,186 ms | 8 / 8 | 7 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `unit_name_index` | 76 days from 17 March 1719 at speed 5, `tick_profile` on: the serial province loop (segments from `0x75B414`) per ticked day / the whole tick per day | Base game, Russia save of 1719 (a multiplayer save), Default's modules (Bellows 4d495db) against Default's plus the module, interleaved; `"verify"` 0 mismatches; the lab's series rule: faster (at most −70.4 %) / not slower (at most +1.49 %) | 21.7 / 245.4 ms | **6.16** / 222.5 ms | 4 / 4 | 6 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `unit_name_index` | 181 days from the save, as above | Base game, 1795 save, as above: the loop inconclusive (−2.90..+2.39 %), 1.49 ms a day in both arms / faster (at most −0.66 %) | 1.488 / 64.87 ms | 1.486 / **64.06** ms | 4 / 4 | 6 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `unit_name_index` | 90 days from the save: the whole tick per day | Ante Bellum, 1710 save, as above: not slower (at most +1.73 %) | 40.07 ms | 39.70 ms | 4 / 4 | 6 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `unit_name_index` | 62 days from the save, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work | Anbennar, 1700 save, as above (Bellows 2d64682 of the PR), the same random-draw count in every run: not slower (at most +0.13 %) | 8,828 ms | 8,577 ms | 6 / 6 | 7 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `unit_name_index` | As above | Base game, 1720 save, as above: not slower (at most +1.87 %) | 4,677 ms | 4,700 ms | 22 / 22 | 7 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `favors_scan` | A year from 11 November 1444, serial AI with a fixed `-seed`, `tick_profile` and `parfor_probe` on: the caller's time at the monthly favor loop's start `0x77EF61` (dispatch + wait, 12 loops a run) / the tick's work | Anbennar 1444 (932 live countries), Default's modules without `parfor_pool` (the probe and the pool hook the same start) against the same plus the module, interleaved; the lab's series rule: faster (at most −22.81 %) / not slower (at most +1.53 %) | 61.2 / 47,299 ms | **45.2 / 47,330 ms** | 4 / 4 | 5 Dec 2026 | [design](design.md#favors_scan-simulation-prototype) |
| `favors_scan` | 60 days from the save, serial AI with a fixed `-seed` and the AI tie-break: the tick's work, as the guard of the row above | Ante Bellum, 1444 save, Default's modules without the module against Default's, `lab-tiebreak` (both arms play the same days), interleaved; `favors_scan_check` over 90 days: 2,133 checked calls and 8,168 checked loops, 0 mismatches; the lab's series rule: not slower (at most +1.97 %) | 4,341 ms | 4,342 ms | 8 / 8 | 9 Dec 2026 | [design](design.md#favors_scan-simulation-prototype) |
| `favors_scan` | 60 days from the save, serial AI with a fixed `-seed` and the AI tie-break: the tick's work, as the guard of the row above | Base game, 1470 save, Default's modules without the module against Default's, `lab-tiebreak` (both arms play the same days), interleaved; `favors_scan_check` over 90 days: 1,565 checked calls and 5,579 checked loops, 0 mismatches; the lab's series rule: not slower (at most +1.16 %) | 3,054 ms | 3,055 ms | 20 / 20 | 9 Dec 2026 | [design](design.md#favors_scan-simulation-prototype) |
| `favors_scan` | 60 days from the save, serial AI with a fixed `-seed` and the AI tie-break: the tick's work, as the guard of the row above | Anbennar, 1444 save, Default's modules without the module against Default's, `lab-tiebreak` (both arms play the same days), interleaved; `favors_scan_check` over 90 days: 2,785 checked calls and 14,721 checked loops, 0 mismatches; the lab's series rule: not slower (at most −0.42 %) | 7,038 ms | **6,906 ms** | 20 / 20 | 9 Dec 2026 | [design](design.md#favors_scan-simulation-prototype) |
| `unit_name_index` | 58 days from the save, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work / the serial province loop (segments from `0x75B414`) per ticked day | Meiou and Taxes 3.0, 1570 save, the `mt3` profile's modules and values (Bellows da8161d) against the same plus the module, interleaved; `"verify"` 0 mismatches in 440 walks; the lab's series rule: faster (at most −0.09 %) / not slower (at most +1.10 %) | 7,617 / 1.941 ms | **7,552** / 1.924 ms | 6 / 6 | 9 Dec 2026 | [design](design.md#unit_name_index-simulation-prototype) |
| `border_distance_scan` (setting of `port_table`) | 15 days from the save: the load's two all-country passes (`pass_ms` of `border_pairs.tsv`) / the time from the process start to the loaded game / the tick's work | Anbennar, 1444 save, Default's modules against Default's plus the setting, `lab-tiebreak` (both arms play the same days), interleaved; the lab's series rule: faster (at most −17.76 %) / not slower (at most +0.59 %) / inconclusive (−0.80..+4.04 %) | 566.6 ms / 28.97 s / 911 ms | **462.4 ms** / 28.90 s / 929 ms | 8 / 8 | 9 Dec 2026 | [design](design.md#port_table-simulation) |
| `border_distance_scan` | As above | Ante Bellum, 1444 save, as above: faster (at most −22.24 %) / not slower (at most +0.58 %) / inconclusive (−2.37..+2.60 %) | 398.6 ms / 19.91 s / 502 ms | **307.2 ms** / 19.86 s / 500 ms | 8 / 8 | 9 Dec 2026 | [design](design.md#port_table-simulation) |
| `border_distance_scan` | As above | Base game, 1470 save, as above: faster (at most −13.80 %) / not slower (at most +1.31 %) / inconclusive (−6.74..+2.71 %); the setting's calls are nearly all in the load's passes (3,741 / 4,353 / 2,760 a run against the passes' 3,743 / 4,355 / 2,762), so the 15 days hold almost none of them; the tick's work is inconclusive on all three, which kept the setting out of Default until the load was made its guard | 269.5 ms / 16.31 s / 433 ms | **229.2 ms** / 16.20 s / 426 ms | 8 / 8 | 9 Dec 2026 | [design](design.md#port_table-simulation) |
| `border_distance_scan` | The load's two all-country passes / the time from the process start to the loaded game | Meiou and Taxes 3.0, 1512 save, the `mt3` profile's modules against the same plus the setting, `lab-tiebreak`, interleaved; `"verify"` in four games: 0 mismatches; the lab's series rule: faster (at most −17.87 %) / not slower (at most +0.87 %) | 325.6 ms / 35.73 s | **265.5 ms** / 35.88 s | 8 / 8 | 11 Dec 2026 | [design](design.md#port_table-simulation) |
| `save_inflate` | The time from the process start to the loaded game / the process's peak committed memory | Meiou and Taxes 3.0, compressed 1512 save (288 MB from 82.5 MB), the `mt3` profile's modules against the same plus the module, `lab-tiebreak`, interleaved; `"verify"` in four games: 0 mismatches; the lab's series rule: faster (at most −0.03 %) / not higher (at most +0.11 %) | 35.73 s / 8,083 MB | **35.50 s** / 8,082 MB | 8 / 8 | 11 Dec 2026 | [design](design.md#save_inflate-loading-prototype) |
| `save_inflate` | As above | Anbennar, 1444 save, Default's modules, as above: 0 mismatches; faster (at most −0.14 %) / not higher (at most +0.26 %) | 28.46 s / 5,948 MB | **27.98 s** / 5,951 MB | 8 / 8 | 11 Dec 2026 | [design](design.md#save_inflate-loading-prototype) |
| `save_inflate` | As above | Ante Bellum, 1444 save, Default's modules, as above: 0 mismatches; not slower (at most +1.83 %; after the first 8 / 8, −0.84..+2.03 %, one top-up) / not higher (at most +0.12 %) | 19.53 s / 4,631 MB | 19.62 s / 4,631 MB | 16 / 16 | 11 Dec 2026 | [design](design.md#save_inflate-loading-prototype) |
| `transfer_read` | A guest's time from joining a lobby to the loaded save, from a log in whole seconds | Base game, 1795 save (74 MB of text) in the lobby of a GOG host under `-hardoos`, Steam guest, interleaved joins; `transfer_read_check` in one more: no text cut at a NUL; the lab's series rule: not slower (at most 0.00 %); the guest's processor time inconclusive (−7.37..+7.07 %) | 49.5 s | 49 s | 4 / 5 | 11 Dec 2026 | [design](design.md#transfer_read-loading-in-multiplayer-prototype) |
| `threat_table` | The whole tick, days per second at speed 5 / the ordinary days' time, 184 days from 17 March 1719 | Base game, Russia save, Default's modules of 3.0 in development (Bellows 591aa4a) without the module against the same plus it, interleaved, separate processes, threaded AI without `-seed`; the lab's series rule: faster / faster (at most -18.4 %) | 2.915 / 53.56 s | **3.577** / **42.79 s** | 4 / 5 | 9 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | The whole tick, days per second at speed 5, 425 days from 11 November 1444 | Anbennar, as above: not slower (at most +0.97 %) | 9.097 | 9.190 | 11 / 12 | 10 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | As above, 365 days from 11 November 1444 | Ante Bellum (the mod before its Workshop update of 10 December 2026), as above: inconclusive after the one top-up (-0.68..+2.67 %), so the module stays out of Default | 16.051 | 15.816 | 13 / 13 | 10 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | As above, 366 days from 1 January 1360 | Meiou and Taxes 3.0, as above (Default's modules, not `mt3`'s): not slower (at most +1.70 %). An earlier series there, whose starts held in the menu broke the interleaving, is left out; it read at most 1.7 % slower | 5.330 | 5.303 | 9 / 9 | 10 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | As above | Meiou and Taxes 3.0, as above but with the `mt3` profile's modules and values (Bellows 9866554): inconclusive (-3.24..+5.71 %), settled by the larger series of 13 December below; `"verify"` with them: 1,120,854 answers, 0 differences | 7.577 | 7.613 | 9 / 8 | 10-11 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | As above, from 11 November 1444 to 12 November 1447 | Ante Bellum (its content of 10 December), Default's modules of main (Bellows 30ce744's branch) against the same plus it, interleaved with a shared control: not slower (at most +1.39 %) | 16.149 | 16.367 | 16 / 16 | 13 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `threat_table` | As above, from 1 January 1360 to 3 January 1362 | Meiou and Taxes 3.0, the `mt3` profile's own modules, as above: faster (at most -0.37 %) | 7.185 | 7.345 | 14 / 14 | 13 Dec 2026 | [design](design.md#threat_table-simulation-prototype) |
| `army_route_walk` | The fort test's route walk, cycles per walk, 184 days from 17 March 1719 at speed 5, threaded AI: a coin per walk gives it to the game's block or to the hook, and only that side is timed | Base game, Russia save, Default's modules, a lab build of Bellows 30ce744's branch with the timer; the lab's series rule: faster (the hook 0.351 of the block, 0.344..0.359) | 1 | **0.351** | 4 | 11 Dec 2026 | [design](design.md#army_search_memo-simulation-1) |
| `army_route_walk` | The whole tick, days per second at speed 5, from 1 January 1360 to 3 January 1362 | Meiou and Taxes 3.0, the `mt3` profile's own modules against the same plus the walk, separate processes, threaded AI without `-seed`, interleaved with a shared control: faster (at most -0.50 %) | 7.185 | 7.317 | 14 / 14 | 13 Dec 2026 | [design](design.md#army_search_memo-simulation-1) |
| `army_route_walk` | As above, from 11 November 1444 to 12 November 1447 | Ante Bellum, Default's modules, as above: inconclusive (-7.50..+3.92 %), so Default leaves it off | 16.149 | 16.275 | 16 / 16 | 13 Dec 2026 | [design](design.md#army_search_memo-simulation-1) |
| `stage_units` | The whole tick, days per second at speed 5 / the ordinary days' time, 184 days from 17 March 1719 | Base game, Russia save, Default's modules and `threat_table` (Bellows d672712) without the module against the same plus it, interleaved, separate processes, threaded AI without `-seed`; the lab's series rule: not slower (at most +1.61 %) / inconclusive (-8.98..+4.41 %) | 3.410 / 45.66 s | 3.521 / 44.16 s | 13 / 13 | 10 Dec 2026 | [design](design.md#stage_units-simulation-prototype) |
| `stage_units` | Cycles of the calls the module answers, 184 days from 17 March 1719 at speed 5, threaded AI, `stage_units_check` on: a coin per call picks the side that runs first, and only that side is timed | Base game, Russia save, Default's modules and `threat_table`, a lab build of Bellows 30ce744's branch with the timer; 0 differences; the lab's series rule: faster (the module 0.737 of the game, 0.678..0.802) | 1 | **0.737** | 4 | 11 Dec 2026 | [design](design.md#stage_units-simulation-prototype) |
| `stage_units` | The whole tick, days per second at speed 5, from 11 November 1444 to 12 November 1447 | Ante Bellum (its content of 10 December), Default's modules against the same plus it, separate processes, threaded AI without `-seed`, interleaved with a shared control: not slower (at most +1.19 %) | 16.149 | 16.323 | 16 / 16 | 13 Dec 2026 | [design](design.md#stage_units-simulation-prototype) |
| `stage_units` | As above, from 11 November 1444 to 12 November 1446 | Anbennar, as above: inconclusive (-1.22..+2.04 %), so Default leaves it off | 8.727 | 8.713 | 14 / 14 | 13 Dec 2026 | [design](design.md#stage_units-simulation-prototype) |
| `stage_units` | As above, from 1 January 1360 to 3 January 1362 | Meiou and Taxes 3.0, the `mt3` profile's own modules, as above: faster (at most -0.39 %) | 7.185 | 7.328 | 14 / 14 | 13 Dec 2026 | [design](design.md#stage_units-simulation-prototype) |
| `modifier_add_calc_once` | 60 days from 1 January 1512 at speed 5, `tick_profile` on: the ticks of 1 and 2 January (the first tick after the load holds the 2 January census) / the tick's work of the other days | Meiou and Taxes 3.0 save of 1512, main thread on CPU 4, the `mt3` profile's other modules in both arms, interleaved; 24,732 recalculations left out per run, the same random-draw count in every run; a check run on Meiou and Taxes 1360 (31 days) compared all 23,723, 0 differences; the lab's series rule: faster (at most −1.44 %) / not slower (at most +1.03 %) | 6,134 / 6,457 ms | **5,887** / 6,396 ms | 5 / 5 | 7 Dec 2026 | [design](design.md#modifier_add_calc_once-simulation-prototype) |
| `modifier_add_calc_once` | 181 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, Default's modules of 3.0 in development (main 4b5455a) and the module, 8 games, the same random-draw count in all: not slower (at most +0.43 %) | 305.8 ms | 306.4 ms | 8 | 9 Dec 2026 | [design](design.md#modifier_add_calc_once-simulation-prototype) |
| `modifier_add_calc_once` | As above, 181 days from 1 January 1700 | Anbennar, as above: not slower (at most +0.05 %). A ninth game ended on another random-draw count and is left out; one more game replaced it | 145.6 ms | 142.2 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_add_calc_once-simulation-prototype) |
| `modifier_add_calc_once` | As above, 181 days from 1 January 1710 | Ante Bellum, as above: not slower (at most +0.56 %) | 72.05 ms | 72.09 ms | 8 | 10 Dec 2026 | [design](design.md#modifier_add_calc_once-simulation-prototype) |
| `modifier_add_calc_once` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`), the random-draw counts within 0.004 %: not slower (at most +0.35 %) | 114.0 ms | 114.1 ms | 8 | 10 Dec 2026 | [design](design.md#modifier_add_calc_once-simulation-prototype) |
| `variable_op` | 62 days from 1 January 1570 at speed 5, `variable_op_check` on: the same 36.5 million stores once in the module's code and once in the game's, whichever goes first alternating; the processor's clock, its own cost (about 416 ms) in both | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`) and the module in its check, a lab build of main fdb1c28 with the two timers; 0 mismatches; the lab's series rule: faster (at most −27.54 %) | 767 ms | **555 ms** | 4 | 11 Dec 2026 | [design](design.md#variable_op-simulation-prototype) |
| `variable_op` | 181 days from 1 January 1570 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`, the switch in the lab build) | Meiou and Taxes 3.0, as above without the check, the random-draw counts within 0.003 %: not slower (at most +0.01 %) | 96.6 ms | 95.6 ms | 8 | 11 Dec 2026 | [design](design.md#variable_op-simulation-prototype) |
| `army_power_memo` | 181 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, Default's modules of 3.0 in development (main 4b5455a) and the module, 8 games, the same random-draw count in all: faster (at most −0.32 %) | 302.9 ms | 301.4 ms | 8 | 9 Dec 2026 | [design](design.md#army_power_memo-simulation-prototype) |
| `army_power_memo` | As above, 181 days from 1 January 1700 | Anbennar, as above: not slower (at most +0.06 %) | 142.3 ms | 141.5 ms | 8 | 10 Dec 2026 | [design](design.md#army_power_memo-simulation-prototype) |
| `army_power_memo` | As above, 181 days from 1 January 1710 | Ante Bellum, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +1.46 %) | 74.18 ms | 73.23 ms | 8 | 11 Dec 2026 | [design](design.md#army_power_memo-simulation-prototype) |
| `army_power_memo` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`), the random-draw counts within 0.004 %: not slower (at most +0.72 %) | 113.1 ms | 113.8 ms | 8 | 10 Dec 2026 | [design](design.md#army_power_memo-simulation-prototype) |
| `modifier_merge` (small merges) | 181 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on: the tick's work per day, with the small merges switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, Default's modules of 3.0 in development (main 4b5455a) and the change, 8 games, the same random-draw count in all: not slower (at most +0.82 %) | 297.5 ms | 300.0 ms | 8 | 9 Dec 2026 | [design](design.md#modifier_merge-simulation) |
| `modifier_merge` (small merges) | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.13 %) | 145.6 ms | 142.6 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_merge-simulation) |
| `modifier_merge` (small merges) | As above, 181 days from 1 January 1710 | Ante Bellum, as above, the byte cleared too: not slower (at most +1.30 %) | 74.34 ms | 74.16 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_merge-simulation) |
| `modifier_merge` (small merges) | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`), the byte cleared too, the random-draw counts within 0.005 %: not slower (at most +1.22 %) | 116.0 ms | 116.1 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_merge-simulation) |
| `trade_access` | 62 days from the save, `trade_access_check`: the game's code against the module's for the same lists, the sum of the run | Base game 1719, Anbennar 1700, Ante Bellum 1710 and Meiou and Taxes 3.0 of 1570, visible games, 0 differences; the lab's series rule: faster (at most −82 % / −80 % / −82 % / −81 %) | 10.6 / 30.3 / 25.4 / 19.3 ms | **1.8 / 5.9 / 4.5 / 3.6 ms** | 4 | 10 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `trade_access` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a1e4594) without the module against the same with it, interleaved, separate processes, the same random-draw count in all: not slower (at most +0.86 %) | 19.72 s | 19.45 s | 4 / 4 | 10 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `trade_access` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, 8 games, the same random-draw count in all: not slower (at most +0.54 %) | 285.0 ms | 285.2 ms | 8 | 10 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `trade_access` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.73 %) | 140.5 ms | 140.9 ms | 8 | 11 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `trade_access` | As above, 181 days from 1 January 1710 | Ante Bellum before its update of 10 December, as above, the byte left alone: not slower (at most +0.75 %) | 68.7 ms | 68.7 ms | 8 | 10 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `trade_access` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`, with `modifier_reset_in_place`), the random-draw counts within 0.01 %: not slower (at most +0.86 %) | 101.9 ms | 102.2 ms | 8 | 10 Dec 2026 | [design](design.md#trade_access-simulation-prototype) |
| `core_expiry` | 62 days from the save, `core_expiry_check`: the game's scans against the module's proof for the same cores, the sum of the run | Base game 1719, Anbennar 1700, Ante Bellum 1710 and Meiou and Taxes 3.0 of 1570, visible games, 0 differences; the lab's series rule: faster (at most −83 % / −77 % / −83 % / −66 %) | 15.1 / 22.8 / 20.9 / 6.6 ms | **2.6 / 5.1 / 3.6 / 2.3 ms** | 4 | 10 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `core_expiry` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a1e4594) without the module against the same with it, interleaved, separate processes, the same random-draw count in all: not slower (at most +1.46 %) | 19.72 s | 19.55 s | 4 / 4 | 10 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `core_expiry` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, 8 games, the same random-draw count in all: not slower (at most +0.28 %) | 296.6 ms | 296.8 ms | 8 | 10 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `core_expiry` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.33 %) | 140.3 ms | 140.3 ms | 8 | 11 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `core_expiry` | As above, 181 days from 1 January 1710 | Ante Bellum after its update of 10 December, as above, the byte left alone: not slower (at most +0.29 %) | 66.6 ms | 66.6 ms | 8 | 11 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `core_expiry` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules (less `province_modifier_heap`, with `modifier_reset_in_place`), the random-draw counts within 0.01 %: not slower (at most +0.78 %) | 98.7 ms | 98.9 ms | 8 | 11 Dec 2026 | [design](design.md#core_expiry-simulation-prototype) |
| `land_maintenance` | 62 days from the save, `land_maintenance_check`: the game's function against the module's for the same calls, the sum of the run | Base game 1719, Anbennar 1700, Ante Bellum 1710 and Meiou and Taxes 3.0 of 1570, visible games, 0 differences; the lab's series rule: faster (at most −94 % / −94 % / −91 % / −85 %) | 67.1 / 329.1 / 102.6 / 47.1 ms | **3.9 / 19.0 / 8.2 / 6.9 ms** | 4 | 10 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a1e4594) without the module against the same with it, interleaved, separate processes, the same random-draw count in all: not decided (−2.86 to +5.96 %) | 20.30 s | 20.12 s | 13 / 13 | 10 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | As above (72 days from 17 March 1719, separate processes) | Base game, Default's modules of 3.0 in development (main fdb1c28) as one control arm against the same with this module, one arm per module of four, 6 games per arm in each of four lock holds, interleaved, separate processes, every game on the same random-draw count; Windows build 26300: not slower (at most −0.23 %) | 19.41 s | 19.28 s | 24 / 24 | 12 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, 8 games, the same random-draw count in all: not slower (at most −0.17 %) | 286.0 ms | 283.1 ms | 8 | 10 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most −1.60 %) | 138.9 ms | 136.2 ms | 8 | 11 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | As above, 181 days from 1 January 1710 | Ante Bellum before its update of 10 December, as above, the byte left alone: not slower (at most −0.31 %) | 68.7 ms | 68.2 ms | 8 | 10 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `land_maintenance` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0 before its update of 11 December, the `mt3` profile's modules (less `province_modifier_heap`, with `modifier_reset_in_place`), the random-draw counts within 0.01 %: not slower (at most +0.29 %) | 102.6 ms | 102.8 ms | 8 | 10 Dec 2026 | [design](design.md#land_maintenance-simulation-prototype) |
| `separatism_end` | 62 days from the save, `separatism_end_check`: the game's code against the module's for the same answers, the sum of the run | Base game 1719, Anbennar 1700, Ante Bellum 1710 and Meiou and Taxes 3.0 of 1570, visible games, 0 differences; the lab's series rule: faster (at most −86 % / −87 % / −85 % / −88 %) | 61.9 / 84.9 / 41.7 / 112.7 ms | **8.7 / 10.8 / 6.1 / 12.4 ms** | 4 | 10 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a1e4594) without the module against the same with it, interleaved, separate processes, the same random-draw count in all: not decided (−1.55 to +6.12 %) | 20.30 s | 20.33 s | 13 / 13 | 10 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | As above (72 days from 17 March 1719, separate processes) | Base game, Default's modules of 3.0 in development (main fdb1c28) as one control arm against the same with this module, one arm per module of four, 6 games per arm in each of four lock holds, interleaved, separate processes, every game on the same random-draw count; Windows build 26300: not slower (at most −0.06 %) | 19.41 s | 19.26 s | 24 / 24 | 12 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`) | Base game, 8 games, the same random-draw count in all: not slower (at most +0.29 %) | 303.2 ms | 296.2 ms | 8 | 10 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.14 %) | 141.6 ms | 137.6 ms | 8 | 11 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | As above, 181 days from 1 January 1710 | Ante Bellum after its update of 10 December, as above, the byte left alone: not slower (at most +0.23 %) | 66.7 ms | 66.8 ms | 8 | 11 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `separatism_end` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0 before its update of 11 December, the `mt3` profile's modules (less `province_modifier_heap`, with `modifier_reset_in_place`), the random-draw counts within 0.01 %: not slower (at most +0.32 %) | 99.6 ms | 98.0 ms | 8 | 11 Dec 2026 | [design](design.md#separatism_end-simulation-prototype) |
| `modifier_reset_in_place` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a32ad9b) as one control arm against the same with this module, one arm per module of two, 6 games per arm in each of four lock holds, interleaved, separate processes, every game on the same random-draw count; Windows build 26300: not slower (at most +0.42 %) | 19.15 s | 19.15 s | 24 / 24 | 13 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`), Bellows main fdb1c28 | Base game, 8 games, the same random-draw count in all: not slower (at most +0.14 %) | 272.3 ms | 271.4 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.09 %) | 136.1 ms | 136.0 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above, 181 days from 1 January 1710 | Ante Bellum, as above: not slower (at most +0.19 %) | 65.5 ms | 65.2 ms | 8 | 11 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `modifier_reset_in_place` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0 after its update of 11 December, the `mt3` profile's modules, the random-draw counts within 0.1 %: not slower (at most +0.64 %) | 96.7 ms | 97.0 ms | 8 | 12 Dec 2026 | [design](design.md#modifier_reset_in_place-simulation-prototype) |
| `fleet_reach` | 72 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work | Base game, Default's modules of 3.0 in development (main a32ad9b) as one control arm against the same with this module, one arm per module of two, 6 games per arm in each of four lock holds, interleaved, separate processes, every game on the same random-draw count; Windows build 26300: not slower (at most +0.40 %) | 19.15 s | 19.15 s | 24 / 24 | 13 Dec 2026 | [design](design.md#fleet_reach-simulation-prototype) |
| `fleet_reach` | 181 days from 17 March 1719, as above: the tick's work per day, with the module switched off and on every 5 days inside each game (`BELLOWS_LAB_AB`), Bellows main fdb1c28 | Base game, 8 games, the same random-draw count in all: not slower (at most +0.07 %) | 271.6 ms | 272.0 ms | 8 | 11 Dec 2026 | [design](design.md#fleet_reach-simulation-prototype) |
| `fleet_reach` | As above, 181 days from 1 January 1700 | Anbennar, as above, with the game's stale byte of `0xBCB50` cleared: not slower (at most +0.76 %) | 138.0 ms | 139.0 ms | 8 | 12 Dec 2026 | [design](design.md#fleet_reach-simulation-prototype) |
| `fleet_reach` | As above, 181 days from 1 January 1710 | Ante Bellum, as above: not slower (at most +0.98 %) | 66.2 ms | 66.5 ms | 8 | 13 Dec 2026 | [design](design.md#fleet_reach-simulation-prototype) |
| `fleet_reach` | As above, 181 days from 1 January 1570 | Meiou and Taxes 3.0 after its update of 11 December, the `mt3` profile's modules, the random-draw counts within 0.1 %: not slower (at most +0.41 %) | 96.5 ms | 96.8 ms | 8 | 13 Dec 2026 | [design](design.md#fleet_reach-simulation-prototype) |
| `main_affinity` | 60 days from 17 March 1719 at speed 5, serial AI with a fixed `-seed` and the AI tie-break, `tick_profile` on, the first five days after the load left out: the tick's work, on an 8 + 16 core CPU (i9-13900KF) with the game on all 32 CPUs, as without an affinity tool (the other rows of this table run on performance cores only, where the module changes nothing) | Base game, Default's modules of 3.0 in development (main fdb1c28) without the module against the same with it, interleaved, separate processes, the same random-draw count in all 8; the lab's series rule: faster (at most −42.54 %) | 26,990 ms | **15,021 ms** | 4 / 4 | 11 Dec 2026 | [design](design.md#main_affinity-simulation) |
| `main_affinity` | As above, 60 days from 1 January 1710 | Ante Bellum, as above: faster (at most −39.40 %) | 6,176 ms | **3,678 ms** | 4 / 4 | 11 Dec 2026 | [design](design.md#main_affinity-simulation) |
| `main_affinity` | As above, 60 days from 1 January 1700 | Anbennar, as above: faster (at most −42.59 %) | 13,943 ms | **7,841 ms** | 4 / 4 | 11 Dec 2026 | [design](design.md#main_affinity-simulation) |
| `main_affinity` | As above, 60 days from 1 January 1570 | Meiou and Taxes 3.0, the `mt3` profile's modules, the random-draw counts within 0.01 %: faster (at most −36.76 %) | 10,875 ms | **6,760 ms** | 4 / 4 | 11 Dec 2026 | [design](design.md#main_affinity-simulation) |
| `main_affinity` | As the first of these rows, without `-seed`: the AI on the worker threads, as a player has it | Base game, the games play different days: not slower (at most +0.52 %) | 13,177 ms | 11,933 ms | 4 / 4 | 11 Dec 2026 | [design](design.md#main_affinity-simulation) |

The rows of 5 December 2026 put these modules in the profiles: `timed_modifier_skip`, `trade_power_skip`, `ets_lookup`,
`month_loops`, `is_number`, `country_flag_scan` and `never_throttle` in Default and `mt3`, `trigger_switch_cache` and `province_modifier_heap` in `mt3`,
`parfor_pool` in Default, and since 11 Dec 2026 in M&T 3.0. `favors_scan` joined Default after its row above (6 Dec 2026): its whole target is about 16 ms of the main thread a year on Anbennar 1444 and less on the base game, so the bar is the loop's own time, with the tick's work as the guard; its three guard rows of 9 Dec 2026 show the tick's work not slower on Ante Bellum, the base game and Anbennar. An earlier year-long series of `parfor_pool` on Russia
1719 was inconclusive at n = 8 (runs spread about ±13 % in either arm); the 60-day bench from a fixed seed resolves it.
The bar: the module's own function or segment faster on a save where it has work, each check 0 differences,
and the whole tick not slower where a series could resolve it. The Anbennar whole-tick rows of
`timed_modifier_skip` and `trade_power_skip` are inconclusive at n = 4. The per-call rows ran with a timing
probe outside the modules' hooks (16–17 ns a call in both arms), so their whole-tick times are not a reference.

### Saving and "Continue"

`save_compress`, 2 November 2026: the Russia save of 17 March 1719 with `compress_autosave = yes`,
a separate game profile, the process on processors 1–7, observer mode at speed 5 to 10 January
1722; two games of three autosaves each per setting; the time from the game's `autosave.tmp` to
its rename ([design](design.md#save_compress-saving)):

| Setting | Autosaves | Median | Range | Gamestate member |
| --- | ---: | ---: | --- | --- |
| Off | 6 | 0.873 s | 0.871–0.900 s | – |
| `"on"` | 6 | 0.831 s | 0.823–0.842 s | 296–302 ms |
| `"on"` with `save_compress_threads` | 6 | **0.612 s** | 0.575–0.637 s | 80–95 ms, 7 threads |

A save written with `save_compress_threads` loaded in a game without Bellows, and Python's
`zipfile`, Windows `tar`, NanaZip and Etch's save reader read it with the CRCs of its headers.

`save_compress_threads` in the `mt3` profile, 3 December 2026: the Meiou and Taxes 3.0 save of
1 January 1512 with `compress_autosave = yes`, observer at speed 5 to 10 January 1514, the process
on processors 1–7, main thread on CPU 4, `mt3`'s modules in both arms; four games per setting,
interleaved, the mean of each game's two autosaves; the lab's series rule: faster by at least 37.6 %
([design](design.md#save_compress-saving)):

| `save_compress_threads` | Games | Autosave, median | Range | Gamestate member (288 MB) |
| --- | ---: | ---: | --- | --- |
| Off | 4 | 4.666 s | 4.587–4.792 s | 2,445–2,535 ms |
| On | 4 | **2.833 s** | 2.818–2.920 s | 662–698 ms, 7 threads |

`variable_write_threads` in the `mt3` profile, 6 December 2026: the Meiou and Taxes 3.0 save of
1 January 1512 (observer) with `compress_autosave = yes` and a monthly autosave, speed 5 to 3 July 1512
(six autosaves a game), the process on processors 1–7, main thread on CPU 4, six workers, the `mt3`
profile in both arms; one game per run, three interleaved batches (B T T B B T T B, its mirror, then
B T T B B T T B T B B T T B B T), one T run out for a day missed in the date poll; per run the median of
its six autosaves; the lab's series rule (90 % bootstrap, 2 % tolerance). Check mode first: 36,684
blocks compared with the game's `0xD7C500`, 0 mismatches, 29,960 of them built by the workers
([design](design.md#variable_write-saving-prototype)):

| Metric | Off (n = 16) | On (n = 15) | Verdict |
| --- | ---: | ---: | --- |
| Autosave (life of `autosave.tmp`) | 2.730 s | **1.979 s** | faster, by at least 26.8 % |
| Normal days' ticks (not on a 1st, no save) | 17.99 s | 17.98 s | not slower, at most +1.31 % |
| Days/s over the stretch | 4.494 | **5.059** | faster, by at least 11.7 % |

`save_checksum` in the Default profile, 9–10 December 2026 (Bellows 48286ee with Default's modules, without and with
the module; Anvil 1.28.0): 62 days from the save as an observer at speed 5, a fixed `-seed` and the AI tie-break (the
same random-draw count in every run of a save), `autosave = MONTHLY`, uncompressed, two autosaves a game; one game
per run, interleaved; per run the mean stop of its two autosaves (the main-thread frame that saves) and the work of
its ticks, `tick_profile` on in both arms; the lab's series rule (90 % bootstrap, 2 % tolerance). The check
(`save_checksum_check`, every call) on each save: 15 calls in all, 0 mismatches
([design](design.md#save_checksum-saving-and-loading-prototype)):

| Save | n off / on | Autosave stop, off | On | Verdict | Whole tick, off | On | Verdict |
| --- | ---: | ---: | ---: | --- | ---: | ---: | --- |
| Base game, 17 March 1719 | 4 / 4 | 543.5 ms | **507.9 ms** | faster, by at least 3.83 % | 16,696 ms | 16,642 ms | not slower, at most +1.41 % |
| Anbennar, 1700 | 30 / 30 | 1,136.5 ms | **1,037.2 ms** | faster, by at least 7.20 % | 8,509 ms | 8,556 ms | not slower, at most +1.42 % |
| Ante Bellum, 1710 | 19 / 19 | 879.9 ms | **801.5 ms** | faster, by at least 8.49 % | 4,160 ms | 4,137 ms | not slower, at most +0.44 % |

Anbennar's 30 are 8 and one top-up of 22, sized after the 8 were inconclusive (−4.63..+3.22 %). `save_wake` in the
same Anbennar series (n = 17 / 17): the stop 1,142.3 → 1,109.9 ms, faster by at least 1.32 %, but the whole tick
inconclusive (−2.88..+2.17 %), so it stayed out of Default then.

`save_checksum` in the `mt3` profile, 13 December 2026 (Bellows b7ceb77; Anvil 1.28.0; EU4 1.37.5 from Steam): the
Meiou and Taxes 3.0 save of 1570 as the mod stood after its Workshop update of 11 December, 62 days as an observer at
speed 5, a fixed `-seed` and the AI tie-break, two uncompressed monthly autosaves a game, one game per run,
interleaved, 4 runs per arm in each of two lock holds; `mt3` without the module against `mt3` with it, both without
`province_modifier_heap` (it turns itself off there). Registered before the runs: the stop faster, the autosave's
write at most +2 %, and the days' work not wholly slower, since no day calls the module. On this save the random-draw
count differs a little from game to game in both arms, with and without the module, so all 16 games are kept
(`work-bench.py --keep-diverged`); with only the games on the base arm's count, 5 of 16 remain
([design](design.md#save_checksum-saving-and-loading-prototype)):

| Save | n off / on | Autosave stop, off | On | Verdict | Autosave's write | Days' work, off | On | Verdict |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- |
| Meiou and Taxes 3.0, 1570 | 8 / 8 | 1,014.7 ms | **763.6 ms** | faster, by at least 20.64 % | 995.9 → 745.3 ms, at most −22.22 % | 6,445 ms | 6,470 ms | not wholly slower, −2.22..+1.32 % |

`save_wake` in the Default profile, 11 December 2026 (Bellows fdb1c28, whose Default has `save_parallel` and
`save_checksum`; without and with the module, 62 days, observer, speed 5, the same `-seed` and tie-break, two
uncompressed monthly autosaves a game, one game per run, interleaved, `tick_profile` on in both arms, EU4 1.37.5 from
Steam). The target is the stop, with the autosave's write as the guard; no day's work calls what the module changes,
so the days only had to be not shown slower. Every run of a save has the same random-draw count
([design](design.md#save_wake-saving-and-loading)):

| Save | n | Stop without | Stop with | Verdict (90 %) | Autosave's write | The days' tick |
| --- | --- | --- | --- | --- | --- | --- |
| Base game, 17 March 1719 | 6 / 6 | 209.5 ms | **191.4 ms** | faster, by at least 5.63 % | 185.5 → 167.0 ms | not slower, at most +0.43 % |
| Anbennar, 1700 | 6 / 6 | 395.3 ms | **369.8 ms** | faster, by at least 1.89 % | 384.2 → 359.0 ms | not slower, at most −2.47 % |
| Ante Bellum, 1710 | 6 / 6 | 292.0 ms | **275.6 ms** | faster, by at least 4.18 % | 282.0 → 264.9 ms | open, −1.77..+6.24 % |

Ante Bellum's days differ as much before the first autosave (−1.81..+5.91 %) as after it: the spread of the runs, not
the saves.

`save_parallel` with `save_parallel_ahead` in the Default profile, 9–10 December 2026: the setting of the
`save_checksum` series above (62 days, observer, speed 5, the same `-seed` and tie-break, two uncompressed monthly
autosaves a game, one game per run, interleaved, `tick_profile` on in both arms, EU4 1.37.5 from Steam); Default
without the module against Default with it. The month turn is the monthly ticks plus the autosave's stop. On Anbennar
and Ante Bellum both arms have `save_checksum` (Bellows 09a541f); on the base game neither has (1e57021, before it
joined Default). The check (`save_parallel_check`), four autosaves on each save, compares every byte from the
provinces to the save's end with the game's: 0 differences. Every run of a save has the same random-draw count, and the last
autosaves are byte for byte the same in both arms, the campaign's id and play time left out: 11 of 12 and 12 of 12 on
Anbennar and Ante Bellum each. The twelfth ends in a state that games without the module reach now and then too, and
the base game has six such states, five of them shared with its arm without the module
([design](design.md#save_parallel-saving-prototype)):

| Save | n off / on | Autosave stop | Month turn | Writing the file | Whole tick |
| --- | ---: | --- | --- | --- | --- |
| Base game, 17 March 1719 | 26 / 26 | 559.4 → **271.8 ms**, faster by at least 49.8 % | 1,200 → **918 ms**, by at least 22.7 % | 540.9 → **251.0 ms**, by at least 51.5 % | 15,770 → 15,800 ms, not slower, at most +1.84 % |
| Anbennar, 1700 | 12 / 12 | 1,052 → **408 ms**, by at least 60.6 % | 1,614 → **961 ms**, by at least 39.3 % | 1,039 → **396 ms**, by at least 61.3 % | 8,893 → 8,746 ms, not slower, at most +0.94 % |
| Ante Bellum, 1710 | 12 / 12 | 831.5 → **297.4 ms**, by at least 63.0 % | 1,214 → **672 ms**, by at least 42.7 % | 823.1 → **288.7 ms**, by at least 63.6 % | 4,249 → 4,210 ms, not slower, at most +1.36 % |

The base game's 26 are 8 and two top-ups (10 and 8): after 8 and after 18 the whole tick was still inconclusive
(−1.55..+4.45 %, −4.19..+2.45 %), with everything else as above. Without `save_parallel_ahead` (n = 8 / 8, the
base game's first batch) the stop was 557.7 → 313.7 ms; the value's own part is 313.7 → 283.4 ms, faster by at least
6.2 %.

`save_parallel` with `save_parallel_ahead` in the `mt3` profile, 10–11 December 2026 (Bellows b97e405, with
`variable_write` taking its blocks): the Meiou and Taxes 3.0 save of 1570, 58 days a game, otherwise the setting
above; `mt3` without the module against `mt3` with it, in both arms without `province_modifier_heap`, which turns
itself off there. Check mode first: every byte of four autosaves and 24,522 script variable blocks, 0 differences.
n = 32 / 32:

| Metric | Off | On | Verdict |
| --- | ---: | ---: | --- |
| Autosave stop | 1,589 ms | **1,111 ms** | faster, by at least 29.1 % |
| Month turn | 2,851 ms | **2,379 ms** | faster, by at least 15.4 % |
| Writing the file | 1,576 ms | **1,095 ms** | faster, by at least 29.5 % |
| Whole tick | 7,535 ms | 7,550 ms | not slower, at most +1.46 % |

The 32 are 8 and one top-up of 24: after 8 the whole tick was inconclusive (−1.27..+2.89 %). Games of this mod draw
a slightly different number of random numbers even without the module (435,405 to 435,451 here). The last autosave
was the same in 30 of 32 games of each arm, the campaign's id and length left out; in the other two of each arm the
draws at the save differ. On Anbennar the same build, Default without the module against Default with it, gives the
stop 1,040 → 393 ms, with a check of 0 differences, and the whole tick not slower, at most −0.13 % (n = 24 / 24 in
three batches; 8 and one top-up of 16). The batches disagree by more than the games inside one: on the days before the
first autosave, when the module runs nothing, the arm with it was 1.4 % slower in one batch and 1.4 and 2.9 % faster in
the others. The work after the first autosave divided by the work before it, per game, is at most +1.00 %.

`transfer_skip`, 4 November 2026: Anvil 1.9.0, Tongs 0.26.0, the process on processors 1–7, a warm
start per run, "Continue" clicked through Tongs; the time from the click to the game ready. Five
interleaved runs per arm; Bellows defaults otherwise; "No Bellows" is Anvil, anvil-game and Tongs
([design](design.md#transfer_skip-loading)):

| Save | No Bellows | `transfer_skip` off | `save_compress_threads` on, `transfer_skip` off | `transfer_skip` on |
| --- | --- | --- | --- | --- |
| 1821, text, 64.5 MB, 10 mods | 11.26 s (10.84–11.69) | 10.91 s (10.78–11.06) | 8.97 s (8.88–9.18) | **8.95 s** (8.55–9.23) |
| 1450, text, 40.2 MB, base game | 6.11 s (5.70–6.17) | 5.84 s (5.70–6.14) | not run | **4.47 s** (4.35–4.99) |

After the load, `game.log` and `error.log` were the same with the module on and off once digits are
replaced, and so were the random count and Tongs' reads of the player, three countries and three
provinces. Compressed saves have no such copy. **Not measured:** a client in multiplayer, ironman
and cloud saves.

## Comparisons with the game's own code

Each check runs the game's own function on the same input and compares the answers
(`"verify"`, now a check of the Diagnostics module). Every check below found 0 differences.

| Module | Where | Compared |
| --- | --- | --- |
| Start-up modules together | Each start of the 10-mod series | About 45,700 answers per start |
| `verifypath_listing` | The 1821 save / a base-game save / a session from the 1719 save | 648,000 / 92,000 / 661,000 answers |
| `listing_lookup` | One start of Anbennar / of the base game; another Anbennar start for [#221](https://github.com/happy-dwarf-team/bellows/pull/221) (17 Nov 2026) | About 100,000 / 5,500; about 100,000 |
| `history_add` | The 1821 save / a base-game save / a session from the 1719 save | 37,995 / 4,311 / 35,081 entries |
| `loc_index` | One start of Europa Expanded: Renewed | 24,372 key walks and 17,348 collision runs |
| `range_witness` | Sessions from the 1719 save, the longest to 1 January 1727 | More than 1.4 million answers |
| `modifier_merge` | The 1719 save to 1730 / the 1821 autosave for 300 s | 822,919 / 697,631 merges |
| `province_modifier_view` | Game sessions of 300 s on the 1719 and 1821 saves | 12,168,481 values |
| `army_search_memo` | The 1719 save and an 1821 save | 183 million answers |
| `port_table` | 1720, 1821, Anbennar and the GOG build | 1,961 rebuilds |
| `variable_read` | Meiou and Taxes, 1 January 1360 to 3 January 1361 | 208 million reads |
| `is_number` | Meiou and Taxes 3.0, 1 January 1512 to 3 February 1513 / Russia 1719, a year | 1,131,204 / 5,084 answers |
| `timed_modifier_skip`, `trade_power_skip`, `ets_lookup`, `country_flag_scan` | 60 days from Ante Bellum 1597, Anbennar 1623, the base game's 1795 and 1745 saves and 30 days from Meiou and Taxes 3.0 1512 (5 Dec 2026) | 0.15–0.40 M / 0.09–0.32 M / 42–249 M / 0.68–15.8 M answers a run |
| `parfor_pool` (each index of a loop run exactly once) | A year of the base game 1719, Meiou and Taxes 1360, Anbennar 1444 and Ante Bellum 1444 (4 Dec 2026); 60 days of the base game 1470 and Ante Bellum 1597 (5 Dec 2026); 62 days of Meiou and Taxes 1570 (11 Dec 2026) | 8,430 / 23,468 / 36,284 / 22,949 loops; 5,281–5,408 / 4,534–5,893 loops a run; 5,404 loops |
| `province_flag_index` with `random_province` lists ([#314](https://github.com/happy-dwarf-team/bellows/pull/314)) | Meiou and Taxes 3.0, 1 January 1512 to 3 February 1513 | 47,341 walks, 13,373 of them lists |
| `save_compress` | Autosaves of the 1719 save | 10 members |
| `border_distance_scan` (four cells per country of each call) | A year of the base game 1719, Meiou and Taxes 1360, Anbennar 1444 and Ante Bellum 1444 (6 Dec 2026); 15 days of Anbennar 1444, Ante Bellum 1444 and the base game 1470 (9 Dec 2026) | 7.65 M / 7.80 M / 14.72 M / 19.22 M cells; 14.00 M / 18.96 M / 7.62 M cells |
| `threat_table` (every query) | The base game 1719 (184 days), Anbennar 1444 (425), Ante Bellum 1444 (365; the mod before its update of 10 December 2026) and Meiou and Taxes 3.0 1360 (366) (9-10 Dec 2026) | 11,807,917 / 872,409 / 303,116 / 1,093,150 answers |
| `stage_units` (every answer) | The base game 1719 (184 days), Anbennar 1444 (425), Ante Bellum 1444 (365; the mod after its update of 10 December 2026) and Meiou and Taxes 3.0 1360 (366) (10-11 Dec 2026) | 255,387,758 / 6,608,273 / 2,270,848 / 8,239,096 answers |

## AI ties and multiplayer

Bellows changes no rule. A single-player game can still take another course than without it,
for two reasons:

- **Ties.** When the AI chooses between options with exactly the same score, the game breaks the
  tie by where the two objects lie in memory. Bellows changes where objects lie (`mimalloc` and
  its own memory use), so such a tie can go the other way. Two computers without Bellows differ
  the same way.
- **Timing.** In some runs an AI command landed on the other side of the game's daily tick, also
  without Bellows.

| Date | Test | Result |
| --- | --- | --- |
| Not recorded | Speed 2, one save of 1444, `-seed`, the defaults of 1.2, 30 paired runs | 11 of 30 runs went another way with Bellows, 1 of 30 without (sign test, p = 0.002), each time at the same point of that save |
| 9 Nov 2026 | Speed 5, `-seed` and a lab plugin that breaks the known ties by a stable rule; the Russia save of 1719, 60 game days; 6 runs without Bellows, 2 with 1.4.1 at its defaults, 1 more without | The same random draws and commands, byte for byte, in every run |
| Up to 9 Nov 2026 | Multiplayer, Bellows on the host only (0.17.0, the code of 1.3.0, the defaults of 1.4), one save of 1444, speed 3, the game's usual out-of-sync check | 233, 231 and 203 game days, nothing reported. One extra random draw on the host was shown to trip the check within 2 game days |
| 15 Nov 2026 | Multiplayer, Bellows 2.0.0 with its defaults on both computers, a new game, `-hardoos` (all 140 checksums of the game state), two games on one computer | 14 months in sync |

In multiplayer the known ties are safe: the host's AI makes these choices and sends them to every
player as commands. Details: [bellows#79](https://github.com/happy-dwarf-team/bellows/issues/79)
and the [design notes](design.md#4-correctness-safeguards-d).
