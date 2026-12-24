# Half-Life Advanced Bots (HLAB)

**Very advanced bots for Half-Life dedicated servers.** Real fake-client
players with their own perception, memory, tactics and personalities —
pathfinding generated from the map itself with the engine's own hull
traces, so routes are as accurate as the brushwork allows. Bot
intelligence (reaction time, aim, movement skill, tactics) is fully
controlled from server settings and can be changed live.

Target: **HLDS Linux, Protocol 48 — pre-Anniversary builds (4554+) are the primary target; verified in CI on 8684 and 10211**
— the current Steam Linux dedicated server. HLAB is a **Metamod plugin**
(`hlab_i386.so`, 32-bit), the same way PodBot/YaPB plug into GoldSrc
servers, so it runs alongside your existing Metamod/AMXX setup and does
not replace the game DLL.

```text
$ meta list
...
[ 5] HL Advanced Bots (HLAB)   RUN   - hlabs_i386.so v1.0.0
```

## Contents

- [Features](#features)
- [Requirements](#requirements)
- [Quick install (prebuilt)](#quick-install-prebuilt)
- [Standalone mod (no Metamod)](#standalone-mod-no-metamod)
- [Configuration](#configuration)
- [Server console commands](#server-console-commands)
- [How the pathfinding works](#how-the-pathfinding-works)
- [How bot intelligence works](#how-bot-intelligence-works)
- [Build from source](#build-from-source)
- [Tools](#tools)
- [Troubleshooting](#troubleshooting)
- [Known limitations](#known-limitations)
- [Project layout](#project-layout)
- [Development & tests](#development--tests)
- [Licence](#licence)

## Features

- **Real players.** Bots are genuine fake clients: they join with names
  and player models, spawn, pick up weapons, chat, and fight like
  humans — with reaction delays, capped turn rates, Gaussian aim error
  that settles onto targets, burst discipline, strafing, jumping,
  crouching, retreat-and-heal behaviour and occasional human mistakes.
- **Accurate automatic pathfinding.** On first load of each map, HLAB
  samples the playable space with player-hull traces (the same traces
  the engine uses for real movement), builds a waypoint graph with
  validated **walk / jump / fall / ladder / crouch-tunnel / water**
  edges, then runs A\* with path smoothing. The graph is cached per map
  (`addons/hlab/nav/<map>.nav`) and invalidated automatically if the
  BSP changes. No hand-made waypoint files, no bots running into walls
  that the pathfinder thinks are open.
- **Server-controlled intelligence.** One knob — `hlab_difficulty`
  (Recruit → Elite) or fine-grained `hlab_skill 0-100` — smoothly
  interpolates reaction time, aim error, FOV, hearing, burst control,
  strafing, grenade use, jump/crouch-jump skill, healing instinct and
  more. Change it live from the console/RCON; every bot adapts. Per-bot
  overrides (`hlab_botskill`) and per-bot personalities (aggression,
  caution, camping, favourite weapon) keep the server from feeling cloned.
- **Tactical combat AI.** Weapon-aware engagement ranges, gauss
  charge-and-release, crossbow zoom discipline, RPG self-damage
  avoidance, shotgun rushes, crowbar charges at close range, grenades
  lobbed at last-known positions around corners, strafe/jump/crouch
  combat dances, low-health retreats to health packs.
- **Perception & memory.** Bots only shoot what they can see (field of
  view + line-of-sight traces), react after a skill-based delay, hunt
  last-known positions, and investigate gunfire they hear within a
  skill-based hearing radius.
- **Quota & life-like joining.** Auto-fill bots with staggered join
  delays, keep slots reserved for humans, honour min/max bot counts,
  kick bots automatically when humans take their slots (quota mode).
- **Chat flavour.** Occasional spawn/kill/death lines from
  `addons/hlab/chat.txt` (built-in lines included), rate-limited and
  scaled by bot skill.

## Requirements

| Component | Detail |
|---|---|
| Half-Life Dedicated Server | Linux, Protocol 48 — **pre-Anniversary builds (4554+)**, via SteamCMD app 90 or the hlds-run archive |
| Metamod | [metamod-hl1](https://github.com/alliedmodders/metamod-hl1) (or metamod-p) for the plugin build — **or none at all**: the standalone mod variant below needs only a stock HLDS tree |
| Game | `valve` (Half-Life Deathmatch) is the primary target; the plugin loads on other GoldSrc mods but bot weapon knowledge is HLDM's arsenal |

## Quick install (prebuilt)

A ready-built `packaging/addons/hlab/hlab_i386.so` is included in this
repository. From your HLDS root:

```bash
# 1. Make sure Metamod is installed for your game dir, e.g. valve/addons/metamod/metamod_i386.so
#    (see https://github.com/alliedmodders/metamod-hl1/releases)

# 2. Run the installer (copies the plugin + configs, registers it in plugins.ini)
./packaging/install.sh /path/to/hlds valve

# 3. Optional but recommended: execute the HLAB config from server.cfg
#    -> add this line to valve/server.cfg:
#       exec addons/hlab/hlab.cfg
#    (HLAB also auto-execs it once at startup while hlab_autocfg 1.)
```

Start the server and check the console:

```bash
./hlds_run -game valve +map crossfire +maxplayers 16 -port 27015
```

```text
meta list      ->  HLAB should show as RUN
hlab_status    ->  bot settings + current roster
```

The first time each map loads you'll see
`[HLAB] building navgraph for <map> (one-time; cached afterwards)...`
— building takes roughly a second on typical DM maps. After that the
graph is loaded from `addons/hlab/nav/<map>.nav` instantly. If you
edit/replace a `.bsp`, its signature changes and the cache rebuilds
automatically.

## Standalone mod (no Metamod)

If you don't run Metamod, HLAB also ships as a self-contained GoldSrc
mod: an `hlab/` game folder, 1:1 like `valve/`, whose game DLL is a
small shim that loads Valve's original `hl_i386.so`, forwards its
whole `DLL_FUNCTIONS` table, and splices in the same bot hooks the
Metamod plugin uses. No Metamod, no `plugins.ini` - just the folder.

```bash
# after `make` (or use the prebuilt DLL in packaging/standalone/):
./packaging/install_standalone.sh /path/to/hlds

# then run from the HLDS root:
./hlds_run -game hlab +map crossfire
```

`liblist.gam` declares `gamedll_linux "dlls/hl_i386.so"` and
`fallback_dir "valve"`, so maps and assets still resolve from
`valve/`. Config assets (`hlab.cfg`, `names.txt`, `chat.txt`) live in
the mod folder root and are auto-exec'd exactly as with the plugin;
navgraphs cache to `hlab/nav/`. All `hlab_*` cvars and console
commands are identical.

**Drop-in variant:** `install_standalone.sh <HLDS> --dropin` puts
the shim at `valve/dlls/hl_i386.so` instead (the original is renamed
to `hl_i386.orig.so`) with the config assets in `valve/` - run with
`-game valve` as usual, no mod folder needed. The shim locates the
original via `$HLAB_ORIGDLL`, then `<gamedir>/dlls/hl_i386.orig.so`,
then `valve/dlls/hl_i386.so`.

Both modes preserve your edited config files on re-install unless
`--force` is given.

## Configuration

All settings are cvars — set them in `addons/hlab/hlab.cfg`, in
`server.cfg`, or live from the server console/RCON.

| Cvar | Default | Meaning |
|---|---|---|
| `hlab_enable` | `1` | Master switch. `0` kicks all bots and stops adding. |
| `hlab_difficulty` | `2` | Intelligence preset: `0` Recruit, `1` Easy, `2` Normal, `3` Hard, `4` Elite. |
| `hlab_skill` | `0` | Fine-grained intelligence 0–100. `0` = follow `hlab_difficulty`. Overrides the preset when > 0. |
| `hlab_botquota` | `-1` | Total players (humans+bots) to aim for. `-1` = autofill mode. |
| `hlab_minbots` | `0` | Minimum bots to keep. |
| `hlab_maxbots` | `10` | Maximum bots. |
| `hlab_autofill` | `1` | Keep `hlab_maxbots` bots on the server. |
| `hlab_join_delay` | `2.5` | Seconds between bot joins (natural staggered entry). |
| `hlab_reserve` | `2` | Slots always kept free for human players. |
| `hlab_chat` | `1` | Bot chat lines on/off. |
| `hlab_crowbar_throw` | `1` | Crowbar tosses: idle bots toss randomly; humans toss by right-clicking with the crowbar out. Thrown crowbars fly straight along the aim and damage on contact; a lethal hit is credited to the thrower. |
| `hlab_gargantua` | `1` | Gargantua event (on by default): a gargantua spawns on every map start at the helicopter/nuke anchor; set `0` for manual `hlab_garg` spawning only. While it lives, bots ignore each other and hunt it; the gargantua chases and attacks everyone. Like vanilla, bullets barely scratch it (99% resist) - RPGs, gauss/egon and explosives hurt; bots prefer those weapons while it's up. |
| `hlab_nav_autobuild` | `1` | Auto-build the navgraph on first map load. `0` = use `hlab_nav_rebuild`. |
| `hlab_autocfg` | `1` | Execute `addons/hlab/hlab.cfg` once at startup. |
| `hlab_debug` | `0` | Verbose logging (joins, nav builds, skill changes). |

Example — a 16-slot server that always has a mix of elites and rookies,
8 bots, 2 human slots reserved:

```cfg
hlab_difficulty 3
hlab_botquota 12
hlab_maxbots 10
hlab_reserve 2
hlab_join_delay 1.5
```

## Server console commands

| Command | Effect |
|---|---|
| `hlab_status` | Print settings, navgraph state and the bot roster. |
| `hlab_add [count] [skill0-100]` | Add bot(s) now, optionally with a skill override. |
| `hlab_kickbot <name\|slot>` | Kick one bot. |
| `hlab_killbots` | Kick all bots. |
| `hlab_setskill <0-100>` | Set `hlab_skill` live (0 = back to difficulty preset). |
| `hlab_botskill <name\|slot> <0-100>` | Per-bot intelligence override. |
| `hlab_nav_info` | Navgraph statistics for the current map. |
| `hlab_nav_rebuild` | Rebuild the navgraph for the current map from scratch. |
| `hlab_reload` | Re-exec `hlab.cfg`, reload names/chat banks. |
| `hlab_garg` | Spawn a gargantua at the map's helicopter/nuke anchor (crossfire's pad), validated onto a real walkable floor with headroom. Bots abandon each other and hunt it until it dies. |
| `get_pos <playername\|slot\|gargantua>` | Print a player's position: name, slot, bot/human, alive/dead state, origin `(x, y, z)`, view angles, health/armor. `get_pos gargantua` reports the boss. Name matching is case-insensitive and accepts a unique partial name; quote names containing spaces. Alias: `hlab_getpos`. |

In-game, players can type `hlab_status` / `hlab_help` in their console
for a short bot summary, and `get_pos <playername|slot>` (or just
`get_pos` for their own position) to look up any player's position.
Bot administration is server-console/RCON only.

## How the pathfinding works

1. **Sampling.** The map bounds (from `worldspawn`) are covered with a
   48-unit grid. Each column is probed from above with hull traces
   — *all* floor levels in the column are found (multi-storey areas,
   underpasses), and each candidate floor must have a sane slope,
   headroom for a standing (or crouching) player, and must not be
   lava/slime/sky.
2. **Edge validation.** Every candidate edge is classified by actually
   tracing it: floor-level walks (steps ≤ ~18u), jump gaps and ledges
   (ballistic arc clearance), drops (clear flight path, priced by fall
   height), and crouch tunnels (standing fails, crouching fits).
   `func_ladder` entities become vertical ladder columns tied into the
   ground graph at top and bottom.
3. **Pruning.** Only the components connected to player spawns are
   kept, so unreachable voids never enter the graph. Weapon/ammo/
   health spawns are snapped to their nearest node as *interest
   points*; camp spots are picked by farthest-point sampling.
4. **Runtime.** A\* search (octile-style Euclidean heuristic, edge
   costs already include jump/fall/ladder penalties), then greedy
   string-pulling smoothing — never across jump/fall/ladder edges, so
   bots still jump at the right moment and climb ladders properly.
   Stuck bots jump/strafe out, press `+use` (buttons/doors), then
   blacklist the offending edge for a few seconds and replan.
5. **Caching.** The graph + interest points are written to
   `addons/hlab/nav/<map>.nav` keyed by a signature of the BSP file
   (size + content hash + map name). A changed map rebuilds itself.

## How bot intelligence works

`hlab_skill` (0–100) interpolates between five anchor presets. Some
anchor values:

| Preset (skill) | Reaction | Aim error | Turn rate | FOV | Hearing |
|---|---|---|---|---|---|
| Recruit (8) | 0.95 s | 5.2° | 130°/s | 75° | 380u |
| Easy (28) | 0.62 s | 3.4° | 200°/s | 95° | 650u |
| Normal (50) | 0.40 s | 2.1° | 300°/s | 120° | 950u |
| Hard (75) | 0.24 s | 1.25° | 420°/s | 150° | 1250u |
| Elite (95) | 0.15 s | 0.7° | 540°/s | 175° | 1500u |

On top of the server skill, every bot rolls a **personality**
(aggression, caution, camping, curiosity, aim style, favourite weapon,
±12 skill offset). Changing `hlab_difficulty`/`hlab_skill` updates all
live bots immediately; personalities stay stable for a bot's lifetime.

Goals are chosen by utility each decision tick: heal when hurt, grab a
better weapon, fetch ammo for the gun in hand, camp (cautious bots),
hunt a remembered contact, or roam. Combat movement and fire control
are weapon-specific (see *Features*).

## Build from source

You need a **32-bit** C++ toolchain (HLDS Linux is i386):

```bash
# Debian/Ubuntu
sudo apt install g++-multilib

./build.sh        # auto-detects g++ -m32, else falls back to Zig
# or explicitly:
make              # -> packaging/addons/hlab/hlab_i386.so
make test         # native unit tests for the core logic
```

No multilib handy? [Zig](https://ziglang.org) cross-compiles it fine:

```bash
make CXX="zig c++ -target x86-linux-gnu" M32=
# or via the pip wheel: pip install ziglang
```

Install into a server tree with `make install HLDS_DIR=/path/to/hlds GAME=valve`
(or `packaging/install.sh` directly with the prebuilt `.so`).

## Tools

- **`tools/bsp_info.py`** — inspect a GoldSrc map: world bounds, entity
  census (spawns, pickups, ladders, doors/buttons), with JSON output.
  Handy when wondering why a route needs a jump or a ladder.
  `python3 tools/bsp_info.py valve/maps/crossfire.bsp`

## Troubleshooting

| Symptom | Fix |
|---|---|
| `meta list` does not show HLAB | Metamod not loaded (`+exec addons/metamod/metamod.ini`?) or the `linux addons/hlab/hlab_i386.so` line missing in `<game>/addons/metamod/plugins.ini`. Check the server console for dlopen errors. |
| Bots never join | `hlab_enable 0`? Server full / `hlab_reserve` + `hlab_maxbots` leaving no slots? `hlab_status` prints the effective numbers. On a fresh map, joins start after the navgraph is ready (watch the console). |
| Bots too strong / too weak | `hlab_skill 25` … `hlab_skill 85`, or per-bot `hlab_botskill "Name" 40`. Changes apply live. |
| Bot stuck somewhere | It should recover alone (unstuck manoeuvres + replan). If a spot is reproducibly broken, run `hlab_debug 1`, then `hlab_nav_rebuild`. Please report the map + location. |
| Navgraph rebuild every map | The cache directory `addons/hlab/nav/` isn't writable, or the map `.bsp` is being replaced. Check console warnings (`could not write nav cache`). |
| Wrong models / errors about models | HLAB picks player models that exist in your game dir; exotic mods may only ship some. It falls back gracefully. |
| Config/names/nav-cache not found | Start HLDS from its root directory — HLAB resolves `addons/hlab/` and the game dir relative to the working directory, like the engine itself. |

## Known limitations

- **Deathmatch-focused.** Bot weapon knowledge is HLDM's. On
  `mp_teamplay` servers bots respect a `team` info key when present,
  but full HLDM teamplay model-splitting is not implemented yet —
  prefer FFA maps/settings.
- **Ammo is estimated.** A Metamod plugin cannot read a player's exact
  ammo, so bots track *believed* ammo (refreshed on pickups). Mostly
  invisible in play; occasionally a bot swaps weapon "early".
- **Satchels & tripmine** are not used tactically (they're carried, not
  planted); grenades are lobbed at last-known positions.
- **Teleporters / trigger-only areas** aren't pathfinding edges: areas
  reachable only by teleport triggers are pruned from the graph.
  Button-operated doors are handled heuristically (`+use` when stuck,
  then replan); touch-doors open as bots approach.
- **One map at a time**, obviously — the navgraph rebuilds on map
  change (fast from cache).
- Built with the vendored HL SDK headers (see `third_party/NOTICE`).
  The prebuilt `.so` in this repo was cross-built and unit-tested, but
  first live-server reports from the field are very welcome.

## Project layout

```text
src/
  h_export.cpp      GiveFnptrsToDll + freestanding operator new/delete
  meta_api.cpp      Metamod plugin interface (Meta_Query/Attach/Detach)
  dllapi.cpp        Game-DLL hooks (PreThink, ServerActivate, ...)
  engine_bot.cpp    Fake-client lifecycle, cvars/commands, engine
                    tracer, sense snapshots, quota manager, chat
  botbrain.h/.cpp   Perception memory, goals, combat, movement
  navbuilder.*      Navgraph generation from live hull traces
  navgraph.*        A* search, smoothing, cache serialisation
  skill.*           Difficulty presets/interpolation, personalities
  weapons.h         HLDM weapon knowledge table
  hlab_util.h       Vec/RNG/Angle helpers (STL-free)
tests/test_hlab.cpp Native unit tests (navgraph, builder, brain, skill)
tools/bsp_info.py   GoldSrc BSP inspector
packaging/          hlab.cfg, names.txt, chat.txt, installer, prebuilt .so
third_party/hlsdk/  Vendored Half-Life SDK headers (see NOTICE)
docs/ARCHITECTURE.md  Internal design notes
```

## Development & tests

```bash
make test    # builds + runs the native test suite (65 checks)
./build.sh   # builds the 32-bit plugin
```

The core (skill, navgraph, builder, brain) is engine-agnostic behind
small interfaces (`INavTracer`, `IBotWorld`), which is what lets the
test suite drive the full brain against synthetic worlds on any
machine. `hlab_debug 1` gives verbose server logging while developing.

## Releasing

Tag a version and GitHub Actions (`.github/workflows/build.yml`)
builds both variants with Zig, runs the test suite, sanity-checks
the binaries (ELF32 i386 + exports), and attaches
`hlab-metamod-<tag>.zip` / `hlab-standalone-<tag>.zip` to a GitHub
Release:

```bash
git tag v1.0.0 && git push origin v1.0.0
```

Non-tag pushes also build; the zips are then available as artifacts
on the workflow run page.

## Licence

MIT — see `LICENSE`. Vendored HL SDK headers under `third_party/` keep
their original Valve copyright/licence (see `third_party/NOTICE`).
Not affiliated with Valve. Half-Life is a trademark of Valve.
