# ClickShare Button on Linux

Present to a Barco ClickShare room from Linux with the USB **ClickShare Button**. Barco has
no Linux app, so this runs the Windows app under Wine and adds what Wine is missing:
screen capture on Wayland.

Tested on Arch Linux with Hyprland 0.56, Wine 11.22 and a Button with firmware 04.50.01.

## How it works

The Button connects over USB HID only, no network adapter. Wine passes HID devices through
just fine, so the Windows app finds the Button and connects through it without changes.
The problem is screen capture: on Wayland, Wine can't see your screen, so the room gets a
black picture.

ClickShare captures the screen with DXGI desktop duplication, which Wine doesn't implement.
This repo provides that function:

```
compositor ──ext-image-copy-capture──▶ ┐
            (capture/cs-capture)        ├─▶ /dev/shm/clickshare-frame-$UID ──▶ patched dxgi.dll ──▶ ClickShare (Wine) ◀─HID─▶ Button
portal ──PipeWire──────────────────────▶ ┘                                     (wine-dxgi-duplication.patch)
            (capture/cs-capture-pw)
```

- `capture/cs-capture` grabs a monitor through the standard Wayland screen-capture
  protocol (`ext-image-copy-capture-v1`). The compositor writes each frame straight into a
  shared-memory file, and frames only arrive when something on screen changes.
- `capture/cs-capture-pw` is the fallback for compositors without that protocol, such as
  GNOME and KDE. It goes through the desktop's screen-sharing dialog
  (xdg-desktop-portal ScreenCast) and receives frames over PipeWire, at the cost of one
  extra copy per frame. When the desktop supports it, the permission is remembered, so the
  dialog only appears the first time.
- `dxgi.dll` is Wine's own DXGI, patched so that desktop duplication hands ClickShare the
  newest frame from that file. The patch lives in `wine-dxgi-duplication.patch`. Without
  the capture helper running, the DLL behaves like stock Wine.

## Requirements

- **Wayland:** either a compositor with `ext-image-copy-capture-v1` (Hyprland; possibly
  other wlroots-based ones, untested), or a working screen-sharing portal: the same thing
  browsers use for screen sharing in video calls (GNOME, KDE, Hyprland, ...). The launcher
  picks automatically. The portal path was tested only through Hyprland's portal so far,
  not on GNOME or KDE themselves.
- **X11 sessions** don't need the capture part: Wine reads the screen itself there.
  `clickshare-native.sh` detects that and skips the helper.
- **Packages (Arch names):** `wine mingw-w64-gcc wayland wayland-protocols pipewire glib2 git python base-devel`.
  On Debian/Ubuntu, the capture helpers need `libwayland-dev wayland-protocols libpipewire-0.3-dev libglib2.0-dev`.
  Building the DLL runs Wine's `configure`, which needs Wine's usual build dependencies;
  `sudo apt build-dep wine` plus `mingw-w64` should cover it.
- The Windows app itself isn't in this repo. It's on the Button: plug it in and it mounts
  as a CD labelled `ClickShare`, and the launchers find it there.

## Setup

1. **Allow access to the Button.** By default only root can open its HID devices:
   ```sh
   sudo cp 70-clickshare.rules /etc/udev/rules.d/
   sudo udevadm control --reload && sudo udevadm trigger
   ```
2. **Build the capture helpers:**
   ```sh
   make -C capture
   ```
3. **Build the patched `dxgi.dll`.** This clones the Wine source matching your installed
   `wine --version` (about 500 MB), applies the patch and builds only DXGI:
   ```sh
   ./build-dxgi.sh
   ```
   Rerun it after every Wine upgrade. The DLL must match the installed Wine version.

## Usage

```sh
./clickshare-native.sh            # share the focused monitor (Hyprland/sway), else the first one
./clickshare-native.sh DP-1       # share a specific monitor (direct capture only)
```

On GNOME, KDE and other desktops without direct capture, the desktop's screen-sharing
dialog appears on start: pick the screen there.

Wait for "ClickShare running", then press the Button to start or stop sharing. Ctrl+C
stops everything. The first run creates a Wine prefix in `~/.wine-clickshare`.

Environment variables:

| Variable | Effect |
|---|---|
| `CLICKSHARE_CAPTURE=wayland\|portal` | Force direct capture or the portal (default `auto`: direct, else portal) |
| `CLICKSHARE_EXE` | Use this `ClickShare_for_Windows.exe` instead of the one on the Button |
| `WINEPREFIX` | Wine prefix to use (default `~/.wine-clickshare`) |
| `CLICKSHARE_WINE_DRIVER=wayland` | Use Wine's Wayland driver instead of XWayland |
| `WINEDEBUG`, `CLICKSHARE_LOG` | Wine debug channels and a log file, e.g. `WINEDEBUG=+dxgi CLICKSHARE_LOG=/tmp/cs.log` |

### Fallback: `clickshare-mirror.sh`

This is the first working version, with more delay and CPU load. It records the monitor
with `wf-recorder`, plays it fullscreen in a hidden Xvfb display with `mpv`, and runs
ClickShare on that display. It needs `wf-recorder mpv xorg-server-xvfb` and Hyprland or
sway. Use it if the native path doesn't work for you.

## Troubleshooting

- **Black screen in the room.** Run with `WINEDEBUG=+dxgi CLICKSHARE_LOG=/tmp/cs.log` and
  search the log for `DuplicateOutput1`. If it says `stub!`, Wine loaded its own
  `dxgi.dll`, not the patched one. The launcher copies the patched DLL into
  `$WINEPREFIX/drive_c/windows/syswow64/` on every start, because ClickShare (a Qt app)
  only loads system DLLs from there. The original is kept as `dxgi.dll.wine` next to it.
- **"No access to the Button"**: install the udev rule (see Setup), then replug the Button.
- **After a Wine upgrade** ClickShare may fail to start or go back to a black share.
  Rerun `./build-dxgi.sh`.
- **The portal asks every time** (Hyprland): its picker has an option to allow restoring
  the selection; tick it. The token is kept in `~/.local/state/clickshare/`.
- **Check capture on its own**: start `capture/cs-capture -f /tmp/f` (or `cs-capture-pw -f /tmp/f`), then run
  `capture/csfb-dump.py /tmp/f /tmp/f.png`. It prints the frame rate and saves a frame.
  `capture/test/dupltest.c` (`make -C capture/test`) exercises the DXGI side the way
  ClickShare does. Run it with `WINEDLLOVERRIDES=dxgi=n,b`, with `dxgi.dll` next to the
  exe and `WINE_DXGI_DUPLICATION_FILE` pointing at the frame file.

## Known limitations

- Only one monitor can be shared per run (pick it with the argument).
- Room audio through the Button isn't set up.
- Some delay remains. Much of it is probably ClickShare encoding the screen in software
  and the Button's wireless link, which happen on Windows too.

## Files

| Path | What |
|---|---|
| `clickshare-native.sh` | Main launcher |
| `clickshare-mirror.sh` | Fallback launcher (Xvfb mirror) |
| `common.sh` | Shared launcher helpers |
| `build-dxgi.sh` | Builds the patched `dxgi.dll` for the installed Wine version |
| `wine-dxgi-duplication.patch` | The Wine change (`dlls/dxgi`), LGPL like Wine |
| `capture/` | `cs-capture` (direct Wayland capture), `cs-capture-pw` (portal/PipeWire capture), `csfb.h` and `csfb-writer.h` (shared-memory layout), test tools |
| `70-clickshare.rules` | udev rule for access to the Button |
