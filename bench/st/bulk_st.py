"""Unpaced numbered ASCII lines on the main screen, not an animated TUI."""
import json
import os
import select
import time

from workload import ESC, HOME, RESET, at, put

MIB = 1 << 20
LINE = 128
COLOR = 0x11CB75
STAMP = HOME + ESC + b'48;2;17;203;117m ' + RESET
CLEAR = ESC + b'2J' + HOME


def record(i):
    prefix = b'%09d INFO path=src/main.c message=' % i
    return prefix + (b'large-output-' * 10)[:LINE-2-len(prefix)] + b'\r\n'


def child(sock, probe, cols, rows):
    total = int(os.environ['BENCH_BULK_MIB']) * MIB
    count = total // LINE
    if cols < LINE-2 or rows > count:
        raise RuntimeError('bulk scene needs a wide grid and more records than screen rows')
    # Formatting and allocation are deliberately outside the measured interval.
    blocks = [b''.join(record(i) for i in range(base, base+512))
              for base in range(1, count+1, 512)]
    put(ESC+b'?25l'+CLEAR)
    sock.send(b'armed'); assert sock.recv(8) == b'go'
    written = 0

    def read_keys():
        data = os.read(0, 128); stamp = time.monotonic_ns()
        for k in data:
            if k != ord('a'): raise RuntimeError('unexpected bulk input')
            sock.send(json.dumps(['key', stamp, written]).encode())

    if probe: os.set_blocking(1, False)
    for block in blocks:
        view = memoryview(block)
        while view:
            if probe:
                keys, writable, _ = select.select([0], [1], [])
                if keys: read_keys()
                if not writable: continue
            try: n = os.write(1, view)
            except BlockingIOError: continue
            written += n; view = view[n:]
    if probe: os.set_blocking(1, True)
    put(STAMP)  # after the last numbered line; start/finish are on the observer clock
    sock.send(json.dumps(['written', time.monotonic_ns(), written]).encode())
    while True:
        ready = select.select([sock, 0] if probe else [sock], [], [])[0]
        if 0 in ready: read_keys()
        if sock not in ready: continue
        cmd = sock.recv(16)
        if cmd == b'exit': return
        if cmd != b'reference': raise RuntimeError('unexpected bulk command')
        # Repaint independently, addressing rows instead of scrolling them.
        put(CLEAR + b''.join(at(y)+record(count-rows+1+y)[:-2] for y in range(1, rows)) + STAMP)
        sock.send(b'painted')


def measure(lib, fd, sock, start, mib, probe):
    deadline = start + max(30, 4*mib)
    next_key = start+.015; pending = done_ns = visible = None; keys = []
    while visible is None or pending is not None:
        now = time.monotonic()
        if now >= deadline: raise RuntimeError('bulk output or probe timed out')
        if probe and done_ns is None and pending is None and now >= next_key:
            pending = time.monotonic_ns(); lib.press(); next_key = now+.025
        if done_ns is not None and visible is None and lib.marker_pixel() == COLOR:
            visible = time.monotonic()
            if pending is None: break
        wait = .002 if done_ns else .1
        if probe and done_ns is None and pending is None:
            wait = min(wait, max(0, next_key-time.monotonic()))
        ready = select.select([fd, sock], [], [], wait)[0]
        if fd in ready: lib.changes()
        if sock in ready:
            kind, ns, offset = json.loads(sock.recv(128))
            if kind == 'written':
                if offset != mib*MIB: raise RuntimeError('wrong byte count')
                done_ns = ns
            elif kind == 'key' and pending is not None and ns >= pending:
                if 0 < offset < mib*MIB: keys.append((ns-pending)/1e6)
                pending = None
            else: raise RuntimeError('unexpected bulk acknowledgement')
    dt = visible-start
    if probe and not keys: raise RuntimeError('no key acknowledged during output; increase --bulk-mib')
    return dt, dict(bytes=mib*MIB, lines=mib*MIB//LINE, producer_frames=0,
                    actual_seconds=dt, mib_s=mib/dt, writer_seconds=done_ns/1e9-start,
                    bulk_key_ms=keys)
