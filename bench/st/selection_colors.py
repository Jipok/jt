"""On an isolated 24-bit Xvfb: st -g 20x3 -e python3 selection_colors.py.
Uses xdotool and ImageMagick; compare cells from the very same frame.
"""
import io
import os
import subprocess as sp
import time
from PIL import Image, ImageChops


win = os.environ['WINDOWID']


def send(seq):
    os.write(1, seq.encode())


def mouse(*args):
    sp.run(['xdotool', *map(str, args)], check=True)


def capture():
    time.sleep(.10)
    return Image.open(io.BytesIO(sp.check_output(['import', '-window', win,
                                                  '-depth', '8', 'ppm:-']))).convert('RGB')


send('\x1b[?25l\x1b]4;1;#555555\x07\x1b]4;2;#555555\x07')
# Reference X, identical palette slots, truecolor, SGR 7, conceal, near miss.
row = ''.join('\x1b[0;' + sgr + 'mX' for sgr in
              ('39', '31;42', '38;2;85;85;85;42', '7;31;42', '8;31;42',
               '38;2;85;85;86;42')) + '\x1b[0m'
send('\x1b[H' + row + '\x1b[2;1H' + row + '\x1b[3mZ\x1b[0m')
mouse('windowfocus', win)
before = capture()
w, h = before.width // 20, before.height // 3


def cell(im, x, y):
    return im.crop((x*w, y*h, (x+1)*w, (y+1)*h))


for y in range(2):  # plain ASCII dirty span, then whole row forced by italic Z
    for x in (1, 2, 3, 4):
        assert len(cell(before, x, y).getcolors()) == 1, (x, y)
    time.sleep(.65)  # start a new gesture, not a double/triple click
    mouse('mousemove', '--window', win, w//2, y*h+h//2, 'mousedown', 1,
          'mousemove', '--window', win, 5*w+w//2, y*h+h//2, 'mouseup', 1)
    selected = capture()
    ref = cell(selected, 0, y)
    assert len(ref.getcolors()) > 1 and ref.tobytes() != cell(before, 0, y).tobytes()
    for x in (1, 2, 3):
        assert cell(selected, x, y).tobytes() == ref.tobytes(), (x, y)
    assert len(cell(selected, 4, y).getcolors()) == 1  # SGR 8 never reveals X
    assert cell(selected, 5, y).getpixel((0, 0)) == (85, 85, 86)
    # Cursor contrast must use the newly visible selection background.
    send(f'\x1b[{y+1};1H\x1b[4 q\x1b[?25h')
    ordinary = cell(capture(), 0, y)
    send(f'\x1b[{y+1};2H')
    spoiler = cell(capture(), 1, y)
    assert ordinary.tobytes() == spoiler.tobytes() != ref.tobytes()
    send('\x1b[?25l')
    time.sleep(.65)
    mouse('mousemove', '--window', win, 12*w, y*h+h//2, 'click', 1)
    diff = ImageChops.difference(capture(), before).getbbox()
    assert diff is None, (y, diff, w, h)
