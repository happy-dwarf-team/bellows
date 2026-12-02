# Bellows measurements

The lab's series behind the numbers in the [README](../README.md#measured) and on the
[plugin's page](https://anvil.happydwarf.dev/plugins/bellows/#tested-and-measured), with their
conditions, every run, the statistics and what was not measured. The method of each module is in
[design.md](design.md).

Every series ran on one lab machine with the original `eu4.exe`, in interleaved runs. Your times
will differ with your processor, your mods and your campaign.

## Start-up with 10 mods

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

## A big mod set: Anbennar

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

## A year at speed 5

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

## A year of Anbennar at speed 5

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

## Minimized at speed 5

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

## The checksum after the databases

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

## PhysFS lookups from listings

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

## Loading a save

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

## Bellows 1.6.0 against the game without it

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

## Measure your own

The **Benchmark** tab of Anvil Manager (`AnvilManager.exe` in the game folder) starts the game
again and again, with and without Bellows in turn. Each start quits by itself once the game is
ready, and nothing in your saves, mods or `anvil.toml` changes. The tab shows the median and spread
per setup, and any cold starts (after a reboot) separately. Bellows adds its module states and
counters to the report. You can send the report to the Anvil project, after seeing exactly what is
sent, or copy it into a
[performance report](https://github.com/happy-dwarf-team/bellows/issues/new?template=performance_report.yml).
Benchmark times run to `anvil-game.ready`, the end of start-up, so they are about 1.5 s longer than
the times above, which stop at `Running application`.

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
game's `-seed` option, which also runs the AI's daily work on one thread; the year timings on this
page ran without it, as a player's game does. In every case we traced, one AI command landed on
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
[design notes](design.md#4-correctness-safeguards-d).
