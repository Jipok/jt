"""XTEST and PTY coverage for local URL gestures (no real opener)."""
import json
import os
import time
from pathlib import Path


def opener(env, tmp, cred):
    p = Path(tmp)
    p.chmod(0o755)
    log = p/'opened'
    log.touch(mode=0o600)
    if cred:
        os.chown(log, cred['user'], cred['group'])
    command = p/'xdg-open'
    command.write_text('#!/bin/sh\nprintf "%s\\n" "$#" "$1" >> "$BENCH_OPENED"\n')
    command.chmod(0o755)
    env.update(PATH=f'{p}:' + env['PATH'], BENCH_OPENED=str(log))
    return log


def check(lib, sock, log, grid, cw, ch):
    from Xlib import X, XK, Xcursorfont, display
    from Xlib.ext import xtest
    d = display.Display()
    d.xfixes_query_version()
    target = d.get_input_focus().focus
    root = d.screen().root
    ref = root.create_window(512, 0, 32, 32, 0, X.CopyFromParent, X.InputOutput, X.CopyFromParent)
    font = d.open_font('cursor')
    ref.map()

    def pointer():
        img = d.xfixes_get_cursor_image(target)
        return img.width, img.height, img.xhot, img.yhot, tuple(img.cursor_image)

    def reference(shape):
        ref.change_attributes(cursor=font.create_glyph_cursor(font, shape, shape+1, (0,)*3, (65535,)*3))
        ref.warp_pointer(12, 12)
        d.sync()
        return pointer()

    arrow, hand = (reference(shape) for shape in (Xcursorfont.left_ptr, Xcursorfont.hand2))
    ref.destroy()
    assert arrow != hand
    cols, rows = grid
    uri = 'https://example.invalid/a(b)?q=1;z=2&env=$HOME'
    assert 12 <= cols <= len(uri) and rows >= 5, 'use --width 180 --height 128'

    def capture(data=b'', action=None):
        sock.send(b'write:'+data)
        assert sock.recv(32) == b'listening'
        if action:
            action()
        return bytes.fromhex(json.loads(sock.recv(4096)))

    def move(c, r):
        target.warp_pointer(c*cw+cw//2, r*ch+ch//2)
        d.sync()

    def key(name, down):
        code = d.keysym_to_keycode(XK.string_to_keysym(name))
        xtest.fake_input(d, X.KeyPress if down else X.KeyRelease, code)
        d.sync()

    def button(n=1, down=None):
        for p in (True, False) if down is None else (down,):
            xtest.fake_input(d, X.ButtonPress if p else X.ButtonRelease, n)
        d.sync()

    def wait(fn):
        end = time.monotonic()+1
        while not fn():
            assert time.monotonic() < end, 'timed out waiting for link or frame'
            time.sleep(.004)

    opened = []
    def expect_open():
        opened.extend(['1', uri])
        wait(lambda: log.read_text().splitlines() == opened)

    try:
        assert capture(b'\x1b[?25l\x1b[H\x1b[4:3;58;2;220;10;40m('+uri.encode()+b').\x1b[0m\x1b[5n') == b'\x1b[0n'
        move(2, 1)
        wait(lambda: pointer() == arrow)
        assert capture(action=button) == b'' and not log.read_text()
        original = lib.screen_hash()
        key('Control_L', True)
        wait(lambda: pointer() == hand)
        assert lib.screen_hash() == original
        lib.changes()
        for c in (3, 4, 5, 4, 3):
            move(c, 1)
        time.sleep(.09)
        assert lib.changes() == 0 and pointer() == hand, 'hover repainted text or dropped the hand'
        move(3, rows-1)
        wait(lambda: pointer() == arrow)
        move(2, 1)
        wait(lambda: pointer() == hand)
        key('Control_L', False)
        wait(lambda: pointer() == arrow)
        key('Control_L', True)
        wait(lambda: pointer() == hand)
        assert capture(action=lambda: button(down=True)) == b''
        expect_open()  # The left button is still down.
        move(7, 1); button(down=False)
        key('Control_L', False)
        def drag():
            move(2, 1); button(down=True); move(7, 1); button(down=False)
        assert capture(action=drag) == b''
        assert capture(action=lambda: button(2)) == uri[cols-1+2:cols-1+8].encode()
        assert log.read_text().splitlines() == opened
        assert capture(b'\x1b[?1000;1006h\x1b[5n') == b'\x1b[0n'
        move(2, 1); key('Control_L', True)
        assert capture(action=button) == b'\x1b[<16;3;2M\x1b[<16;3;2m'
        assert pointer() == arrow and log.read_text().splitlines() == opened
        key('Shift_L', True)
        wait(lambda: pointer() == hand)
        assert capture(action=lambda: button(down=True)) == b''
        expect_open()
        key('Shift_L', False)
        assert capture(action=lambda: button(down=False)) == b''  # No stray release to the TUI.
        key('Control_L', False)
        assert capture(f'\x1b[?1000;1006l\x1b[{rows};1H\r\n\r\n\r\n\x1b[5n'.encode()) == b'\x1b[0n'
        button(4); move(2, 1); key('Control_L', True)
        wait(lambda: pointer() == hand)
        assert capture(action=button) == b''
        expect_open()
        key('Control_L', False)
        assert capture(b'\x1b[5n') == b'\x1b[0n', 'opener exit closed the PTY'
        return dict(opens=len(opened)//2, idle_damage=0)
    finally:
        d.close()
