#!/usr/bin/env bash
# build.sh - build packaging/addons/hlab/hlab_i386.so
#
# Prefers a native 32-bit g++ (Debian/Ubuntu: apt install g++-multilib).
# Falls back to Zig (https://ziglang.org) when present, including the
# pip wheel:  pip install ziglang && python3 -m ziglang cc ...
set -euo pipefail
cd "$(dirname "$0")"

can_gcc32() {
    local tmp
    tmp="$(mktemp -d)"
    printf 'int main(void){return 0;}\n' > "$tmp/t.c"
    if g++ -m32 "$tmp/t.c" -o "$tmp/t" >/dev/null 2>&1; then
        rm -rf "$tmp"
        return 0
    fi
    rm -rf "$tmp"
    return 1
}

if command -v g++ >/dev/null 2>&1 && can_gcc32; then
    echo "==> Building with system g++ -m32"
    exec make
elif command -v zig >/dev/null 2>&1; then
    echo "==> Building with zig cc (x86-linux-gnu)"
    exec make CXX="zig c++ -target x86-linux-gnu" M32=
elif python3 -c 'import ziglang' >/dev/null 2>&1; then
    ZIGBIN="$(python3 -c 'import ziglang, os; print(os.path.join(os.path.dirname(ziglang.__file__), "zig"))')"
    echo "==> Building with pip ziglang ($ZIGBIN)"
    exec make CXX="$ZIGBIN c++ -target x86-linux-gnu" M32=
else
    echo "error: no 32-bit C++ toolchain found." >&2
    echo "Install one of:" >&2
    echo "  Debian/Ubuntu: sudo apt install g++-multilib" >&2
    echo "  Zig:           pip install ziglang    # or download from https://ziglang.org" >&2
    exit 1
fi
