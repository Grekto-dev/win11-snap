# Win11 Snap (`win11-snap@pedro`) — Ultralight Windows 11 Snap Layouts & Window Buttons for Cinnamon (X11)

A lightweight **Cinnamon Extension + native C11 X11 daemon (`win11-snapd`) + GTK3/GTK4 theme (`Mint-Y-Dark-Aqua-Win11`)** that brings authentic Windows 11 window snapping, Snap Layouts, Top Snap Bar, automatic Snap Assist, customizable Windows 11 keyboard shortcuts, and Windows 11 caption buttons to **Linux Mint (Cinnamon / Muffin / X11)** with near-zero resource usage.

---

## Features

1. **Cinnamon Extension (`win11-snap@pedro`):**
   - Automatically starts, reloads (`SIGUSR1`), and stops the native `win11-snapd` daemon when the extension is enabled or disabled in **System Settings → Extensions**.
   - Cleanly hands off Cinnamon's `edge-tiling` and `push-tile-*` shortcuts (backing up the user's original settings to `~/.config/win11-snap/cinnamon_backup.ini`) and restores native Cinnamon behavior immediately when disabled or uninstalled.
   - **Integrated Extension Settings UI:** click the **Configure (gear)** button on **Win11 Snap** inside Cinnamon Extensions Settings (or run `win11-snapd --settings`) to configure multitasking behavior, keyboard shortcuts with real-time system conflict detection, and language (**English** default / **Português (BR)**).

2. **Ultralight Native C11 Daemon (`win11-snapd`):**
   - Built directly on **Xlib + XInput2 (XI 2.2) + XRandR + XRender + Cairo** (no resident GTK/GLib toolkit in the daemon process).
   - **0.0% Idle CPU & < 1 MB PSS:** blocks in `poll(..., -1)` with `0` CPU ticks when idle and ~`959 kB` PSS (~`2.59 MB` PSS after full Snap Assist usage via server-side XRender thumbnail downscaling and `malloc_trim`).
   - **Maximize Button Hover & `Super + Z` Snap Layouts Popup:** hovering over any window's Maximize button (`450 ms`) or pressing `Super + Z` opens a 32-bit ARGB popup with **6 grid layouts** (`50/50`, `70/30`, `3 Columns`, `50% + 2 Quadrants`, `4 Quadrants`, `25/50/25`).
   - **Drag-to-Snap & Top Snap Bar:** dragging a window to screen edges or corners displays the frosted **Acrylic Phantom Zone Preview** (corners → quadrants; sides → halves); dragging to the top center opens the Windows 11 **Top Snap Bar** with all 6 layouts.
   - **Automatic Snap Assist:** after snapping a window (via popup, drag-and-drop, or keyboard shortcut), remaining empty zones display live window thumbnails on an Acrylic backdrop with a `#60CDFF` focus ring, full keyboard navigation (**Arrow keys + `Enter`**, `1..6`, `Esc`), mouse click selection, and per-card `×` close button.
   - **Snap groups:** windows placed together through Snap Assist form a Windows 11 snap group. The daemon records each group (windows and where they were placed) in `$XDG_RUNTIME_DIR/win11-snap-groups`; the Win11-Like Window List applet shows it as a *Grupo / Group* card in the taskbar thumbnails (click restores the whole group). Snapping a window on its own takes it out of its group.
   - A window drag is recognised only when the window under the pressed button moves *and* the pointer moved: a plain click on a title bar, or a pick in Snap Assist, never opens the snap preview or Snap Assist. With several monitors the window lands on the monitor whose preview was shown (where the pointer was), and Snap Assist opens on that same monitor.

3. **Windows 11 Titlebar Buttons (`Mint-Y-Dark-Aqua-Win11` & Custom CSD Overlay):**
   - Pixel-aligned `46×32 px` caption buttons with crisp `10×10` (`1 px` stroke) symbolic icons and `#C42B1C` Close hover for Muffin SSD, GTK3 CSD, and GTK4 windows.
   - **Universal caption-button discovery** for frameless/custom-titlebar apps (Electron, Chrome/Chromium, Qt, Flatpak, anything). The daemon never presumes where a window keeps its buttons; it only uses geometry that is
     1. **built** by the theme (Muffin SSD frames, GTK header bars),
     2. **declared** by the app through the `_WIN11_MAX_BUTTON(CARDINAL[4])` X11 window property (`x, y, w, h`), or
     3. **measured** on the window itself, per `WM_CLASS` and per state (maximized / normal):
        - *hover*: when the pointer rests on a button, the highlight the app paints gives its exact box;
        - *click*: a click followed by maximize / minimize / close proves which button it was (the only source for apps that paint no hover highlight);
        - *glyphs*: three evenly spaced glyphs in the title bar are used only as a hint for which box is which.
   - The Windows 11 button overlay (`decorate_custom_csd = true`) is painted **only over the three measured boxes, at their exact size**. A window that has not been measured gets no overlay and no hover popup yet (`Super + Z` and drag-to-snap always work); it is learned the first time the pointer rests on its buttons, or at once with `win11-snapd --probe-window`.
   - Measurements live in `~/.local/state/win11-snap/learned.conf` and correct themselves: they are re-checked against the title bar before every overlay, and dropped when clicks on the learned Maximize box stop maximizing.
   - `discovery = false` in `config.ini` restores the previous behaviour (guessed `[profile:<wm_class>]` / `[custom_csd]` geometry, `win11-snapd --learn-window`).

---

## Default Windows 11 Keyboard Shortcuts

All shortcuts are pre-filled with Windows 11 defaults and can be customized or cleared in the extension settings (with automatic conflict blocking against Cinnamon WM, media keys, custom shortcuts, and active X11 grabs):

| Action | Default Shortcut |
| :--- | :--- |
| Open / toggle Snap Layouts popup | `Super + Z` |
| Snap window Left / move quadrant left | `Super + Left` |
| Snap window Right / move quadrant right | `Super + Right` |
| Maximize / snap to upper quadrant | `Super + Up` |
| Restore / minimize / snap to lower quadrant | `Super + Down` |
| Snap window to Top Half | `Super + Alt + Up` |
| Snap window to Bottom Half | `Super + Alt + Down` |

---

## Installation

### Dependencies (Linux Mint / Ubuntu / Debian)
```bash
sudo apt install build-essential pkg-config libx11-dev libxi-dev libxrandr-dev libxrender-dev libcairo2-dev python3-gi gir1.2-gtk-3.0
```

### Build & Install Extension
```bash
./scripts/install.sh
```
This compiles `win11-snapd`, installs the `Mint-Y-Dark-Aqua-Win11` theme to `~/.themes/`, links the extension to `~/.local/share/cinnamon/extensions/win11-snap@pedro`, and enables it in Cinnamon.

### Uninstall
```bash
./scripts/uninstall.sh          # Restores original Cinnamon shortcuts, edge-tiling, and GTK theme
./scripts/uninstall.sh --purge  # Also removes ~/.config/win11-snap and extension spices config
```

---

## Command-Line Utilities (`win11-snapd`)

- `win11-snapd --settings` — opens the integrated Cinnamon Extension Settings page
- `win11-snapd --dump-windows` — lists open windows, their decoration kind (`SSD`, `GTK_CSD`, `CUSTOM_CSD`), where the geometry came from (theme / declared / measured / not measured yet), and `MAX_BTN_RECT`
- `win11-snapd --probe-window [--window <id>]` — measures the active window's own caption buttons right now (moves the pointer over its title bar for a few seconds) and stores the result
- `win11-snapd --dump-learned` — prints everything measured so far
- `win11-snapd --forget-learned [wm_class]` — forgets measured geometry (all, or one `WM_CLASS`) so it is measured again
- `win11-snapd --learn-window` — legacy 2-click calibrator that saves `[profile:<wm_class>]` to `~/.config/win11-snap/config.ini` (only used with `discovery = false`)
- `make test` — unit tests for the measurement logic (no X server needed)
- `win11-snapd --debug` — runs in foreground logging active window detection, hitboxes, shortcuts, and snap coordinates

---

## Measured Resource Usage (Linux Mint 22.3 / Cinnamon 6.6.9 / X11)

- **Idle CPU (continuous / 3 s sample in `poll`):** `0.000%` (`0` ticks, `1` thread)
- **Idle Memory:** `PSS = 959 kB` (`Pss_Anon = 684 kB`, `Private_Dirty = 684 kB`) / `RSS = 6.41 MB`
- **Post-Snap-Assist Memory (XRender downscale + `malloc_trim`):** `PSS = 2.59 MB` (`Pss_Anon = 1.52 MB`)
