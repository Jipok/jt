# jt

Fast, low-footprint X11 terminal emulator in C/Xft, built on suckless [st](UPSTREAM.md).
Includes scrollback with resize reflow, box-drawing/undercurl rendering, and inline PNG previews in ~8k lines of C—without a fragile patch stack, OpenGL/GPU requirement, background daemon, or custom `terminfo`.

## Features

- **Low-latency rendering** — Event-driven frame pacing (RandR refresh rate, `DEC 2026` sync, dirty-span redraws, zero idle timers).
- **Layout-aware shortcuts** — Full Kitty Keyboard Protocol: physical shortcuts (`Ctrl+Q`, `Ctrl+[`) work across keyboard layouts.
- **Smart clipboard & mouse** — `Ctrl+C/V` copy/paste, `Ctrl+Shift+C/V` go to the application, plus remote `OSC 52`.
- **Live themes & per-output HiDPI** — Reload palettes across running windows via `xrdb -merge`; automatic RandR output `DPI` scaling.
- **Drop-in `st` & SSH compatibility** — Uses standard `TERM=xterm-256color`; installs alongside `st` while keeping `St.*` / `st-256color` class names.

<details>
<summary>All changes over upstream <code>st</code></summary>

**Startup & rendering**
- Early PTY spawn before `FcInit`
- XIM setup deferred past first frame
- Lazy bold/italic font loading
- RandR-paced frame scheduler (no 8–33 ms idle wait)
- `DEC 2026` synchronized updates
- Dirty-span partial redraws
- `XCopyArea` scroll blits
- Two-pass bg/ink draw (no clipped glyph overhangs)
- Zero timers at rest
- Removed `-l` serial mode and `scroll(1)` wrapper

**Scrollback, window & HiDPI**
- Main-screen scrollback (`historyrows`, wheel, `Shift+PgUp/PgDn`, `CSI 3 J`)
- Resize reflow (wrapped lines, wide glyphs, cursors, selection)
- Pixel-granular window sizing (`anysize`)
- Optional grid centering (`St.centergrid`)
- Zero default padding (`borderpx = 0`)
- Per-output RandR `DPI`, `Xft.dpi`, live `xrandr --dpi`
- Relative font zoom (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`)

**Keyboard & input**
- Full Kitty Keyboard Protocol (5 flags, mode stacks, cross-layout keys)
- Inline XIM preedit at cursor
- `Ctrl+Shift+U` inline hex Unicode input
- `Ctrl+C/V` copy/paste; `Ctrl+Shift+C/V` for applications (`St.ctrlCopy`)
- Normalized legacy navigation, function, and `Delete` (`CSI 3~`) keys

**Graphics, text & themes**
- Cell-aligned box drawing (light, heavy, double, rounded)
- Cell-aligned block and shade elements
- Neighbor-aware Braille (`2x4` grid vs. font spinner)
- 5 underline styles (`SGR 4:1`–`4:5`, including undercurl)
- Independent underline color (`SGR 58` / `59`)
- Font-scaled underline and strikethrough thickness
- Static Kitty Graphics PNG subset over PTY
- Live `xrdb -merge` reload with bundled `St.*` dark/light themes
- Dark/light preference queries and notifications (`CSI ? 996 n`, `DEC 2031`)
- Bold keeps foreground color (no bright shift)
- Automatic cursor contrast (including over solid blocks)
- Equal-color hidden text revealed while selected
- Cursor style and live blink config (`DECSCUSR`, `St.cursorshape`, `St.blinktimeout`)

**Desktop & compatibility**
- `OSC 52` clipboard writes (`PRIMARY` untouched)
- `Ctrl+Click` URL opening across soft wraps and scrollback
- Xdnd local file drops to single-quoted paths
- `Super+Shift+Enter` (`newterm`) in foreground shell `cwd`
- Mouse drag kept with initial press recipient
- Standard `XC_left_ptr` mouse cursor
- `XTWINOPS` size reports (`CSI 14/16/18 t`) and title stack (`CSI 22/23 t`)
- Semicolons preserved in OSC window/icon titles
- System `TERM=xterm-256color` (no custom `terminfo`)
- Single tracked `config.h` and coexisting `jt` install

</details>

## Build & Install

```sh
make
sudo make install    # installs to /usr/local by default (override with PREFIX=/usr)
```

<details>
<summary>Build dependencies (Void, Debian/Ubuntu, Arch)</summary>

```sh
# Void Linux
sudo xbps-install -S base-devel pkg-config libX11-devel libXft-devel \
    libXrender-devel libXrandr-devel fontconfig-devel freetype-devel \
    libxkbcommon-devel libpng-devel

# Debian / Ubuntu
sudo apt install build-essential pkg-config libx11-dev libxft-dev \
    libxrender-dev libxrandr-dev libfontconfig-dev libfreetype-dev \
    libxkbcommon-dev libpng-dev

# Arch Linux
sudo pacman -S --needed base-devel pkgconf libx11 libxft libxrender \
    libxrandr fontconfig freetype2 libxkbcommon libpng
```

</details>

## Shortcuts

| Input | Action |
| :--- | :--- |
| `Ctrl+C` | Copy selection to `CLIPBOARD` (no-op if nothing is selected) |
| `Ctrl+Shift+C` | Send `Ctrl+C` (`^C` / `SIGINT`) to the foreground program |
| `Ctrl+V` | Paste from `CLIPBOARD` |
| `Ctrl+Shift+V` | Send `Ctrl+V` to the foreground program |
| `Middle click` / `Ctrl+Shift+Y` / `Shift+Insert` | Paste from `PRIMARY` selection |
| `Alt + drag` | Rectangular selection |
| `Wheel` while dragging a selection | Scroll history and extend the selection |
| `Wheel` / `Shift+PageUp`, `Shift+PageDown` | Scroll history (`Shift+Wheel` when an app captures the mouse) |
| `Ctrl+=` / `Ctrl+-` / `Ctrl+0` | Zoom font in / out / reset |
| `Super+Shift+Enter` | New `jt` window in the foreground shell's working directory (Linux) |
| `Ctrl+Click` (`Ctrl+Shift+Click` in mouse mode) | Open visible `http(s)://` URL via `xdg-open` |
| `Ctrl+Shift+U` | Inline hex Unicode input (`Enter` commits, `Esc` cancels) |
| `Drop files` (Xdnd) | Paste single-quoted local file paths |

## Configuration

```xresources
! ~/.Xresources
St.font: monospace:size=12
St.historyrows: 5000
St.ctrlCopy: 1
St.borderpx: 4
```

Apply changes or switch bundled themes live across running windows without restarting shells:

```sh
xrdb -merge ~/.Xresources
xrdb -merge /usr/local/share/jt/themes/light.Xresources
xrdb -merge /usr/local/share/jt/themes/dark.Xresources
```

| Resource | Default | Scope | Description |
| :--- | :--- | :--- | :--- |
| `foreground`, `background`, `cursorColor`, `color0`–`color15` | `#d8d8d8` / `#181818` | **Live** | Palette colors (`CSI ? 996 n` & `DEC 2031` notify apps) |
| `blinktimeout` | `0` | **Live** | Blink interval in ms (`0` disables text and cursor blinking) |
| `font` | `monospace:size=11.25` | New window | Fontconfig pattern (`-f` overrides) |
| `historyrows` | `2000` | New window | Main-screen scrollback lines (`0` disables) |
| `ctrlCopy` | `1` | New window | `1`: `Ctrl+C/V` copy/paste; `0`: classic `st` bindings |
| `borderpx` | `0` | New window | Window padding in pixels (`0`–`256`) |
| `centergrid` | `0` | New window | `1`: center spare sub-cell pixels |
| `cursorshape` | `2` | New window | `1`/`2` block, `3`/`4` underline, `5`/`6` bar (odd blinks) |
| `cwscale`, `chscale` | `1.0` | New window | Cell width / height multipliers (`0.25`–`4.0`) |

- **DPI priority:** RandR output `DPI` property (e.g. `xrandr --output eDP-1 --set DPI 192`) -> explicit `Xft.dpi` (for point sizes) -> global screen DPI (`xrandr --dpi`, live).
- **Frame cap:** Active RandR mode by default (60 Hz fallback), or override via `ST_FRAME_HZ=120`.
- Build-time defaults and key bindings live in `config.h`.

## Inline PNG Previews

TUI feeds can upload static PNGs over the PTY (including over SSH), place or crop slices by ID while scrolling, and delete them cleanly.

<details>
<summary>Supported Kitty Graphics APC subset & limits</summary>

Commands are sent between `ESC _ G` and `ESC \`:

```text
a=t,t=d,f=100,i=42,m=1;<first base64 chunk>
m=0;<last base64 chunk>
a=p,i=42,p=1,C=1,c=24,r=8
a=p,i=42,p=1,C=1,y=80,h=160,c=24,r=4
a=d,d=I,i=42
```

- **Upload & probe:** Direct PNG (`t=d`, `f=100`) in <=4096-byte base64 chunks (`a=t` or `a=T`), nonzero `i=`, one upload at a time. Probe via `a=q,t=d,f=100,i=42` with a tiny valid PNG (`q=2` suppresses replies).
- **Place & delete:** Position cursor at target top-left cell before `a=p`. Reusing `(i, p)` replaces the placement; `x`/`y`/`w`/`h` crop source pixels, `c`/`r` set cell span, `C=1` keeps cursor put. `d=i`/`d=a` hide placements; `d=I`/`d=A` also free unused image data.
- **Limits (per screen, main/alt independent):** 256 images, 512 placements, 64 MiB decoded pixels; max 16 MiB PNG, 8192 px/side, 8 Mi pixels/image. No Sixel, `U=1` placeholders, raw RGB, `t=f`/`t=s`, or animation.

</details>

## Notes & Testing

- **Scope:** Standalone X11 processes (`Xlib`/`Xft`/`Xrender`); use `tmux` or your WM for tabs and splits. Troubleshooting: [`FAQ`](FAQ), [`TODO`](TODO), `man jt`.
- **Tests:** `LC_ALL=C.UTF-8 make check-vt check-reflow` (headless VT/reflow suite); X11/PTY benchmarks in [`bench/st/README.md`](bench/st/README.md).
- **License:** MIT/X Consortium ([`LICENSE`](LICENSE)). Forked from suckless `st` `fdaadd5` ([`UPSTREAM.md`](UPSTREAM.md)), originally based on Aurélien Aptel's `bt`.
