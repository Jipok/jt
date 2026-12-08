"""Run inside jt -e on a private Xvfb; exercises wheel/selection ownership."""
import os
import re
import select
import subprocess as sp
import sys
import time
import tty

assert os.getenv('BENCH_SERVER'), 'requires a dedicated X display'
w = os.environ['WINDOWID']
sp.run(['xdotool', 'search', '--sync', '--onlyvisible', '--pid', str(os.getppid())],
       stdout=sp.DEVNULL, timeout=5, check=True)


def keys(*args):
    sp.run(['xdotool', *map(str, args)], check=True, stdout=sp.DEVNULL, timeout=5)


def readpty():
    data = b''
    while select.select([0], [], [], .08)[0]:
        data += os.read(0, 4096)
    return data


def send(data):
    os.write(1, data)


def point(col, row):
    keys('mousemove', '--window', w, col*cw+cw//2, row*ch+ch//2)


def primary():
    return sp.check_output(['xclip', '-o', '-selection', 'primary'], timeout=3)


keys('windowfocus', w)
tty.setraw(0)
send(b'\x1b[16t\x1b[18t')
m = re.fullmatch(rb'\x1b\[6;(\d+);(\d+)t\x1b\[8;(\d+);(\d+)t', readpty())
assert m
ch, cw, rows, cols = map(int, m.groups())
assert rows >= 10 and cols >= 16
lines = [f'{i:03d} abcdefghijk'.encode() for i in range(rows+30)]


def reset(mouse=False, alt=False):
    send(b'\x1b[?1002l\x1b[?1006l\x1b[?1049l\x1b[3J\x1b[2J\x1b[H')
    if alt:
        send(b'\x1b[?1049h')
    send(b'\r\n'.join(lines))
    if mouse:
        send(b'\x1b[?1002h\x1b[?1006h')
    send(b'\x1b[6n')
    assert readpty() == f'\x1b[{rows};{len(lines[-1])+1}R'.encode()
    time.sleep(.65)  # Keep the new drag out of double/triple-click selection.


def expected(start, end, rectangle=False):
    (r0, c0), (r1, c1) = sorted((start, end))
    if rectangle:
        c0, c1 = sorted((c0, c1))
        return b'\n'.join(line[c0:c1+1] for line in lines[r0:r1+1])
    if r0 == r1:
        return lines[r0][c0:c1+1]
    return b'\n'.join([lines[r0][c0:]] + lines[r0+1:r1] + [lines[r1][:c1+1]])


# Move up/down through history while the pointer stays still. Include a drag
# owned locally in mouse mode after Shift is released, and Alt rectangles.
for mouse, rectangle, wheels in [
    (False, False, [4]), (False, False, [4, 4, 5]),
    (False, False, [5]), (False, False, [4]*12),
    (False, True, [4, 4]), (True, False, [4, 4, 5]),
    (True, True, [4]),
]:
    reset(mouse)
    if rectangle:
        keys('keydown', 'Alt_L')
    if mouse:
        keys('keydown', 'Shift_L')
    point(2, 8)
    keys('mousedown', 1)
    point(5, 5)
    if mouse:
        keys('keyup', 'Shift_L')
    offset = 0
    for button in wheels:
        keys('click', button)
        offset = min(30, max(0, offset + (3 if button == 4 else -3)))
    assert readpty() == b'', 'local wheel leaked to the application'
    want = expected((38, 2), (35-offset, 5), rectangle)
    # Copy before button release: the wheel itself must update the moving end,
    # not just the subsequent release/motion. Test runs with default ctrlCopy.
    if rectangle:
        keys('keyup', 'Alt_L')
    keys('keydown', 'Control_L', 'key', 'c', 'keyup', 'Control_L')
    copied = sp.check_output(['xclip', '-o', '-selection', 'clipboard'], timeout=3)
    assert copied == want, (mouse, rectangle, wheels, copied, want)
    if rectangle:
        keys('keydown', 'Alt_L')
    keys('mouseup', 1)
    if rectangle:
        keys('keyup', 'Alt_L')
    got = primary()
    assert got == want, (mouse, rectangle, wheels, got, want)
    assert readpty() == b''
    print('PASS local wheel', mouse, rectangle, wheels, file=sys.stderr)

# An application-owned drag stays with the application, including its wheel,
# even when Shift is pressed after the drag started.
reset(True)
point(2, 8)
keys('mousedown', 1)
keys('keydown', 'Shift_L', 'click', 4, 'keyup', 'Shift_L', 'mouseup', 1)
got = readpty()
assert got == b'\x1b[<0;3;9M\x1b[<68;3;9M\x1b[<0;3;9m', got
print('PASS application-owned wheel', file=sys.stderr)

# Alternate screens have no local history. A local drag must not leak wheel
# escape sequences or change selection just because the application uses mice.
reset(True, True)
point(2, 8)
keys('keydown', 'Shift_L', 'mousedown', 1)
point(5, 5)
keys('keyup', 'Shift_L', 'click', 4, 'click', 5, 'mouseup', 1)
assert readpty() == b''
assert primary() == expected((38, 2), (35, 5))
print('PASS alternate-screen local wheel', file=sys.stderr)
