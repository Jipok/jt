"""DEC 2026 correctness on the actual PTY and displayed pixels; not a timing trial."""
import ctypes as C
import os
import select
import time

from workload import ESC, HOME, RED, BLUE, put

BEGIN, END, QUERY = (ESC + s for s in (b'?2026h', b'?2026l', b'?2026$p'))

def child(sock):
    sock.send(b'armed')
    assert sock.recv(8) == b'go'
    while (data := sock.recv(1024)) != b'exit':
        put(data + QUERY)  # response fences parsing, not presentation
        reply = b''
        while not reply.endswith(b'y'):
            if not select.select([0], [], [], 1)[0]:
                raise RuntimeError('no DECRQM response')
            reply += os.read(0, 64)
        sock.send(reply)

def check(lib, sock):
    blue, red = 0x1020f0, 0xf01020
    def write(data, active):
        sock.send(data)
        expected = ESC + (b'?2026;1$y' if active else b'?2026;2$y')
        assert sock.recv(64) == expected
    def visible(color):
        limit = time.monotonic() + 1
        while lib.sample(3, 3) != color:
            if time.monotonic() >= limit: raise RuntimeError('wrong final pixel')
            time.sleep(.002)
    def holds(color):
        limit = time.monotonic() + .035
        while time.monotonic() < limit:
            if lib.sample(3, 3) != color: raise RuntimeError('partial frame visible')
            time.sleep(.002)
    write(ESC+b'?25l'+HOME+BLUE, False)
    visible(blue)
    write(BEGIN+HOME+RED, True)
    holds(blue)
    lib.clear_marker()  # Expose while newer text is deliberately unpublished
    visible(blue)
    holds(blue)
    # First frame completes and the next starts in a single write.
    write(END+BEGIN+HOME+BLUE, True)
    holds(red)
    write(END, False)
    visible(blue)
    write(BEGIN+HOME+RED, True)
    holds(blue)
    visible(red)  # no more PTY writes: only the watchdog can release the frame
    write(b'', False)
    # Moving only the cursor must erase the old row and paint the new row.
    write(ESC+b'?25h'+ESC+b'2;3H', False)
    time.sleep(.04); original=lib.screen_hash()
    write(ESC+b'20;5H', False)
    time.sleep(.04); assert lib.screen_hash()!=original
    write(ESC+b'2;3H', False)
    time.sleep(.04); assert lib.screen_hash()==original

    # Force the original whole-row path with reverse video, then restore it.
    # The RGB image after local edits must already match the restored image.
    write(ESC+b'?25l'+HOME+BLUE, False)
    visible(blue)
    def compare_full(edit):
        write(BEGIN+edit+HOME+RED+END, False)
        visible(red); incremental=lib.screen_hash()
        write(ESC+b'?5h', False)
        visible(red ^ 0xffffff)
        write(ESC+b'?5l', False)
        visible(red)
        assert lib.screen_hash()==incremental, 'partial text differs from full redraw'
        write(HOME+BLUE, False); visible(blue)
    at=lambda r,c: ESC+f'{r};{c}H'.encode()
    compare_full(at(3,1)+b'x'*80+at(4,3)+b'italics: '+ESC+b'3mfff'+ESC+b'0m')
    compare_full(at(3,5)+b'A'+at(3,42)+ESC+b'4;42m B '+ESC+b'0m'+at(4,13)+'界'.encode())
    compare_full(at(3,4)+ESC+b'2P'+at(4,1)+ESC+b'2K'+b'plain again')
    # Adjacent blocks can have ink wider than one cell at fractional sizes.
    blocks=(' ▃▅██▆▁ '*7).encode()
    compare_full(at(5,1)+blocks+at(6,1)+blocks)
    compare_full(at(5,7)+b' '+at(5,29)+'▅'.encode()+at(6,42)+ESC+b'7m '+ESC+b'0m')

    # Dirty source, cursor overlay, exposed rows and both copy directions.
    compare_full(b''.join(at(r,1)+f'painted row {r:02}'.encode() for r in range(2,25)))
    write(ESC+b'?25h'+at(8,5), False)
    time.sleep(.04)
    region=lambda top,bot: ESC+f'{top};{bot}r'.encode()
    compare_full(at(9,1)+b'edited'+region(3,15)+at(15,1)+b'\n\n'+at(14,2)+b'new'+ESC+b'r')
    compare_full(region(4,18)+at(4,1)+ESC+b'M'+at(4,1)+b'top'+ESC+b'r')
    compare_full(region(3,17)+ESC+b'2S'+region(9,22)+ESC+b'3T'+ESC+b'r')
    compare_full(ESC+b'?25l'+at(999,1)+b'\r\nmain history\r\n'+at(4,4)+b'X')
    # Expose must see the last published pixmap, not an eager scroll copy.
    write(at(2,1)+RED+HOME+BLUE, False)
    visible(blue)
    write(BEGIN+ESC+b'S', True)
    lib.clear_marker(); visible(blue); holds(blue)
    write(END, False); visible(red)

    # Grow right and bottom edges within one grid while the next frame is
    # unpublished. The newly exposed strips must match the last frame's border.
    hints=(C.c_int*4)(); assert lib.grid_hints(hints)
    bx,by,cw,ch=hints; w,h=C.c_int(),C.c_int()
    assert lib.geometry(C.byref(w),C.byref(h)) and cw>1 and ch>1
    # Leave a full cell inside the physical screen for XGetImage at the edge.
    w0=w.value-(w.value-bx)%cw-cw; h0=h.value-(h.value-by)%ch-ch
    lib.resize_window(w0,h0)
    write(ESC+b'?5h'+HOME+BLUE, False); visible(blue ^ 0xffffff)
    border=lib.sample(0,0)
    write(BEGIN+ESC+b'?5l'+HOME+RED, True)
    w1,h1=w0+cw-1,h0+ch-1; lib.resize_window(w1,h1)
    limit=time.monotonic()+.1
    while not (lib.geometry(C.byref(w),C.byref(h)) and (w.value,h.value)==(w1,h1)
               and all(lib.sample(x,y)==border for x,y in [(w1-1,2),(2,h1-1),(w1-1,h1-1)])):
        if time.monotonic()>=limit:raise RuntimeError('wrong exposed subcell border')
    holds(blue ^ 0xffffff); write(END, False); visible(red)
    assert lib.sample(w1-1,h1-1)==lib.sample(0,0)!=border
