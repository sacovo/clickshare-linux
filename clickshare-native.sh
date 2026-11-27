#!/usr/bin/env bash
# Run the Windows ClickShare app under Wine with native Wayland screen capture.
#
# ClickShare captures the screen via DXGI desktop duplication. A patched Wine
# dxgi.dll (built by build-dxgi.sh) implements that on top of a shared frame
# buffer which a capture helper (capture/cs-capture or cs-capture-pw) fills:
#
#   compositor --ext-image-copy-capture or portal/PipeWire--> /dev/shm/clickshare-frame --> dxgi.dll --> ClickShare (Wine) <-HID-> Button
#
# Usage: ./clickshare-native.sh [wayland-output]   (default: focused output on Hyprland/sway, else the first one)
# Capture uses ext-image-copy-capture (cs-capture) where the compositor has it, otherwise the
# xdg-desktop-portal ScreenCast/PipeWire path (cs-capture-pw); force one with
# CLICKSHARE_CAPTURE=wayland|portal. The portal picks the screen itself, ignoring the argument.
# Set CLICKSHARE_WINE_DRIVER=wayland to use Wine's Wayland driver instead of XWayland.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"
FRAME_FILE="/dev/shm/clickshare-frame-$UID"

EXE=$(find_clickshare_exe)
check_button_access
[ -f "$HERE/dxgi.dll" ] || { echo "Build the patched dxgi.dll first: ./build-dxgi.sh" >&2; exit 1; }

pids=()
cleanup() {
    trap - EXIT INT TERM
    wineserver -k 2>/dev/null || true
    kill "${pids[@]}" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

# Start a capture helper and wait until it publishes the frame file; fails if it exits first.
start_capture() {
    local timeout=$1 pid
    shift
    [ -x "$1" ] || { echo "Missing $1; build it with: make -C capture" >&2; return 1; }
    rm -f "$FRAME_FILE" # left over from a killed run
    "$@" -f "$FRAME_FILE" &
    pid=$!
    for _ in $(seq $((timeout * 10))); do
        [ -e "$FRAME_FILE" ] && { pids+=($pid); return 0; }
        kill -0 $pid 2>/dev/null || return 1
        sleep 0.1
    done
    kill $pid 2>/dev/null
    return 1
}

if [ -n "${WAYLAND_DISPLAY:-}" ]; then
    OUTPUT="${1:-$(focused_output)}"
    WLCAP=("$HERE/capture/cs-capture" ${OUTPUT:+-o "$OUTPUT"})
    PWCAP=("$HERE/capture/cs-capture-pw")
    case "${CLICKSHARE_CAPTURE:-auto}" in
    auto)
        # Direct capture where the compositor supports it (Hyprland, ...), else the
        # screen-sharing portal (GNOME, KDE, ...), which asks which screen to share.
        start_capture 5 "${WLCAP[@]}" 2>/dev/null || {
            echo "Using the screen-sharing portal; pick the screen to share in the dialog."
            start_capture 120 "${PWCAP[@]}"
        } ;;
    wayland) start_capture 5 "${WLCAP[@]}" ;;
    portal)
        echo "Pick the screen to share in the dialog."
        start_capture 120 "${PWCAP[@]}" ;;
    *) echo "CLICKSHARE_CAPTURE must be auto, wayland or portal" >&2; false ;;
    esac || { echo "Screen capture did not start (see errors above)." >&2; exit 1; }
else
    # Plain X11 session: Wine can read the screen itself and ClickShare falls back to that.
    echo "No Wayland session; ClickShare will capture through X11 directly."
fi

ensure_wine_prefix
if [ "${CLICKSHARE_WINE_DRIVER:-}" = wayland ]; then
    wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /d wayland /f >/dev/null 2>&1
else
    wine reg delete 'HKCU\Software\Wine\Drivers' /v Graphics /f >/dev/null 2>&1 || true
fi

# Qt restricts DLL loading to the system directory, so a dxgi.dll next to the exe is
# ignored. Install it into the prefix's 32-bit system dir instead (Wine updates restore
# the stock file, so do this on every start); the original is kept as dxgi.dll.wine.
SYSWOW64="$WINEPREFIX/drive_c/windows/syswow64"
[ -f "$SYSWOW64/dxgi.dll.wine" ] || cp "$SYSWOW64/dxgi.dll" "$SYSWOW64/dxgi.dll.wine"
cmp -s "$HERE/dxgi.dll" "$SYSWOW64/dxgi.dll" || cp "$HERE/dxgi.dll" "$SYSWOW64/dxgi.dll"

echo "ClickShare running - press the Button to share. Ctrl+C to stop."
# "n,b" makes Wine load the patched (native) dxgi.dll instead of its builtin one.
WINEDLLOVERRIDES="dxgi=n,b" WINE_DXGI_DUPLICATION_FILE="$FRAME_FILE" WINEDEBUG="${WINEDEBUG:--all}" \
    wine "$EXE" >"${CLICKSHARE_LOG:-/dev/null}" 2>&1
