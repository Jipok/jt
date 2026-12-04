"""Live PTY + window pixels: st -g 28x10 -e python3 bench/st/graphics_preview.py.
Run on a private 24-bit Xvfb with no Xresources; needs PIL, ImageMagick, xdotool.
"""
import base64
import ctypes as C
import io
import os
import re
import select
import subprocess as sp
import sys
import time
import tty
from PIL import Image, ImageDraw


tty.setraw(0)
win = os.environ['WINDOWID']
ESC = b'\x1b'
ACK = b'\x1b[0n'


def write(data):
    while data:
        data = data[os.write(1, data):]


def wire(keys, data=b''):
    return ESC + b'_G' + keys.encode() + (b';'+data if data else b'') + ESC + b'\\'


def exchange(data):
    write(data + ESC + b'[5n')
    reply = b''
    while not reply.endswith(ACK):
        assert select.select([0], [], [], 3)[0], ('no DA status', reply[:80])
        reply += os.read(0, 2048)
    return reply[:-len(ACK)]


def cmd(keys, expected=b'', data=b''):
    got = exchange(wire(keys, data))
    assert got == expected, (keys, got, expected)


def ok(id=51, p=0):
    return wire(f'i={id}' + (f',p={p}' if p else ''), b'OK')


def error(keys, code, payload=b''):
    got = exchange(wire(keys, payload))
    assert b';'+code+b':' in got, (keys, got)


def capture(delay=.075):
    time.sleep(delay)
    return Image.open(io.BytesIO(sp.check_output(['import', '-window', win,
                                                  '-depth', '8', 'ppm:-']))).convert('RGB')


def pos(x, y):
    return f'\x1b[{y+1};{x+1}H'.encode()


def pixel(x, y):
    return capture().getpixel((x*cw + cw//2, y*ch + ch//2))


def has_color(color):
    im = capture()
    return color in dict((rgb, n) for n, rgb in im.getcolors(im.width * im.height))


def expose():
    lib = C.CDLL('libX11.so.6')
    lib.XOpenDisplay.restype = C.c_void_p
    display = C.c_void_p(lib.XOpenDisplay(None))
    assert display
    lib.XClearArea(display, C.c_ulong(int(win)), 0, 0, 0, 0, 1)
    lib.XCloseDisplay(display)


def pngdata(im, level=0):
    out = io.BytesIO()
    im.save(out, 'PNG', compress_level=level)
    return base64.b64encode(out.getvalue())


m = re.fullmatch(rb'\x1b\[6;(\d+);(\d+)t', exchange(ESC+b'[16t'))
assert m
ch, cw = map(int, m.groups())
write(ESC+b'[?25l'+pos(2, 1)+b'NEW text under the image')
reference = capture().tobytes()
write(pos(2, 1)+b'OLD')
before = capture().tobytes()
assert before != reference
red, green, blue = (241, 53, 38), (31, 191, 73), (45, 59, 221)
im = Image.new('RGBA', (4*cw, 4*ch), red+(255,))
d = ImageDraw.Draw(im)
d.rectangle((0, 2*ch, 4*cw-1, 4*ch-1), fill=blue+(255,))
d.rectangle((2*cw, 2*ch, 4*cw-1, 4*ch-1), fill=green+(255,))
b64 = pngdata(im)
assert len(b64) > 4096
# No display before final chunk; placement uses the cursor at the *end* of upload.
cmd('a=T,f=100,t=d,i=51,p=7,C=1,m=1', data=b64[:4096])
assert capture().tobytes() == before
write(pos(2, 1))
for i in range(4096, len(b64), 4096):
    last = i+4096 >= len(b64)
    cmd('m='+str(int(not last)), ok(p=7) if last else b'', b64[i:i+4096])
assert pixel(2, 1) == red and pixel(5, 4) == green
write(pos(2, 1)+b'NEW')
assert pixel(2, 1) == red
# Scroll the conversation: same ID + placement, only the bottom-right tile.
# Old position must reveal NEW, not an earlier saved copy of the text.
write(pos(10, 4))
crop = f'a=p,i=51,p=7,C=1,x={2*cw},y={2*ch},w={2*cw},h={2*ch},c=2,r=2'
cmd(crop, ok(p=7))
expected = Image.frombytes('RGB', capture().size, reference)
ImageDraw.Draw(expected).rectangle((10*cw,4*ch,12*cw-1,6*ch-1), fill=green)
assert capture().tobytes() == expected.tobytes(), 'crop, move, or underlying text'
# Expose while a synchronized frame is being changed: show the old published
# image, not the current model (which has already deleted the placement).
write(ESC+b'[?2026h')
cmd('a=d,d=i,i=51,p=7')
expose()
assert capture(.015).tobytes() == expected.tobytes(), 'unpublished frame leaked'
assert exchange(ESC+b'[?2026$p') == ESC+b'[?2026;1$y', 'sync timeout during test'
write(ESC+b'[?2026l')
assert capture().tobytes() == reference
cmd(crop, ok(p=7))  # lowercase delete kept the data
write(ESC+b'[?1049h')
error('a=p,i=51,C=1', b'ENOENT')
assert not has_color(green)
small = pngdata(Image.new('RGBA',(cw,ch),red+(255,)))
cmd('a=T,i=51,f=100,C=1',ok(),small)
write(ESC+b'[?1049l')
assert capture().tobytes() == expected.tobytes(), 'alt replaced main image'
# Direct and non-destructive query. Unsupported requests never replace ID 51.
cmd('a=q,i=51,f=100',ok(),small)
error('a=T,i=51,f=100,t=f',b'ENOTSUP',small)
error('a=T,i=51,f=100,U=1',b'ENOTSUP',small)
error('a=T,i=51,f=24',b'ENOTSUP',b'AAAA')
error('a=T,i=51,f=100',b'EINVAL',b'!AAA')
error('a=T,i=51,f=100',b'EINVAL',b'QUJD')
error('a=p,i=51,x=90000',b'EINVAL')
assert capture().tobytes() == expected.tobytes()
# Resize clears placements but lets the harness re-place by ID, no retransmit.
sp.run(['xdotool','windowsize',win,str(32*cw),str(12*ch)],check=True)
time.sleep(.12)
assert not has_color(green)
write(pos(1, 2))
cmd(crop,ok(p=7)); assert pixel(1,2)==green
write(ESC+b'[1S')  # terminal scroll-blit: move exactly one row, no residual pixels
assert pixel(1,1)==green and pixel(1,3)!=green
cmd('a=d,d=I,i=51')
assert not has_color(green)
error('a=p,i=51',b'ENOENT')
# A partially transparent PNG must not accumulate alpha on repeated repaints.
write(ESC+b'[2J'+pos(1, 1))
transparent = pngdata(Image.new('RGBA',(cw,ch),(254,0,0,128)))
cmd('a=T,i=60,f=100,C=1',ok(60),transparent)
a = pixel(1, 1)
assert 134 <= a[0] <= 142 and 10 <= a[1] <= 15 and a[1] == a[2], a
for _ in range(3):
    write(pos(1,1)+b' ')
    assert pixel(1,1)==a
write(ESC+b'[2J')
assert pixel(1,1) != a
cmd('a=p,i=60,C=1',ok(60))
write(ESC+b'c')
error('a=p,i=60',b'ENOENT')
# Oversized APC consumed through ST, cancels incomplete transfer; next command works.
cmd('a=t,i=8,f=100,m=1',data=b64[:4096])
cmd('m=0',data=b'A'*12000)
error('a=p,i=8',b'ENOENT')
# Explicit empty last chunk; fit into a wide box without stretching the image.
write(pos(3,3))
cmd('a=T,i=9,f=100,C=1,c=6,r=2,m=1',data=small)
cmd('m=0',ok(9))
assert pixel(3,3) != red and pixel(5,3)==red and pixel(6,4)==red and pixel(7,3)!=red
cmd('a=d,d=A')
error('a=q,i=70,f=100',b'E2BIG',pngdata(Image.new('RGB',(8193,1)),9))
# Hitting the small-object limits does not evict other IDs or kill the window.
tiny=pngdata(Image.new('RGB',(1,1)))
assert not exchange(b''.join(wire(f'a=t,i={i},f=100,q=2',tiny) for i in range(1,257)))
error('a=t,i=257,f=100',b'ENOSPC',tiny)
assert not exchange(wire('a=p,i=1,C=1,q=2')*512)
error('a=p,i=1,C=1',b'ENOSPC')
cmd('a=d,d=A')
cmd('a=q,i=9,f=100',ok(9),small)
print('PASS: PNG chunks, ID/crop, damage, Expose/sync, alt, resize, scroll, alpha, reset, limits',file=sys.stderr)
