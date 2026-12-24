# HLAB architecture

How the plugin is put together, and why. For user-facing docs see
`README.md`.

## Overview

```
 HLDS (builds 4554+, i386)
 └─ Metamod
     └─ HLAB plugin (hlab_i386.so)
         ├─ meta_api.cpp    Metamod ABI: Meta_Query/Attach/Detach
         ├─ dllapi.cpp      Game-DLL hooks (the engine-facing surface)
         ├─ engine_bot.cpp  Adapter: fake clients, cvars/commands,
         │                  traces, sense building, bot manager, chat
         ├─ botbrain.cpp    Brain: perception memory, goals, combat,
         │                  humanised movement      (engine-agnostic)
         ├─ navbuilder.cpp  Navgraph generation from hull traces
         │                  (engine-agnostic behind INavTracer)
         ├─ navgraph.cpp    A* + smoothing + .nav persistence
         ├─ skill.cpp       Difficulty presets + personalities
         └─ weapons.h       HLDM weapon data table
```

Everything engine-specific is funnelled through `engine_bot.cpp` and
the two interfaces `INavTracer` (builder) and `IBotWorld` (brain).
The brain and nav code never touch `edict_t`; they are unit-tested
natively against fakes (`tests/test_hlab.cpp`).

## Per-frame data flow

1. **Engine** calls `StartFrame` every frame; our hook thinks and
   drives each in-game bot from there (PODBot style - fake clients
   get no usercmds, and `PlayerPreThink` is mid-physics / skipped
   for fake clients on some builds).  Bots are put into the game
   at add time by calling the game DLL's `ClientConnect` +
   `ClientPutInServer` for the `CreateFakeClient` slot.
2. **Adapter** (`BuildSense`) snapshots the world for that bot:
   self state (origin/velocity/health/armour/weapon mask/viewmodel
   weapon/flags), other clients (with a staggered per-enemy LOS cache
   re-traced ≈8×/s), fresh gunfire *noise events* (firing-button
   edges scanned in `StartFrame`), nearby pickups with live
   taken-state, and ammo the bot just walked over.
3. **Brain** (`Bot::Think`) updates enemy memory (reaction timers,
   last-known positions, kill credit), picks/keeps a target, runs the
   goal utility at 3–8 Hz, chooses a weapon, then computes
   (view angles, forward/side move, buttons) every frame with
   turn-rate caps and Gaussian aim error.
4. **Adapter** (`ApplyCmd`) executes the command:
   `pfnRunPlayerMove` for movement/buttons (the classic fake-client
   control path), `pfnClientCommand` for weapon switches and `say`.

Server-level work (quota, noise scan, cvar reads) runs in
`StartFrame`, throttled to 2 Hz for the manager.

## Why a Metamod plugin (not a game-DLL mod)?

- Works on the *stock* HLDS servers (build 4554+) with any `valve` game DLL;
  server owners keep their existing setup (Metamod/AMXX).
- `pfnCreateFakeClient` + `pfnRunPlayerMove` are the proven GoldSrc
  bot API (PodBot/YaPB lineage).
- Trade-offs accepted: player ammo isn't readable (brain estimates
  it), and damage events have no hook (adapter infers damagers from
  health drops + firing/LOS state).

## Navgraph generation (the "very accurate" part)

`BuildNavGraph` samples a 48u grid over the worldspawn bounds. For
each column it probes *down* with a feet-level line trace, recording
every floor level (multi-storey!). A candidate node must have a floor
normal ≥ 0.55, headroom for a standing hull (or crouching, flagged),
and non-lethal contents. Neighbour edges are then **validated by
tracing the actual manoeuvre**:

| Manoeuvre | Validation |
|---|---|
| walk / stairs | sampled floor probes along the segment, ≤18u steps, headroom at each sample |
| jump gap / ledge | ballistic arc samples must be out of solid |
| fall | hull trace along the drop must be clear; cost grows ~ quadratically with height |
| crouch tunnel | standing fails, crouch fits → `EF_CROUCH` |
| ladder | `func_ladder` brush → column of nodes every 46u, tied to nearest ground nodes at both ends |

Only spawn-connected components survive pruning. Pickups snap to the
nearest node as interest points; camp spots come from farthest-point
sampling away from spawns.

Runtime pathfinding is A\* over this graph (binary heap, timestamped
scratch arrays, Euclidean heuristic — admissible because edge costs
≥ geometric distance), followed by string-pulling smoothing that
refuses to skip jump/fall/ladder points. Temporary edge blocks (from
stuck detection) expire after a few seconds and force detours.

The graph is serialised with the map signature (BSP size + FNV hash +
name) and rebuilt automatically when they diverge.

## Skill model

One scalar (0–100) drives everything. `hlab_difficulty` selects one of
five anchors (8/28/50/75/95); `hlab_skill` overrides with any value.
`SkillForScore` linearly interpolates a `SkillParams` bundle
(32 parameters: reaction, aim error/recovery, turn rate, FOV, hearing,
bursts, strafing, jump/crouch/grenade/charge skills, mistake rate,
tracking lag, camp durations, aggression/caution/chat modifiers,
weapon-switch delay, lead skill, retreat threshold, hearing memory,
repath skill). Each bot adds a fixed personality offset (±12) and
personality traits (aggression/caution/camping/curiosity/aim style/
favourite weapon) generated at join. Server changes are pushed into
live brains every manager tick.

## Coordinate conventions (a common GoldSrc footgun)

GoldSrc player `pev->origin` is at body *centre* (hull −36..+36,
`view_ofs.z` ≈ 17 standing). All HLAB world positions use origin
space; the tracer converts floor surfaces to `surface + 36`.
`BotSense::pos` is the origin, `eyePos = origin + view_ofs`.
Sidemove is positive-to-the-right (Quake convention), yaw increases
counter-clockwise, pitch positive = look down.

## Performance notes

- Decision ticks are staggered; LOS traces are budget-cached.
- A\* uses reusable scratch buffers (no allocation in the hot path).
- No STL/exceptions in the plugin (own `Vec<T>`, malloc-backed);
  the shipped `.so` needs only `libc`/`libm` at load time.
- Navgraph builds are the only spike: one-time per map (then cached),
  with counts logged (`hlab_nav_info`).

## Extending

- **New weapons**: add a `WeaponInfo` row + `kWidBits` mapping.
- **New goal behaviours**: extend `DecideGoal` utilities in
  `botbrain.cpp`; keep them behind `IBotWorld`.
- **Teamplay**: adapter-side team detection currently reads the
  `team` info key; HLDM model-based teams would slot into
  `BuildSense`'s enemy filter.
- **Waypoints overrides**: the `.nav` cache is a plain binary format
  (see `navgraph.cpp` `Save/Load`); tools can already read it back.

## Standalone shim variant (`src/shim_glue.cpp`)

The same `engine_bot.cpp` core also links into a Metamod-free game
DLL. The engine loads the shim as the game DLL (the `hlab` mod's
`dlls/hl_i386.so` via `liblist.gam` + `fallback_dir "valve"`, or
drop-in over `valve/dlls/hl_i386.so`); the shim `dlopen()`s Valve's
original DLL, forwards `GiveFnptrsToDll`, copies its
`DLL_FUNCTIONS` table verbatim, and overwrites the same ten entries
the Metamod glue hooks (`dllapi.cpp`), calling the originals through
the copied table. Original-DLL lookup order: `$HLAB_ORIGDLL`,
`<gamedir>/dlls/hl_i386.orig.so`, `valve/dlls/hl_i386.orig.so`,
`valve/dlls/hl_i386.so` (the gamedir's own `hl_i386.so` is never
tried - that would be the shim itself; a self-pointer check in
`TryLoadOriginal` guards this regardless). Loading/forwarding is
lazy and idempotent because the engine may call `GetEntityAPI2`
before or after `GiveFnptrsToDll`. `pfnOrigClientUserInfoChanged`
(section above) is wired to the original's table entry here, just as
the Metamod glue wires it from `gpGamedllFuncs`. Asset resolution
(`ResolveAddonDir`) probes `<gamedir>/names.txt` first, so the mod
folder layout (`hlab.cfg`, `names.txt`, `chat.txt`, `nav/`) works
unchanged; the metamod `addons/hlab/` layout remains the fallback.
