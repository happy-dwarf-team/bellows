# Bellows

[![build](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/happy-dwarf-team/bellows/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/happy-dwarf-team/bellows)](https://github.com/happy-dwarf-team/bellows/releases/latest)
[![Steam Workshop](https://img.shields.io/badge/Steam%20Workshop-Bellows-1b2838?logo=steam)](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170)
[![License: MIT](https://img.shields.io/github/license/happy-dwarf-team/bellows)](LICENSE)

**Faster Europa Universalis IV start-up, simulation and saves.** Bellows is an
[Anvil](https://github.com/happy-dwarf-team/anvil) plugin: the game reaches the main menu about
three times as fast and years pass sooner at speed 5, with no game file or rule changed.

**Install guide, settings and details: [anvil.happydwarf.dev/plugins/bellows](https://anvil.happydwarf.dev/plugins/bellows/).**

## What you get

- **A faster start:** about 13 s instead of 41 to the main menu with 10 mods, and 22 s instead of
  85 with Anbennar (warm starts).
- **Years pass sooner at speed 5:** the year 1720 in about 17 s instead of 27 with the default
  settings.
- **Faster loading and saving:** "Continue" of a 64.5 MB text save in about 9 s instead of 11, and
  compressed autosaves a little faster.
- **Much faster while minimized:** a single-player game at speed 5 with the window minimized took
  about 34 s instead of 83 for the year 1720 (24 s with the window visible).
- **The same game:** each module is written to give the game's own answers. Most also compare a
  sample of them with the game's code while you play, and after a difference go back to the game's
  code; a few were compared only in tests ([which](docs/design.md#4-correctness-safeguards-d)).
- **Nothing to set up:** one switch per feature in Anvil Manager, and a settings profile picked
  for your mods (for example Meiou and Taxes 3.0).

## Requirements

- EU4 1.37.5 (Steam) or 1.37.5.2 / 1.37.5.0 (GOG), Windows 64-bit.
- **Anvil 1.29 or newer** ([install](https://anvil.happydwarf.dev/docs/install/)), with its
  standard plugin `anvil-game`, which comes with Anvil.
- Anvil checks every game address Bellows uses against `eu4.exe`. On another build, or on any
  mismatch, it skips Bellows, writes the reason to `anvil/anvil.log`, and the game starts normally.

## Install

Install it one of these ways ([guide](https://anvil.happydwarf.dev/docs/install-plugins/)):

- **Anvil Manager:** click **Install** next to Bellows on the **Catalog** tab (**Remove** on the
  **Plugins** tab uninstalls it).
- **Steam Workshop:** subscribe to
  [Bellows](https://steamcommunity.com/sharedfiles/filedetails/?id=3823747170) and approve it
  (unsubscribe to uninstall).
- **By hand:** extract `bellows-windows-x64.zip` from the
  [latest release](https://github.com/happy-dwarf-team/bellows/releases/latest) into
  `<EU4>/anvil/plugins/` (checksum in `SHA256SUMS.txt`; delete the `bellows` folder to uninstall).

The first start on a new mod set learns which files it needs, so the full gain comes from the
second start. Updating from an older version or from EU4 Startup Boost: see
[Updating](https://anvil.happydwarf.dev/plugins/bellows/#updating-from-an-older-version).

## Limitations

- **The map redraws less often at speed 5** while you do nothing: about 16 instead of 22 times a
  second. A key press or click still gets a frame at once (`frame_pacing`).
- **A minimized game at speed 5 uses more processor:** about 1.15 cores instead of 0.5 while it
  runs, for the same work per game day (`never_throttle`). Paused, in the menu or with the window
  visible in front nothing changes; a window behind another one was not measured.
- **Online-service messages can arrive up to 500 ms later** in single player at speed 5
  (`pops_pacing`). Achievements, Workshop mods and multiplayer are not affected.
- **Up to 1 GB of extra memory** during start-up, at most a quarter of the free memory
  (`ram_prefetch_budget_mb`).
- **Files must not change while the game starts:** a file written into the game or mod folders
  during start-up may be missed until the next start
  ([for mod authors](https://anvil.happydwarf.dev/plugins/bellows/#for-mod-authors)).

## Measured

Medians of 3–6 interleaved runs per setup on one lab machine, original `eu4.exe`, Bellows with
default settings unless shown. Every run, the conditions and what was not measured:
[docs/measurements.md](docs/measurements.md).

| Series | Setup | Median |
| --- | --- | ---: |
| Warm start to the main menu, 10 mods | Anvil + anvil-game | 40.80 s |
| | + Bellows 0.19.0 | **12.76 s** |
| Warm start to the main menu, Anbennar | without Anvil | 85.32 s |
| | Anvil + anvil-game + Bellows 0.14.0 | **22.42 s** |
| The year 1720 at speed 5 | without Bellows | 27.27 s |
| | Bellows 1.3.0 with the defaults of 1.4 | **16.86 s** |
| The year from March 1821 at speed 5 | without Bellows | 34.05 s |
| | Bellows 1.3.0 with the defaults of 1.4 | **21.09 s** |
| The year 1445 of Anbennar at speed 5 | `frame_pacing = "off"` | 55.42 s |
| | `frame_pacing` on (default) | **48.42 s** |
| The year 1720 at speed 5, window minimized, the defaults of 1.4 | `never_throttle` off | 82.94 s |
| | `never_throttle` on (in both profiles since 3.0) | **34.37 s** |

Your times will differ with your processor, mods and campaign. The **Benchmark** tab of Anvil
Manager measures your own ([how](https://anvil.happydwarf.dev/plugins/bellows/#measure-your-own)).

## Help

- **Something wrong?** See [Troubleshooting](https://anvil.happydwarf.dev/plugins/bellows/#troubleshooting). To check whether a
  module causes it, turn it off under Bellows on the **Plugins** tab of Anvil Manager.
- **Report a problem** in a
  [bug report](https://github.com/happy-dwarf-team/bellows/issues/new?template=bug_report.yml) with
  `anvil/anvil.log` of that start, or ask first in `#help-and-bugs` on the team's
  [Discord server](https://discord.happydwarf.dev/) with the Bellows tag.
- **Every module and setting:** [Modules](https://anvil.happydwarf.dev/plugins/bellows/#modules) and [Settings](https://anvil.happydwarf.dev/plugins/bellows/#settings) on the plugin's page.

## Building

Visual Studio 2022 (or Build Tools) with the C++ workload, CMake ≥ 3.28 and Git (fetches mimalloc
3.5.3, toml++ 3.4.0 and the Anvil SDK):

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --component plugin --prefix dist
```

The SDK pin, game addresses, commit convention and releases are in
[CONTRIBUTING.md](CONTRIBUTING.md); the design is in [docs/design.md](docs/design.md) and the
Workshop publishing in [docs/workshop.md](docs/workshop.md).

## License

MIT, see [LICENSE](LICENSE). Bundles mimalloc (MIT, Microsoft), toml++ (MIT, Mark Gillard),
libdeflate (MIT, Eric Biggers and others) and zlib (zlib License, Jean-loup Gailly and Mark Adler);
their license texts are in the package's `third-party` folder. Bellows is an unofficial community project, not affiliated with or
endorsed by Paradox Interactive.
