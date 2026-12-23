#!/usr/bin/env python3
"""bsp_info.py - inspect a GoldSrc (Half-Life) BSP map file.

Prints the world bounds, an entity census (spawns, pickups, ladders,
doors, buttons) that Half-Life Advanced Bots uses for pathfinding,
and optionally dumps those entities as JSON.

Usage:
    python3 tools/bsp_info.py path/to/map.bsp
    python3 tools/bsp_info.py path/to/map.bsp --json > entities.json
    python3 tools/bsp_info.py path/to/map.bsp --only player,weapon_,ladder

Standard library only.  BSP format v30 (Half-Life / GoldSrc).
"""
import argparse
import collections
import json
import struct
import sys

# Lump indices in a GoldSrc BSP (idtech2-style ordering used by HL).
LUMP_ENTITIES = 0
LUMP_MODELS = 14
NUM_LUMPS = 15


def parse_bsp(path):
    with open(path, "rb") as fh:
        data = fh.read()
    if len(data) < 8 or data[0:4] != b"BSP\x1e":
        raise ValueError("not a GoldSrc BSP (bad header, expected 'BSP\\x1e')")
    (version,) = struct.unpack_from("<i", data, 4)
    lumps = []
    offset = 8
    for _ in range(NUM_LUMPS):
        (fileoff, filelen) = struct.unpack_from("<ii", data, offset)
        lumps.append((fileoff, filelen))
        offset += 8
    return data, version, lumps


def lump_bytes(data, lumps, index):
    off, length = lumps[index]
    return data[off:off + length]


def parse_entities(raw):
    text = raw.split(b"\x00")[0].decode("utf-8", "replace")
    entities = []
    current = None
    for line in text.splitlines():
        line = line.strip()
        if line == "{":
            current = {}
        elif line == "}":
            if current is not None:
                entities.append(current)
            current = None
        elif current is not None and line.startswith('"'):
            # "key" "value"
            parts = line.split('"')
            if len(parts) >= 4:
                current[parts[1]] = parts[3]
    return entities


def world_bounds(data, lumps):
    raw = lump_bytes(data, lumps, LUMP_MODELS)
    # dmodel_t: char name[64]; float mins[3]; float maxs[3]; ...
    if len(raw) < 64 + 24:
        return None
    mins = struct.unpack_from("<3f", raw, 64)
    maxs = struct.unpack_from("<3f", raw, 76)
    return mins, maxs


def summarise(entities):
    counts = collections.Counter()
    spawns, pickups, ladders, doors_buttons = [], [], [], []
    for ent in entities:
        cn = ent.get("classname", "(none)")
        counts[cn] += 1
        origin = ent.get("origin", "")
        rec = {"classname": cn, "origin": origin}
        for key in ("mins", "maxs", "model", "targetname", "spawnflags"):
            if key in ent:
                rec[key] = ent[key]
        if cn.startswith("info_player"):
            spawns.append(rec)
        elif cn.startswith(("weapon_", "ammo_", "item_")):
            pickups.append(rec)
        elif cn == "func_ladder":
            ladders.append(rec)
        elif cn.startswith(("func_door", "func_button", "func_train", "trigger_")):
            doors_buttons.append(rec)
    return counts, spawns, pickups, ladders, doors_buttons


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("bsp", help="path to a GoldSrc .bsp map file")
    ap.add_argument("--json", action="store_true",
                    help="dump entities as JSON instead of the human summary")
    ap.add_argument("--only", default="",
                    help="comma-separated substrings; only print matching entities in JSON mode")
    args = ap.parse_args(argv)

    try:
        data, version, lumps = parse_bsp(args.bsp)
    except (OSError, ValueError, struct.error) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    entities = parse_entities(lump_bytes(data, lumps, LUMP_ENTITIES))
    bounds = world_bounds(data, lumps)

    if args.json:
        keep = [s for s in args.only.split(",") if s]
        out = [e for e in entities
               if not keep or any(s in e.get("classname", "") for s in keep)]
        print(json.dumps(out, indent=1))
        return 0

    print(f"BSP: {args.bsp}")
    print(f"  version: {version}   size: {len(data)} bytes   entities: {len(entities)}")
    if bounds:
        mins, maxs = bounds
        print(f"  world bounds: mins={tuple(round(v,1) for v in mins)} maxs={tuple(round(v,1) for v in maxs)}")

    counts, spawns, pickups, ladders, doors = summarise(entities)

    interesting_prefixes = ("info_player", "weapon_", "ammo_", "item_", "func_ladder",
                            "func_door", "func_button", "func_train", "trigger_")
    print("\nEntity census (bot-relevant classes):")
    for cn in sorted(counts):
        if cn.startswith(interesting_prefixes) or cn == "worldspawn":
            print(f"  {counts[cn]:4d}  {cn}")

    def show(title, rows):
        print(f"\n{title} ({len(rows)}):")
        for r in rows[:40]:
            extra = ""
            if "mins" in r and "maxs" in r:
                extra = f" mins={r['mins']} maxs={r['maxs']}"
            print(f"  {r['classname']:28s} origin={r['origin'] or '-'}{extra}")
        if len(rows) > 40:
            print(f"  ... and {len(rows) - 40} more (use --json for all)")

    show("Player spawns", spawns)
    show("Pickups (weapons / ammo / items)", pickups)
    show("Ladders", ladders)
    show("Doors / buttons / trains / triggers", doors)
    print("\nNote: HLAB builds its navgraph from live engine traces at runtime;")
    print("this tool is for inspecting what a map contains (e.g. why a path")
    print("might need a jump, ladder or button).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
