"""Run under jt -e on an isolated X server (xdotool and xclip required)."""
import os
import re
import select
import subprocess as sp
import time
import tty


def mouse(*args):
    sp.run(['xdotool', *map(str, args)], check=True)


def move(col):
    return ['mousemove', '--window', os.environ['WINDOWID'], col*cw+cw//2, ch//2]


def input_bytes():
    data = b''
    while select.select([0], [], [], .1)[0]:
        data += os.read(0, 512)
    return data


def primary():
    return sp.check_output(['xclip', '-selection', 'primary', '-o'], timeout=2)


tty.setraw(0)
os.write(1, b'\x1b[HABCDEFGH\x1b[16t')
m = re.fullmatch(rb'\x1b\[6;(\d+);(\d+)t', input_bytes())
assert m, 'no cell size reply'
ch, cw = map(int, m.groups())
os.write(1, b'\x1b[?1002h\x1b[?1006h')
mouse('windowfocus', os.environ['WINDOWID'])
for early in (False, True):
    time.sleep(.65)  # not a double/triple click
    mouse(*move(1), 'keydown', 'Shift_L', 'mousedown', 1, *move(3))
    if early:
        mouse('keyup', 'Shift_L', *move(5), 'mouseup', 1)
    else:
        mouse('mouseup', 1, 'keyup', 'Shift_L')
    assert input_bytes() == b'', 'local drag leaked a mouse event into the PTY'
    assert primary() == (b'BCDEF' if early else b'BCD')

# A drag begun by the TUI must also finish there if Shift is pressed later.
mouse(*move(1), 'mousedown', 1, 'keydown', 'Shift_L', *move(4), 'mouseup', 1, 'keyup', 'Shift_L')
assert input_bytes() == b'\x1b[<0;2;1M\x1b[<36;5;1M\x1b[<4;5;1m'
assert primary() == b'BCDEF'
