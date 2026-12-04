"""Independent Xdnd source; compare the completed drop with raw PTY bytes."""
import json
import os
import select
import time


def child(sock):
    os.write(1,b'\x1b[HKEEP text')
    sock.send(b'armed'); assert sock.recv(4)==b'go'
    while (mode:=sock.recv(16))!=b'exit':
        os.write(1,b'\x1b[?2004'+mode+b'\x1b[5n')
        assert os.read(0,8)==b'\x1b[0n'; sock.send(b'ready')
        assert sock.recv(8)==b'read'; data=b''
        while select.select([0],[],[],.08)[0]:data+=os.read(0,4096)
        sock.send(json.dumps(data.hex()).encode())


def check(sock, cred, env, cw, ch):
    from Xlib import X, Xatom, display, protocol
    from Xlib.ext import xtest
    d=display.Display(); root=d.screen().root
    a=d.intern_atom
    target=d.get_input_focus().focus
    aware=target.get_full_property(a('XdndAware'),Xatom.ATOM)
    assert aware and aware.value[0]==5, 'terminal does not advertise Xdnd v5'
    src=root.create_window(0,0,1,1,0,0,X.InputOnly,X.CopyFromParent)
    sel=a('XdndSelection'); uri=a('text/uri-list'); copy=a('XdndActionCopy')
    src.set_selection_owner(sel,X.CurrentTime); d.sync()
    def send(name,*args):
        words=[src.id,*args]; target.send_event(protocol.event.ClientMessage(window=target,client_type=a(name),data=(32,words+[0]*(5-len(words))))); d.flush()
    def event(kind):
        end=time.monotonic()+2
        while d.pending_events() or select.select([d],[],[],max(0,end-time.monotonic()))[0]:
            e=d.next_event()
            if e.type==kind:return e
        raise RuntimeError(f'timed out waiting for X event {kind}')
    def reply(name):
        e=event(X.ClientMessage); assert e.client_type==a(name) and e.data[1][0]==target.id
        return list(e.data[1])
    def expect_pty(expected):
        sock.send(b'read'); got=bytes.fromhex(json.loads(sock.recv(8192)))
        assert got==expected,(got,expected)
    def middle_paste():
        sock.send(b'l'); assert sock.recv(8)==b'ready'
        xtest.fake_input(d,X.ButtonPress,2); xtest.fake_input(d,X.ButtonRelease,2); d.sync()
        expect_pty(b'KEEP')
    def trial(data,want=None,*,listed=False,bracket=False,offer=True):
        sock.send(b'h' if bracket else b'l'); assert sock.recv(8)==b'ready'
        offered=uri if offer else a('text/plain')
        if listed:src.change_property(a('XdndTypeList'),Xatom.ATOM,32,[a('text/plain'),offered])
        send('XdndEnter',(5<<24)|int(listed),0 if listed else offered); send('XdndPosition',0,0,0,copy)
        status=reply('XdndStatus'); assert status[1]&1==offer
        if offer:
            assert status[4]==copy; send('XdndDrop',0,0)
            req=event(X.SelectionRequest); assert req.selection==sel and req.target==uri
            req.requestor.change_property(req.property,uri,8,data)
            req.requestor.send_event(protocol.event.SelectionNotify(time=req.time,requestor=req.requestor,selection=sel,target=uri,property=req.property)); d.flush()
            done=reply('XdndFinished'); assert done[1:3]==([1,copy] if want else [0,0])
        else:send('XdndLeave')
        expect_pty(b'\x1b[200~'+want+b'\x1b[201~' if bracket and want else want or b'')
    try:
        trial(b'# list\r\nfile:///tmp/a%20b\r\nfile://localhost/tmp/O%27Neil%20%D0%B9+%24\r\n',
              "'/tmp/a b' '/tmp/O'\\''Neil \u0439+$'".encode(),listed=True,bracket=True)
        for invalid in (b'file://remote.example/tmp/x',b'https://example.org/',b'file:///bad%xy',b'file:///bad%00',b'file:///bad%0a',b'file:///bad%1b'):
            trial(b'file:///good\n'+invalid)
        trial(b'file://'+os.uname().nodename.encode()+b'/tmp/local',b"'/tmp/local'")
        trial(b'file:///good\n#'+b'a'*65536)
        trial(b'',offer=False)
        # Select KEEP inside st. Checking just the X owner would miss st replacing its own text.
        hints=target.get_wm_normal_hints(); x=hints.base_width//2+cw//2; y=hints.base_height//2+ch//2
        target.warp_pointer(x,y); xtest.fake_input(d,X.ButtonPress,1)
        target.warp_pointer(x+3*cw,y); xtest.fake_input(d,X.ButtonRelease,1); d.sync()
        middle_paste()
        trial(b'file:///tmp/one\r\n',b"'/tmp/one'")
        middle_paste()
        if os.getenv('BENCH_DRAGON'):gtk_drag(d,root,sock,cred,env)
    finally:
        src.destroy(); d.close()


def gtk_drag(d,root,sock,cred,env):
    from pathlib import Path
    import subprocess
    import tempfile
    from Xlib import X
    from Xlib.ext import xtest
    # A real GTK source: drive the pointer, not the selection protocol.
    with tempfile.TemporaryDirectory() as td:
        os.chmod(td,0o755)
        paths=[Path(td)/s for s in ('\u0434\u0432\u0430 \u0441\u043b\u043e\u0432\u0430',"O'Neil")]
        for p in paths:p.touch()
        proc=subprocess.Popen([os.environ['BENCH_DRAGON'],'-A','-x',*map(str,paths)],env=dict(env,GDK_BACKEND='x11'),**cred)
        try:
            end=time.monotonic()+4
            while True:
                windows=[w for w in root.query_tree().children if w.get_wm_name()=='dragon' and w.get_attributes().map_state==X.IsViewable]
                if windows:break
                if proc.poll() is not None or time.monotonic()>end:raise RuntimeError('no dragon window')
                time.sleep(.02)
            win=windows[0]; win.configure(x=20,y=20,stack_mode=X.Above); g=win.get_geometry(); d.sync()
            x,y=20+g.width//2,20+g.height//2
            sock.send(b'l'); assert sock.recv(8)==b'ready'
            def motion(px,py):xtest.fake_input(d,X.MotionNotify,x=px,y=py);d.sync();time.sleep(.06)
            motion(x,y);xtest.fake_input(d,X.ButtonPress,1);d.sync();motion(x+14,y)
            motion(40+g.width,y);motion(70+g.width,y);xtest.fake_input(d,X.ButtonRelease,1);d.sync()
            proc.wait(timeout=3);sock.send(b'read')
            import shlex
            data=bytes.fromhex(json.loads(sock.recv(4096))).decode()
            assert not data.endswith(('\n','\r')) and shlex.split(data)==list(map(str,paths)),data
        finally:
            if proc.poll() is None:proc.kill();proc.wait()
