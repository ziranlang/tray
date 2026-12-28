#!/bin/sh
set -eu
cd "$(dirname "$0")"
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HARMONY_DESKTOP_RECOVERY=0 WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=' WINEARCH=win64
work=$(mktemp -d "${TMPDIR:-/tmp}/tray-wine.XXXXXXXX")
export HOME="$work" WINEPREFIX="$work/prefix" XDG_RUNTIME_DIR="$work" XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
trap 'if [ -d "$WINEPREFIX" ]; then wineserver -k || true; wineserver -w || true; fi; find "$work" -depth -delete' EXIT
x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -Werror -I../../src -I../host -fsyntax-only windows.c
x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -Werror windows_test.c -o "$work/test.exe" -lshell32 -luser32
xvfb-run -a timeout 45 wine "$work/test.exe" "$@"
