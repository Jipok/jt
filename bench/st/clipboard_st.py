"""Observe OSC 52 writes from an independent X11 clipboard consumer."""
import base64
import json
import select
import time


def check(sock,cw,ch):
    from Xlib import X, display
    from Xlib.ext import xtest
    def write(data):
        # The status reply also proves that a clipboard query sent no PTY data.
        sock.send(b'write:'+data+b'\033[5n');assert sock.recv(16)==b'listening'
        assert bytes.fromhex(json.loads(sock.recv(8192)))==b'\033[0n'
    def osc(target,data,end=b'\a'):
        write(b'\033]52;'+target+b';'+data+end)
    d=display.Display();term=d.get_input_focus().focus
    reader=d.screen().root.create_window(0,0,1,1,0,0,X.InputOnly,X.CopyFromParent)
    utf8=d.intern_atom('UTF8_STRING'); prop=d.intern_atom('ST_TEST_DATA')
    def read(name):
        reader.convert_selection(d.intern_atom(name),utf8,prop,X.CurrentTime);d.flush()
        while d.pending_events() or select.select([d],[],[],1)[0]:
            e=d.next_event()
            if e.type==X.SelectionNotify:
                if not e.property:return None
                return reader.get_full_property(prop,utf8).value
        raise RuntimeError('selection conversion timed out')
    try:
        write(b'\033[HKEEP text');h=term.get_wm_normal_hints()
        x=h.base_width//2+cw//2;y=h.base_height//2+ch//2
        term.warp_pointer(x,y);xtest.fake_input(d,X.ButtonPress,1)
        term.warp_pointer(x+3*cw,y);xtest.fake_input(d,X.ButtonRelease,1);d.sync()
        deadline=time.monotonic()+1
        while d.get_selection_owner(d.intern_atom('PRIMARY'))!=term:
            if time.monotonic()>=deadline:raise AssertionError('mouse selection did not complete')
            time.sleep(.005)
        primary=read('PRIMARY');assert primary and b'KEEP' in primary,repr(primary)
        text='\u0441\u0442\u0440\u043e\u043a\u0430\n2'.encode();osc(b'c',base64.b64encode(text))
        assert read('CLIPBOARD')==text,'TUI copy missing from system clipboard'
        assert read('PRIMARY')==primary,'TUI copy replaced mouse selection'
        osc(b'',b'SUk',b'\033\\');assert read('CLIPBOARD')==b'II'
        for target,data in [(b'c',b'?'),(b'p',b'WA=='),(b'c',b'!AAA'),(b'c',b'YQ=A'),(b'c',b'QQBC')]:
            osc(target,data);assert read('CLIPBOARD')==b'II' and read('PRIMARY')==primary
        osc(b'c',b'');assert read('CLIPBOARD')==b'' and read('PRIMARY')==primary
    finally:
        reader.destroy();d.close()
