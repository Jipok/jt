# jt: end-to-end X11 + PTY benchmark

Screen-model regression tests (from repository root, no X server needed):

```sh
LC_ALL=C.UTF-8 make check-vt       # complete model regression suite
LC_ALL=C.UTF-8 make check-reflow   # only the reflow cases
```

These feed VT bytes to the real parser and check cursor, cells and copied text, not pixel hashes. They do not measure speed or require a special production binary.

The clean-upstream baseline is `../results/upstream-fdaadd5-n3-all-{glamor,xvfb}.jsonl` (19 scenarios, two repetitions per server). Files named `st-n3-all-*` are the older siduck reference, not jt. These measurements are local artifacts, not tracked release files. Older nine-scenario runs are not valid A/B peers for the full suite. Renderer-only measurements are **not** terminal measurements.

The same **unmodified terminal executable**, with its normal latency settings, runs an application in a real PTY on both servers. The `observe.c` helper is loaded into the Python observer, not into st. Requires Linux, local X11 with DAMAGE and XTEST, `xset`, Python 3, DejaVu Sans Mono. On the build host: pkg-config + x11, xtst, xdamage development headers. No Blend2D or SDL.

```sh
cd bench
make build/st-observe.so
# Timing only: fresh server, no whole-window readbacks; for Xorg pass --vt N.
python3 xserver.py xvfb --suite latency -- --binary ../jt --keys 40 --repeat 3
# Optional third timestamp: build a separate st from the same objects with two linker hooks.
make -C .. bench/build/st-flush-trace
python3 xserver.py xvfb --suite latency -- --binary build/st-flush-trace --trace-flush
# Run --verify-screen on a SEPARATE server invocation, not during latency measurements.
# Quick check before longer runs:
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes bars-120 input --seconds 1 --keys 5 --repeat 1
# Same workload/settings, two different X servers. Spare machine + unused VT only for Xorg.
python3 xserver.py xvfb --suite st -- --binary ../jt > st-software.jsonl
sudo python3 xserver.py xorg --vt 9 --suite st -- --binary ../jt > st-native.jsonl
python3 st/report_st.py st-native.jsonl st-software.jsonl
# Quiet shell after a completed build. Start each condition on a fresh X server;
# use a binary with local Shift+PageUp/Down scrollback. No alt screen.
for n in 0 4000; do python3 xserver.py xvfb --suite st -- --binary ../jt --history-lines "$n" --scenes history-input history-subcell history-drag --keys 32 --repeat 4 > "history-$n.jsonl"; done
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes history-anchor --history-lines 4000
# Flood the main screen (no alt buffer or frame pacing); use --verify-screen in a separate invocation.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes bulk-log bulk-input --bulk-mib 32 --repeat 3
# Actual CAVA is optional, not silently replaced by synthetic bars.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes cava-60 cava-120
# Producer --hz and terminal --frame-hz are independent. The suite pins the latter
# to 120 by default, recorded in JSON. To test normal auto selection / fallback:
python3 xserver.py xvfb --no-randr --suite st -- --binary ../jt --scenes cell-120 sync --frame-hz 0
# Full 19-case baseline including audio (on both Xorg and Xvfb):
python3 xserver.py xvfb --suite st -- --binary ../jt --real-cava --verify-screen --seconds 3 --repeat 2 --keys 40
# Protocol smoke, not a speed score: actual bytes from AD01 with both layout orders.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes keyboard --repeat 1
# URL gestures, wrapped URLs in history, mouse reporting and cursor images (python-xlib, XFIXES).
# The opener in this test records arguments instead of launching a browser.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes links --width 180 --height 128 --repeat 1
# Feature gate (new fork only): pixel hold, adjacent synchronized blocks, watchdog and DECRQM.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes sync --repeat 2
# Strict Kitty Keyboard: flags, actual repeat/release, modifiers and XIM text for ordinary keys.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes keyboard --require-kitty --repeat 2
# Real Neovim and tmux, without user config; also needs util-linux script.
# Set BENCH_NVIM to a specific Neovim binary if needed. Set BENCH_KITTEN to also test
# decoding the base key and using a physical Ctrl+D shortcut with only a Russian layout.
python3 xserver.py xvfb --suite st -- --binary ../jt --scenes keyboard-apps --repeat 2
# To compare two builds, repeat with the same server, settings and workload set:
python3 st/report_st.py --compare baseline.jsonl candidate.jsonl
```

On an existing isolated display use `DISPLAY=:N python3 st/run_st.py --binary /path/to/st --server-pid PID`. No compositor or other X clients in the reference tests. Use `--scenes`, `--hz` (chat and background scroll), `--seconds`, `--keys`, `--repeat`, `--seed`, `--width`, `--height`, `--font`. The two bar rates remain 60/120 independently of `--hz`. `BENCH_CLIENT_LIB` allows staging runtime libraries outside system directories. Run both servers serially. Do not compare results from a resized/obscured window or different fonts as a renderer regression. JSONL records executable SHA-256, actual grid and producer rates/byte counts: compare these as well as CPU.

* **Idle**: a focused shell-like prompt with default cursor and a blank alternate screen with hidden cursor. The writer sleeps; the observer does not poll during the timed idle period. These three-second controls in the reference data are not a power measurement or a precise sub-percent CPU reading. Use `--seconds 60` for longer idle measurements.
* **Chat**: colored fixed-width Latin/Cyrillic rows scroll between a fixed header and prompt. `chat-region` sends DECSTBM + bottom newline; `chat-diff` rewrites the changed rows with CUP/EL (the shape of an lterm viewport diff); `chat-full` rewrites the header, viewport and footer. Same intended text at a given simulated frame number. Synthetic harness workload, not a replay of a particular model session.
* **Bars**: 64 deterministic moving bars, full-screen alternate buffer, UTF-8 block glyphs, ANSI cursor positioning. Emit only cells gained/lost at the bar tips, with no frame sync escapes. Same height function against virtual time at both rates. Synthetic analogue of CAVA, no FFT/audio driver; not a substitute for actual CAVA output in bytes or FFT CPU.
* **Input**: XTEST injects one `a` at a time in the focused st window; PTY child reads it in raw mode and writes an alternating true-color marker. Wait for XDamage and verify the new pixel by `XGetImage`. One quiet variant and one with concurrent scrolling. Inter-key intervals are deterministically jittered. Includes X input + st + PTY + app echo + drawing + notification/readback, **not** keyboard hardware, compositor scan-out or panel refresh. Raw individual latencies kept, report gives pooled p50/p95. Observer CPU excluded; server-side overhead of pixel readback is included in latency trials.
* **Prefilled history**: history-* compares separate instances with the same visible build tail and quiet prompt. Every ninth archived record wraps; Shift+PageUp must expose a tagged record in the filled condition before sampling. No app animation during resize. Report input delivery and marker readback separately, CPU client/server, pre-trial client PSS and final resize -> visible corner probe. Anchor checks record both numbered line ID and viewport row after append and narrower width, not whether text was correctly reflowed. No whole-window readbacks. An absent scrollback is not a successful filled-history trial.
* **Bulk output**: preformatted 128-byte numbered ASCII records (including CRLF), sent in 64 KiB chunks. `bulk-log` blocks on PTY backpressure; `bulk-input` services stdin while writing nonblocking, measuring XTEST → application read only for keys received mid-payload. Throughput uses fixed payload bytes / time to the visible end marker, not producer write completion or number of redraws. `--verify-screen` compares the final viewport against a repaint of the expected numbered tail; it cannot validate evicted history.
* **Partial presentation**: compare `damage_pixels/elapsed` on the same geometry. For CAVA without frame IDs, `damage_bursts_hz` groups consecutive damage events by X-server timestamps (new group after >3 ms). This is an activity estimate at the tested 120 Hz, not unique frames; several rectangles can belong to one presentation. `cell-120` measures observed sequence IDs separately. The `sync` gate also clears a displayed marker inside an open update to test Expose restoration and moves the cursor between nonadjacent rows.
* **Damage and accounting**: st, X server, and producer CPU are separate (100% = one core); i915 render busy if available. The paced load includes a 55-ms drain. `damage_rects` counts rectangles, `damage_pixels` sums their areas **with overlap**, and `full_updates` counts full-window rectangles only. None is monitor FPS. Partial damage is accepted for input latency: sample the marker if damage covers its position. The `cell` test independently counts distinct producer IDs. Observer CPU is excluded; X readback overhead incurred by the server is included. No vsync/scan-out data.
* **Cell, 60 and 120 Hz**: exactly one cell changes to a unique frame ID encoded in RGB. Count distinct IDs actually read back from that cell; validate the final ID. This is an observer-side lower bound, not a guarantee that intermediate states reached a monitor. `--seconds` must fit the 16-bit ID range.
* **LLM stream**: re-emit a growing line including its previous prefix and occasionally scroll the message viewport. `input-stream` adds XTEST keys while the stream is running. This is deterministic, synthetic data, not a real conversation capture. `--verify-screen` compares the final incremental viewport with a full reference redraw after timing (chat and stream). No model access, private logs or real audio required.
* **Resize**: `resize-step` alternates half-size and full-size; `resize-subcell` issues changes within one cell width; `resize-drag` crosses columns and rows at a requested 60 Hz. The application uses SIGWINCH/PTY geometry and reflows on actual grid changes while its status line streams. Measure server resize request → PTY sees grid → correct pixel at the last cell. In the drag scenes, inject keys during movement. Validate the final screen against a full repaint. A same-grid resize doesn't have a PTY change latency. CPU figures include settling/validation in these short resize trials. Run on local private X with a fixed font. The observer reads base size (symmetric padding) and resize increments from `WM_NORMAL_HINTS`; cell size comes from PTY pixel dimensions and is checked against the increments (a one-pixel increment is valid for anysize). Initial PTY grid and final in-cell corner pixel must agree. Results record `wm_base`, `wm_increment` and `cell_px`; the same outer size is not necessarily the same PTY grid. Benchmark controls via a socket do not travel through the PTY.
* **Startup/PSS**: for 1, 2 and 8 **simultaneously live** independent windows (80×24), record launch → mapping and launch → verified colored output from a `/bin/sh` builtin; sum PSS across the clients. This is not a real-user shell rc benchmark. Idle CPU is summed across all live st processes and measured separately for X. Client PSS excludes the server/GPU. `--idle-seconds` controls the interval at each stack size; use 60 for sub-percent comparisons. Obscured background windows may be culled. This scenario intentionally uses 80×24 regardless of the main viewport.
* **Real CAVA**: optional `cava-60`, `cava-120`; install CAVA with FIFO/noncurses support or set `BENCH_CAVA` to the binary. Version 1.0.0 was used in the reference run. An inherited pipe via `/proc/self/fd` provides deterministic stereo PCM with a two-second cycle; stderr/exit failures fail the trial. `cava_cpu` is the real visualizer, `app_cpu` the PCM feeder. Internal CAVA frame counts are unavailable, so `producer_frames` is 0, not its displayed FPS.
* **Artifacts and checks**: `st-ab-baseline.jsonl` vs `st-ab-lowlatency.jsonl` compare unchanged st against the previously built 1/8-ms variant on native X. `st-n3-gates-{glamor,xvfb}.jsonl` use the final sub-cell drag endpoint (a new pixel width within the existing grid, not a repeated configure) and `--verify-screen`; use these for final-size settle checks. `st-keycheck.jsonl` records raw bytes for the same physical XKB `AD01` in `us,ru` and `ru,us`; report mode does not fail a legacy terminal for missing Kitty. Strict mode requires flags 1+4+8, Cyrillic + base `q`, Ctrl variant, modified Enter, and restoration of normal input. Only use on a disposable display; `xkbcomp` is required. No real keyboard, VT switch or user input needed by this check.
* **Reproduction**: the saved 19-case runs used `--repeat 2 --seconds 3 --keys 40 --idle-seconds 4` and the default scenes **plus** `cava-60 cava-120`. `--real-cava` appends those two names. Five short trials with `--verify-screen` and the resize reference checks are functional gates; tiny CPU differences from 3–4 s trials are not regression thresholds. `report_st.py --compare` rejects mismatched servers, scene sets, settings and grids; full-copy counts are not a candidate-backend FPS metric.
