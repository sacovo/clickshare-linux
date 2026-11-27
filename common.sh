# Shared helpers for the launchers; sourced, not run.

export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-clickshare}"

# The ClickShare app ships on the Button itself (it mounts as a CD labelled "ClickShare").
# Prefer that copy: it matches the Button's firmware.
find_clickshare_exe() {
    local candidate
    for candidate in "${CLICKSHARE_EXE:-}" \
                     /run/media/"$USER"/ClickShare*/ClickShare_for_Windows.exe \
                     /media/"$USER"/ClickShare*/ClickShare_for_Windows.exe \
                     "$HERE/ClickShare_for_Windows.exe"; do
        [ -n "$candidate" ] && [ -f "$candidate" ] && { echo "$candidate"; return; }
    done
    echo "ClickShare_for_Windows.exe not found. Plug in the Button (its CD must be mounted)," >&2
    echo "or set CLICKSHARE_EXE=/path/to/ClickShare_for_Windows.exe." >&2
    return 1
}

# Focused output on Hyprland/sway; empty elsewhere (callers then pick the first output).
focused_output() {
    if command -v hyprctl >/dev/null && hyprctl monitors -j >/dev/null 2>&1; then
        hyprctl monitors -j | python3 -c 'import json,sys; m=json.load(sys.stdin); print(next((o for o in m if o["focused"]), m[0])["name"])'
    elif command -v swaymsg >/dev/null && swaymsg -t get_outputs >/dev/null 2>&1; then
        swaymsg -t get_outputs -r | python3 -c 'import json,sys; m=json.load(sys.stdin); print(next((o for o in m if o["focused"]), m[0])["name"])'
    fi
}

# Pixel size of an output as "W H" on Hyprland/sway.
output_size() {
    if command -v hyprctl >/dev/null && hyprctl monitors -j >/dev/null 2>&1; then
        hyprctl monitors -j | python3 -c "import json,sys; o=next(o for o in json.load(sys.stdin) if o['name']=='$1'); print(o['width'], o['height'])"
    elif command -v swaymsg >/dev/null; then
        swaymsg -t get_outputs -r | python3 -c "import json,sys; o=next(o for o in json.load(sys.stdin) if o['name']=='$1'); print(o['current_mode']['width'], o['current_mode']['height'])"
    fi
}

ensure_wine_prefix() {
    [ -d "$WINEPREFIX/drive_c" ] && return
    echo "Creating Wine prefix $WINEPREFIX (first run only)..."
    WINEDEBUG=-all wineboot -i >/dev/null 2>&1
}

check_button_access() {
    local dev
    for dev in /sys/class/hidraw/hidraw*; do
        [ -e "$dev" ] || continue
        if grep -qi 'HID_ID=0003:00000600:000000CE' "$dev/device/uevent" 2>/dev/null; then
            [ -r "/dev/${dev##*/}" ] && [ -w "/dev/${dev##*/}" ] && return
            echo "No access to the Button's /dev/${dev##*/}; install the udev rule (see README.md)." >&2
            return 1
        fi
    done
    echo "ClickShare Button not detected; continuing anyway." >&2
}
