# nx2-flow

> [!WARNING]
> **Experimental. Use it at your own risk.** No warranty: the authors take no responsibility for any damage or loss (console,
> card, saved data, account).

> [!IMPORTANT]
> **Use dumps of games you own, made by you.** No game, key or console file is part of this project, and none will be provided.

## What is different in this fork

- **Switch 1 (`0100...`) & hybrid "Switch 2 Edition" game support (`nnCompat`):** Runs Switch 1 titles and Switch 2 Edition games built on Switch 1 binaries that expect the Switch 1 `nvdrv` graphics service. Switch 2 has no `nvdrv` service and only loads Horizon's `nnCompat` translation layer (`nnCompatThin.nss`, `nnCompat.nss`, `opengl.nss`, `nnSdk.nss`) inside Switch 1 host processes—native Switch 2 (`0400...`) games do not include it.
  - **Host matching rule:**
    - **To run a Switch 1 / `nvdrv` build (`0100...`):** Hold **R** while starting an installed Switch 1 game—for example, launch over *Super Smash Bros. Ultimate* (a Switch 1 build) to play *Super Mario Bros. Wonder – Switch 2 Edition*, since both use `nvdrv` via `nnCompat`.
    - **To run a native Switch 2-only build (`0400...`):** Hold **R** while starting an installed Switch 2 game (which provides Switch 2 RAM/GPU budgets and native `nvservices`).
- **Requires patched `kaiHEN` for Switch 1 hosts:** Stock `kaiHEN` only intercepts R-launches on Switch 2 (`0400...`) titles. Starting homebrew over a Switch 1 (`0100...`) host requires a `kaiHEN` build with Switch 1 R-launch / auto-donor support (`switch1-auto-donor`).
- **Extracted Switch 1 game folders (`exefs/` + `romfs/`) *(untested)*:** Loads unpacked, unencrypted **Switch 1 (`0100...`)** game directories straight from `/nx2-flow/games/<folder>/` without packing into a `.nup` file (labeled `Switch 1 (extracted)` in the shelf). *Note: This should work, but it has not been tested on hardware yet.*
- **Memory & heap fixes:** Reports actual guest `Program` memory usage instead of a hardcoded 128 MB and clamps heap allocation on hosts with `0 MB` `SystemResourceSize`.

> [!NOTE]
> **Current status:** `Seedsow` recently caused a soft-brick on my system that required a reset, so I currently have no ability to test on hardware again. I will continue working on this repository once I get a *Civilization VII* game entry point. Ideally, it would be awesome if these changes get ported upstream into the main [`nx2-flow`](https://github.com/Olmectron/nx2-flow) repository, though that will require more testing and a bit more work before it can happen.

### What was tested & what we were working on before the reset

- ***Super Mario Bros. Wonder – Nintendo Switch 2 Edition* (`010015100b514000`) — Confirmed playable:** Boots and runs cleanly in-game (`6,900+` rendered frames and working SD save-data writes) via Horizon's `nnCompat` runtime, `768 MB` pool sizing, worker `.tdata` seeding, and `GSV` worker TIPC `0x77`/`0x78` → `0x75`/`0x76` (`RegisterMemory`/`UnregisterMemory`) translation.
- ***Pokémon Legends: Z-A* (`0100f43008c44000`) — In progress (fix built in `0.1.6-compat73`, awaiting test):** Reached the splash screen and full NVN/GPU setup after overriding `__cxa_thread_atexit`, then stalled on a worker-thread `tpidr_el0` collision (`main`'s `TLS_LE` guard at `[tp + 0xb0]` overlapping the game's `8 KB`-aligned `.bss` thread slot state at `+0xb0`). `0.1.6-compat73` shifts worker `tp` by `+0x400` inside the same `8 KB` page so `IsCurrentThread` stays intact while `.tdata`/`.tbss` no longer collide—ready for hardware testing once homebrew access returns.
- **Extracted Switch 1 game folders (`exefs/` + `romfs/`, e.g. *Super Mario Galaxy* `010099C022B96000`) — Built, awaiting test:** Added extracted folder discovery, icon/NACP/NPDM parsing, `"Switch 1 (extracted)"` shelf tags, accidental-delete protection, and direct SD `exefs/` + virtual `romfs/` loading across `nx2-flow.nro` and `nx2-game.nro` right before the console reset.

### Installing this fork's files

Download `nx2-flow-switch1-bundle.zip` from the [latest release](https://github.com/pecrow/nx2-flow/releases/latest) — it bundles this fork's `nx2-flow.nro`, `nx2-game.nro`, and the custom Switch 1-capable `kaiHEN` (`hen/main`).

1. **Back up your current files first** before overwriting anything (for example, copy them to a backup folder or rename with `.bak`):
   - SD card NROs: `/switch/nx2-flow/nx2-flow.nro` and `/switch/nx2-flow/nx2-game.nro`
   - SD card `kaiHEN`: `/kaihen/bin/hen/main` (and `/kaihen/bin/hen/exefs.nsp`, if present)
   - Launcher folder on PC/phone (if your launcher deploys `kaiHEN` on boot): `kaihen/hen/main`
2. **Replace both NROs on your SD card (`/switch/nx2-flow/`):**
   - Copy `sdcard/switch/nx2-flow/nx2-flow.nro` → `/switch/nx2-flow/nx2-flow.nro`
   - Copy `sdcard/switch/nx2-flow/nx2-game.nro` → `/switch/nx2-flow/nx2-game.nro`
3. **Replace `kaiHEN` (`hen/main`):**
   - **In your launcher's `kaiHEN` folder (recommended if your launcher stages `kaiHEN`):** Copy `kaihen/hen/main` from the ZIP to `kaihen/hen/main` inside your launcher's `kaihen/` directory so it stages the patched binary instead of overwriting it.
   - **Directly on the SD card:** Copy `kaihen/hen/main` from the ZIP to `/kaihen/bin/hen/main` on the SD card (if `/kaihen/bin/hen/exefs.nsp` exists, rename/back it up so `kaiHEN` rebuilds it from the new `main` on next boot).
4. **Boot and arm a Switch 1 host:** Hold **R** while launching an installed Switch 1 (`0100...`) game. On the very first R-launch, `kaiHEN` starts the game normally while building its Switch 1 donor (`/kaihen/bin/s1/default.nsp`); holding **R** on the second launch onward opens the homebrew menu.

---

A launcher for Switch 2 games kept as **NUP files** on the card: a shelf of your games, in the manner of WiiFlow, and a loader
that runs the one you pick straight from its NUP file. Nothing is built for each game on a computer.

![The shelf, on the console: seven cases with no cover yet](docs/shelf.jpg)

*The shelf as the console shows it (the style it starts with, of nine), with stand-in games that have neither a name nor a cover.*

**Work in progress.** It has been tried with few games and one setup (kaiHEN 20261117.1).

## The two programs

| folder | program | what it is | license |
|---|---|---|---|
| `menu/` | `nx2-flow.nro` (Switch 2) | The shelf: lists the NUP files of a folder with their covers or icons, each game's options (detailed log, mod set, slot of saved data, advanced settings), receives files from a computer. | GPL-2.0-or-later |
| `loader/` | `nx2-game.nro` (Switch 2) | The game loader: runs one NUP file. Started by the menu. | MIT (Zstandard's decoder in `third_party/`: BSD) |

The menu is built from the interface of [toronja](https://github.com/Olmectron/toronja), hence its license.
The loader is the runtime of [nx2-relink](https://github.com/Olmectron/nx2-relink) with no game built into it.

`docs/layout.md` says what is where on the card and how the programs talk to one another.

## On the card

The two programs, built, are in the [latest release](https://github.com/Olmectron/nx2-flow/releases/latest): unzip it onto the
card's root.

```
/switch/nx2-flow/nx2-flow.nro      the menu (what the homebrew menu shows)
/switch/nx2-flow/nx2-game.nro      the game loader
/nx2-flow/games/                   your NUP files (another folder can be picked in the menu)
/nx2-flow/covers/                  covers
/nx2-flow/<title id>/              one folder for each game: saved data, logs, mods, settings
```

Open the homebrew menu over a game (hold R while starting it), start **nx2-flow**, pick a game.

## A FAT32 card: a game in parts

A card formatted as FAT32 takes no file of 4 GB or more. Cut the NUP file in parts on the computer, with a tool you already
have, and copy the parts to `/nx2-flow/games/`: the menu shows them as one game and the loader reads them as the one file they
were. Nothing has to be joined again, and no special tool is needed.

| With | How | What it makes |
|---|---|---|
| 7-Zip (Windows) | in 7-Zip's own window: select the file, **File > Split file...**, size `4000M` | `Game.nup.001`, `Game.nup.002`, ... |
| `split` (Linux, macOS, Git Bash) | `split -b 4000m Game.nup Game.nup.` | `Game.nup.aa`, `Game.nup.ab`, ... |
| HJSplit and the like | Split, 4000 MB | `Game.nup.001`, `Game.nup.002`, ... |

What is taken for one game's parts: files that share a name and differ in a numbered ending, numbered one after the other
from 0 or 1.

```
Game.nup.001  Game.nup.002  ...      a number as the last ending (also .00, .0, .1)
Game.nup.part1  Game.nup.part2       "part" and a number
Game.nup.aa  Game.nup.ab  ...        letters, after ".nup"
Game.nu0  Game.nu1  ...              the ending's last letter made a number
Game.part1.nup  Game.001.nup         the number before the ending
Game/00  Game/01  ...                nameless parts in a folder of the game's own: the folder is the game
```

The parts may be of any size under 4 GB, and need not be of one size. They can be in the games folder itself or in a folder of
their own inside it; folders are looked into. A game whose part is missing isn't started: its log says which file is not
all there.

A file sent to the menu's own receiver (its Transfer screen) is cut the same way by the menu when the card can't take it
whole; `split=<MB>` in `/nx2-flow/menu.cfg` makes it cut every larger file in parts of that size.

## Your own cover

Any picture can be a game's cover: put it on the card, named by the game's title id.

```
/nx2-flow/covers/<title id>.jpg         the front only
/nx2-flow/covers/full/<title id>.jpg    the whole wrap: back, spine and front, left to right
```

- The title id is 16 hex digits: the name of the game's folder in `/nx2-flow/` (it is made the first time the game is started).
- `.jpg`, `.jpeg` or `.png`. With both a front and a wrap, the wrap is shown.
- The picture is fitted to the case, so its shape matters more than its size: a front is about 0.615 as wide as it is tall
  (500 × 813, say), a whole wrap about 1.3 times as wide as it is tall (1300 × 1000).
- A game with no cover stands as a case made of its own icon and name.

The menu's Transfer screen takes the file from a computer; `menu/README.md` has the other way to get covers (GameTDB).

## What to know

- **Which game the homebrew menu is started over matters.** To the console the running program is that game, and has what that
  game may have: its memory for graphics, its "system resource", the services it may open. The loader stands in for the services
  a game can run without (network, online data, amiibo and the like) and says so in the game's log; it can't for the rest. The
  surest host is the same game, and a Switch 2 game needs a Switch 2 game as its host (a Switch game's has too little memory).
  A user's table of what each host has is in [issue 5](https://github.com/Olmectron/nx2-flow/issues/5).
- **Not every game runs.** The console's loader service maps seven modules for one program. A game with more, or one that
  loads modules of its own as it runs, has the ones that allow it made into one by the loader; a game that still doesn't fit
  needs a port made for it with nx2-relink.
- **Updates and add-on content.** A NUP file that holds the game with its update and its add-on content is read as one: the
  update is laid over the game, and the add-on content is given to the game as the console would give it.
- **Mods.** A file put in the game's folder under `mods/`, at the path it has inside the game, is what the game gets in place of
  its own. More sets go in `modsets/<name>/`; the menu picks which is in use.
- **Slots of saved data.** Each slot is a folder of the game's own saved data; the menu makes, copies and picks them.
- **When a game ends badly**, its folder has `crash.txt`: the file to send with a report.

## Building

Each folder has its own README. In short: devkitPro (devkitA64), ounce-devkit (libounce) for the two programs, Python 3.10 or newer for the loader's build script.

## Contributing

Pull requests are welcome, for the menu and for the loader alike: both are this repository's own source. What helps one get in:

- Say what it was tried with (the game by its title id, the host, docked or handheld) and attach the lines of `log.txt` or
  `crash.txt` that show the before and the after.
- Keep to what the change is for. A change for one game runs in every other one too: say what it does to a game that
  doesn't need it.
- No game's file, key or console file in a pull request or an issue, and no link to one.

The loader's runtime (`loader/runtime`) is shared with [nx2-relink](https://github.com/Olmectron/nx2-relink): a fix made there is
brought here, and one made here may go there.
