#!/usr/bin/env bash
# install.sh - install HLAB into a Half-Life dedicated server tree.
#
# Usage: packaging/install.sh [HLDS_DIR] [GAME]
#   HLDS_DIR  server root containing hlds_run (default: current dir)
#   GAME      game directory, e.g. valve (default) or cstrike
#
# Safe to re-run: configs are only copied over if you pass --force,
# otherwise existing hlab.cfg/names.txt/chat.txt files are kept.
set -euo pipefail

HLDS_DIR="${1:-.}"
GAME="${2:-valve}"
FORCE=0
for arg in "$@"; do
    [ "$arg" = "--force" ] && FORCE=1
done

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
ADDONS_SRC="$SRC_DIR/addons"
DEST_ADDONS="$HLDS_DIR/$GAME/addons"
DEST_HLAB="$DEST_ADDONS/hlab"

echo "==> Installing HLAB into $HLDS_DIR/$GAME"

if [ ! -f "$HLDS_DIR/hlds_run" ] && [ ! -f "$HLDS_DIR/hlds.exe" ]; then
    echo "warning: $HLDS_DIR does not look like an HLDS root (no hlds_run/hlds.exe)." >&2
    echo "         Continuing anyway - pass the correct HLDS_DIR if this is wrong." >&2
fi

# --- Metamod prerequisite -------------------------------------------------
META_SO=""
for cand in \
    "$DEST_ADDONS/metamod/metamod_i386.so" \
    "$DEST_ADDONS/metamod/metamod.so" \
    "$DEST_ADDONS/metamod/dlls/metamod_i386.so" \
    "$DEST_ADDONS/metamod/dlls/metamod.so"; do
    [ -f "$cand" ] && META_SO="$cand" && break
done
if [ -z "$META_SO" ]; then
    echo "error: Metamod not found under $DEST_ADDONS/metamod/." >&2
    echo "       HLAB is a Metamod plugin and needs it." >&2
    echo "       Download Metamod (HL1) from:" >&2
    echo "         https://github.com/alliedmodders/metamod-hl1/releases" >&2
    echo "       extract it into $HLDS_DIR/$GAME/ (you should get" >&2
    echo "       addons/metamod/metamod_i386.so), then re-run this installer." >&2
    exit 1
fi
echo "    found Metamod: $META_SO"

mkdir -p "$DEST_HLAB/nav"

# --- Plugin binary (always refreshed) --------------------------------------
if [ -f "$ADDONS_SRC/hlab/hlab_i386.so" ]; then
    cp "$ADDONS_SRC/hlab/hlab_i386.so" "$DEST_HLAB/hlab_i386.so"
    echo "    installed hlab_i386.so"
else
    echo "warning: $ADDONS_SRC/hlab/hlab_i386.so missing - run ./build.sh first." >&2
fi

# --- Config assets (don't clobber server-owner edits) ----------------------
for f in hlab.cfg names.txt chat.txt; do
    if [ -f "$DEST_HLAB/$f" ] && [ "$FORCE" != "1" ]; then
        echo "    kept existing $f"
    else
        cp "$ADDONS_SRC/hlab/$f" "$DEST_HLAB/$f"
        echo "    installed $f"
    fi
done

# --- Register with Metamod --------------------------------------------------
PLUGINS_INI="$DEST_ADDONS/metamod/plugins.ini"
LINE="linux addons/hlab/hlab_i386.so"
mkdir -p "$(dirname "$PLUGINS_INI")"
touch "$PLUGINS_INI"
if grep -q "addons/hlab/hlab_i386.so" "$PLUGINS_INI"; then
    echo "    plugins.ini already registers HLAB"
else
    {
        echo "; HLAB - Half-Life Advanced Bots"
        echo "$LINE"
    } >> "$PLUGINS_INI"
    echo "    registered HLAB in plugins.ini"
fi

cat <<EOF

==> Done. Next steps:
  1. (Optional, recommended) add to $GAME/server.cfg:
         exec addons/hlab/hlab.cfg
     (HLAB also auto-execs it once at startup when hlab_autocfg 1.)
  2. Start the server, e.g.:
         ./hlds_run -game $GAME +map crossfire +maxplayers 16
  3. In the server console check:  meta list     (HLAB should be loaded)
                                   hlab_status   (bot settings + roster)
     The first time each map loads, HLAB builds a navgraph from the
     map geometry (a second or two), then caches it in
     addons/hlab/nav/<map>.nav for instant loads afterwards.

  Useful console commands:
     hlab_add [count] [skill0-100]   add bots
     hlab_setskill <0-100>           change bot intelligence live
     hlab_kickbot <name|slot>        remove one bot
     hlab_killbots                   remove all bots
     hlab_nav_info / hlab_nav_rebuild
EOF
