#!/usr/bin/env bash
# Run the Windows ClickShare app under Wine on Hyprland/Wayland.
#
# Wine can't capture Wayland, so we mirror a Wayland output into a headless
# Xvfb display and run ClickShare there; its "Desktop 1" is then the mirror.
#
#   Hyprland output --wf-recorder--> h264 pipe --mpv--> Xvfb :N <-- ClickShare (Wine) <-HID-> Button
#
# Usage: ./clickshare-mirror.sh [wayland-output]   (default: focused output)
# Fallback for when clickshare-native.sh doesn't work. Needs Hyprland or sway (wf-recorder
# uses wlr-screencopy) plus wine, wf-recorder, mpv and Xvfb; more delay than the native path.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"
XDISP="${CLICKSHARE_DISPLAY:-:42}"
FPS="${CLICKSHARE_FPS:-30}"

EXE=$(find_clickshare_exe)
check_button_access
OUTPUT="${1:-$(focused_output)}"
[ -n "$OUTPUT" ] || { echo "Can't detect the output; pass its name as the first argument." >&2; exit 1; }
read -r W H < <(output_size "$OUTPUT")
[ -n "${H:-}" ] || { echo "Can't determine the size of output $OUTPUT." >&2; exit 1; }
echo "Mirroring $OUTPUT (${W}x${H}) into Xvfb $XDISP"
ensure_wine_prefix

pids=()
cleanup() {
    trap - EXIT INT TERM
    wineserver -k 2>/dev/null || true
    kill "${pids[@]}" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

Xvfb "$XDISP" -screen 0 "${W}x${H}x24" -nolisten tcp 2>/dev/null &
pids+=($!)
for _ in $(seq 50); do [ -e "/tmp/.X11-unix/X${XDISP#:}" ] && break; sleep 0.1; done

# Mirror the Wayland output into the X display (fullscreen, on top of ClickShare's own window).
wf-recorder -y -o "$OUTPUT" -r "$FPS" -c libx264 -p preset=ultrafast -p tune=zerolatency \
        -x yuv420p -m nut -f /dev/stdout 2>/dev/null |
    env -u WAYLAND_DISPLAY DISPLAY="$XDISP" mpv --really-quiet --profile=low-latency --untimed \
        --no-cache --no-border --geometry="${W}x${H}+0+0" --vo=x11 --video-sync=desync \
        --no-input-default-bindings --cursor-autohide=always --title=clickshare-mirror - &
pids+=($!)

# There's no window manager on the Xvfb display, so whichever window maps last wins.
# Keep the mirror above ClickShare's own windows so they never end up in the share.
python3 - "$XDISP" <<'EOF' &
import ctypes as C, ctypes.util, sys, time
X = C.cdll.LoadLibrary(ctypes.util.find_library("X11"))
X.XOpenDisplay.argtypes = [C.c_char_p]; X.XOpenDisplay.restype = C.c_void_p
X.XDefaultRootWindow.argtypes = [C.c_void_p]; X.XDefaultRootWindow.restype = C.c_ulong
X.XQueryTree.argtypes = [C.c_void_p, C.c_ulong, C.POINTER(C.c_ulong), C.POINTER(C.c_ulong),
                         C.POINTER(C.POINTER(C.c_ulong)), C.POINTER(C.c_uint)]
X.XFetchName.argtypes = [C.c_void_p, C.c_ulong, C.POINTER(C.c_void_p)]
X.XRaiseWindow.argtypes = [C.c_void_p, C.c_ulong]
X.XFlush.argtypes = [C.c_void_p]
X.XFree.argtypes = [C.c_void_p]
X.XWarpPointer.argtypes = [C.c_void_p, C.c_ulong, C.c_ulong] + [C.c_int] * 2 + [C.c_uint] * 2 + [C.c_int] * 2
d = X.XOpenDisplay(sys.argv[1].encode())
root = X.XDefaultRootWindow(d)
while True:
    # The Xvfb pointer would show up as a second cursor in the share (the real one
    # is already in the mirror), so park it in the bottom-right corner.
    X.XWarpPointer(d, 0, root, 0, 0, 0, 0, 100000, 100000)
    r, p, ch, n = C.c_ulong(), C.c_ulong(), C.POINTER(C.c_ulong)(), C.c_uint()
    if X.XQueryTree(d, root, C.byref(r), C.byref(p), C.byref(ch), C.byref(n)) and n.value:
        wins = [ch[i] for i in range(n.value)]
        X.XFree(ch)
        for w in wins:
            name = C.c_void_p()
            if not (X.XFetchName(d, w, C.byref(name)) and name.value):
                continue
            is_mirror = C.string_at(name.value) == b"clickshare-mirror"
            X.XFree(name)
            if is_mirror:
                if wins[-1] != w:
                    X.XRaiseWindow(d, w)
                    X.XFlush(d)
                break
    time.sleep(0.3)
EOF
pids+=($!)
sleep 2

echo "ClickShare running - press the Button to share. Ctrl+C to stop."
env -u WAYLAND_DISPLAY DISPLAY="$XDISP" WINEDEBUG="${WINEDEBUG:--all}" wine "$EXE" >"${CLICKSHARE_LOG:-/dev/null}" 2>&1
