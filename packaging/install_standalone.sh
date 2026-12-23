#!/bin/sh
# install_standalone.sh - install the HLAB standalone mod (no Metamod).
#
# Usage:
#   packaging/install_standalone.sh <HLDS_DIR> [--dropin] [--force]
#
# Default mode copies the mod folder to <HLDS_DIR>/hlab/; run with:
#     ./hlds_run -game hlab +map crossfire
# The shim game DLL dlopen()s Valve's original valve/dlls/hl_i386.so
# and adds the bots, so a stock HLDS tree is all you need.
#
# --dropin mode instead puts the shim at valve/dlls/hl_i386.so (the
# original is renamed to hl_i386.orig.so) with config assets in
# valve/; run normally with -game valve.
#
# Existing hlab.cfg/names.txt/chat.txt are preserved unless --force.

set -eu

HLDS_DIR=""
MODE=standalone
FORCE=0
for arg in "$@"; do
	case "$arg" in
	--dropin) MODE=dropin ;;
	--force) FORCE=1 ;;
	-*) echo "unknown option: $arg" >&2; exit 1 ;;
	*)
		if [ -n "$HLDS_DIR" ]; then echo "unexpected argument: $arg" >&2; exit 1; fi
		HLDS_DIR="$arg" ;;
	esac
done

if [ -z "$HLDS_DIR" ]; then
	echo "usage: $0 <HLDS_DIR> [--dropin] [--force]" >&2
	exit 1
fi
if [ ! -d "$HLDS_DIR" ]; then
	echo "error: HLDS_DIR '$HLDS_DIR' is not a directory" >&2
	exit 1
fi
if [ ! -f "$HLDS_DIR/hlds_run" ]; then
	echo "warning: $HLDS_DIR/hlds_run not found - is this an HLDS tree?" >&2
fi

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC="$SCRIPT_DIR/standalone/hlab"
if [ ! -f "$SRC/dlls/hl_i386.so" ]; then
	echo "error: $SRC/dlls/hl_i386.so missing - build first (make standalone)" >&2
	exit 1
fi

copy_asset() {
	# copy_asset <srcfile> <dstdir>: preserve existing unless --force
	if [ -e "$2/$(basename "$1")" ] && [ "$FORCE" -ne 1 ]; then
		echo "preserved existing $2/$(basename "$1")"
	else
		cp -f "$1" "$2/"
		echo "installed $2/$(basename "$1")"
	fi
}

if [ "$MODE" = standalone ]; then
	ORIG="$HLDS_DIR/valve/dlls/hl_i386.so"
	if [ ! -f "$ORIG" ]; then
		echo "error: $ORIG not found." >&2
		echo "The standalone shim wraps Valve's original game DLL; install HLAB into a stock HLDS tree." >&2
		exit 1
	fi
	DEST="$HLDS_DIR/hlab"
	mkdir -p "$DEST/dlls"
	cp -f "$SRC/liblist.gam" "$DEST/"
	cp -f "$SRC/dlls/hl_i386.so" "$DEST/dlls/"
	for f in hlab.cfg names.txt chat.txt; do copy_asset "$SRC/$f" "$DEST"; done
	echo
	echo "HLAB standalone mod installed to $DEST"
	echo "Run from the HLDS root:  ./hlds_run -game hlab +map crossfire"
	echo "Config: $DEST/hlab.cfg (exec'd automatically on first frame)"

elif [ "$MODE" = dropin ]; then
	DLLDIR="$HLDS_DIR/valve/dlls"
	if [ ! -f "$DLLDIR/hl_i386.so" ]; then
		echo "error: $DLLDIR/hl_i386.so not found" >&2
		exit 1
	fi
	if [ -e "$DLLDIR/hl_i386.orig.so" ]; then
		echo "error: $DLLDIR/hl_i386.orig.so already exists." >&2
		echo "Drop-in mode looks already installed (or a manual rename is in place)." >&2
		echo "To undo: restore hl_i386.orig.so -> hl_i386.so." >&2
		exit 1
	fi
	mv "$DLLDIR/hl_i386.so" "$DLLDIR/hl_i386.orig.so"
	cp -f "$SRC/dlls/hl_i386.so" "$DLLDIR/hl_i386.so"
	for f in hlab.cfg names.txt chat.txt; do copy_asset "$SRC/$f" "$HLDS_DIR/valve"; done
	echo
	echo "HLAB drop-in shim installed (original kept as hl_i386.orig.so)"
	echo "Run as usual:  ./hlds_run -game valve +map crossfire"
	echo "Config: $HLDS_DIR/valve/hlab.cfg"
fi
