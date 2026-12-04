"""Run inside jt -e on a private Xvfb; argument: swapped or classic."""
import os
import re
import select
import signal
import subprocess as sp
import sys
import termios
import time
import tty

from keys_st import load_layout


def keys(*args):
    sp.run(['xdotool', *map(str, args)], check=True, start_new_session=True)


def readpty():
    data = b''
    while select.select([0], [], [], .08)[0]:
        data += os.read(0, 4096)
    return data


def clipboard():
    return sp.check_output(['xclip', '-o', '-selection', 'clipboard'], timeout=2)


def chord(shift, key='c', hold=False):
    keys('keydown', 'Control_L', *(['keydown', 'Shift_L'] if shift else []), 'keydown', key)
    if hold:
        time.sleep(.65)
    if shift:
        keys('keyup', 'Shift_L')  # release after a modifier change
    keys('keyup', key, 'keyup', 'Control_L')


swap = sys.argv[1] == 'swapped'
w = os.environ['WINDOWID']
# The PTY starts before font lookup and before the window is mapped.
sp.run(['xdotool', 'search', '--sync', '--onlyvisible', '--pid', str(os.getppid())],
       stdout=sp.DEVNULL, timeout=5, check=True)
keys('windowfocus', w)
load_layout('us')
sp.run(['xclip', '-i', '-selection', 'clipboard'], input=b'foreign', stdout=sp.DEVNULL,
       stderr=sp.DEVNULL, check=True)
cooked = termios.tcgetattr(0)
tty.setraw(0)
os.write(1, b'\x1b[HABCDEFGH\x1b[16t')
m = re.fullmatch(rb'\x1b\[6;(\d+);(\d+)t', readpty()); assert m
h, cw = map(int, m.groups())
chord(not swap); assert readpty() == b'' and clipboard() == b'foreign'
time.sleep(.65)  # startup initializes the double/triple click timers
keys('mousemove', '--window', w, 1, h//2, 'mousedown', 1,
     'mousemove', '--window', w, 3*cw+1, h//2, 'mouseup', 1)
chord(not swap); data, copied = readpty(), clipboard()
assert (data, copied) == (b'', b'ABCD'), (data, copied)
chord(swap); assert readpty() == b'\x03'
# Clear the highlight, overwrite CLIPBOARD, then try copying again.
time.sleep(.65)
keys('mousemove', '--window', w, 10*cw, h//2, 'click', 1)
os.write(1, b'\x1b]52;c;TkVX\a'); time.sleep(.08)
chord(not swap); assert readpty() == b'' and clipboard() == b'NEW'

# An actual foreground process in cooked mode receives SIGINT from the PTY.
signals = []
signal.signal(signal.SIGINT, lambda signum, frame: signals.append(signum))
termios.tcsetattr(0, termios.TCSANOW, cooked)
chord(not swap); assert not signals
chord(swap); time.sleep(.1); assert signals == [signal.SIGINT], signals
tty.setraw(0)

# CLIPBOARD paste, literal Ctrl+V and bracketed paste follow the same swap.
chord(not swap, 'v'); assert readpty() == b'NEW'
chord(swap, 'v'); assert readpty() == b'\x16'
os.write(1, b'\x1b[?2004h')
chord(not swap, 'v'); assert readpty() == b'\x1b[200~NEW\x1b[201~'
os.write(1, b'\x1b[?2004l')

# Disambiguation + event types. Set the interval so repeats are deterministic.
sp.run(['xset', 'r', 'rate', '250', '15'], check=True)
os.write(1, b'\x1b[=3u')
for layout, key, code in [('us', 'c', 99), ('ru', 'Cyrillic_es', 1089), ('us(dvorak)', 'c', 99)]:
    load_layout(layout)
    chord(not swap, key, hold=True); assert readpty() == b'', layout
    chord(swap, key, hold=True)
    got = readpty(); prefix = rb'\x1b\[' + str(code).encode() + rb';5'
    assert re.fullmatch(prefix+b'u(?:'+prefix+b':2u)+'+prefix+b':3u', got), (layout, got)
for layout, key, code in [('us', 'v', 118), ('ru', 'Cyrillic_em', 1084), ('us(dvorak)', 'v', 118)]:
    load_layout(layout)
    chord(not swap, key); assert readpty() == b'NEW', layout
    chord(swap, key, hold=True)
    got = readpty(); prefix = rb'\x1b\[' + str(code).encode() + rb';5'
    assert re.fullmatch(prefix+b'u(?:'+prefix+b':2u)+'+prefix+b':3u', got), (layout, got)
load_layout('us')
os.write(1, b'\x1b[=31u')
# All-keys mode also reports modifiers. Compare copy with the modifiers alone.
for key, local_result, app_result in [('c', b'', b'\x1b[99;5u\x1b[99;5:3u'),
                                      ('v', b'NEW', b'\x1b[118;5u\x1b[118;5:3u')]:
    for local in (True, False):
        shift = not swap if local else swap
        down = ['keydown', 'Control_L'] + (['keydown', 'Shift_L'] if shift else [])
        up = (['keyup', 'Shift_L'] if shift else []) + ['keyup', 'Control_L']
        keys(*down); before = readpty(); keys(*up); after = readpty()
        keys(*down, 'keydown', key, 'keyup', key, *up)
        expected = local_result if local else app_result
        got = readpty(); assert got == before + expected + after, got
os.write(1, b'\x1b[=0u')
print('PASS', sys.argv[1], file=sys.stderr)
