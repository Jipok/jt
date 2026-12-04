"""Resize workload and observer. Monotonic timestamps share the same kernel clock."""
import ctypes as C
import fcntl
import json
import os
import select
import signal
import struct
import termios
import time


def color(cols,rows):return (0xAD<<16)|((cols%256)<<8)|(rows%256)

def resize_child(sock):
    from workload import put,at,ESC,HOME,RED,BLUE,RESET
    rd,wr=os.pipe2(os.O_NONBLOCK|os.O_CLOEXEC);signal.set_wakeup_fd(wr)
    signal.signal(signal.SIGWINCH,lambda *_:None);keys=0;sent=0;total=0;epoch=0
    last_grid=None
    def paint(report=True,changed_only=False):
        nonlocal sent,total,last_grid
        rows,cols,xp,yp=struct.unpack('HHHH',fcntl.ioctl(0,termios.TIOCGWINSZ,b'\0'*8));seen=time.monotonic()
        if changed_only and (cols,rows)==last_grid:return
        last_grid=(cols,rows)
        if not rows or not cols or not xp or not yp:raise RuntimeError('PTY did not report pixel geometry')
        line=(f'Log: {cols}x{rows} \u0441\u0442\u0440\u043e\u043a\u0430 '*cols)[:cols-1].encode();bar=f'\x1b[48;2;173;{cols%256};{rows%256}m '.encode()+RESET
        data=ESC+b'?25l'+ESC+b'2J'+HOME+(RED if keys%2 else BLUE)+b''.join(at(j)+line for j in range(2,rows))+at(rows,cols)+bar
        if epoch:data+=at(2)+ESC+b'K'+f'LLM stream {epoch}'.encode()
        put(data);total+=len(data);sent+=1
        if report:sock.send(json.dumps([cols,rows,xp//cols,yp//rows,seen]).encode())
    put(ESC+b'?1049h');paint(False);time.sleep(.1);sock.send(b'armed');assert sock.recv(4)==b'go';start=time.monotonic();paint();next_tick=start+.03
    while True:
        ready,_,_=select.select([rd,sock,0],[],[],max(0,next_tick-time.monotonic()))
        if rd in ready:
            os.read(rd,4096);paint(changed_only=True)
        if 0 in ready:
            for k in os.read(0,64):
                if k==97:keys+=1;put(HOME+(RED if keys%2 else BLUE))
        if sock in ready:
            msg=sock.recv(32)
            if msg==b'stop':break
            if msg==b'repaint':paint()
            if msg==b'settle':next_tick=time.monotonic()+3600;sock.send(b'settled')
        if time.monotonic()>=next_tick:
            epoch+=1;put(at(2)+ESC+b'K'+f'LLM stream {epoch}'.encode());next_tick=time.monotonic()+.033
    sock.send(json.dumps(dict(keys=keys,producer_frames=sent,bytes=total,actual_seconds=time.monotonic()-start)).encode());sock.recv(32)


def resize_test(lib,fd,sock,scene,width,height):
    init=json.loads(sock.recv(256));cw,ch=init[2:4]
    hints=(C.c_int*4)()
    if not lib.grid_hints(hints):raise RuntimeError('missing WM_NORMAL_HINTS base size / resize increments')
    bw,bh,dx,dy=hints
    # A 1-pixel WM increment (siduck anysize) is not a 1-pixel PTY cell.
    if cw<=0 or ch<=0 or dx not in (1,cw) or dy not in (1,ch) or min(bw,bh)<0:
        raise RuntimeError(f'inconsistent WM hints {list(hints)} / PTY cell {cw}x{ch}')
    def grid(w,h):return ((w-bw)//cw,(h-bh)//ch)
    cols,rows=grid(width,height)
    if init[:2]!=[cols,rows] or cols<20 or rows<10:raise RuntimeError(f'bad initial PTY grid {init[:2]} vs {cols}x{rows}')
    # Align drag start so sub-cell steps really stay inside the same grid.
    w0=bw+cols*cw;h0=bh+rows*ch
    ox,oy=bw//2,bh//2
    lib.sample.restype=C.c_uint;lib.screen_hash.restype=C.c_uint64
    keytimes=[];steps=[];reported=init;geometry_changes=0;pos=[C.c_int(),C.c_int()];sent_keys=0;pending=None
    def pump(timeout):
        nonlocal reported,geometry_changes,pending
        ready=select.select([fd,sock],[],[],timeout)[0]
        if sock in ready:reported=json.loads(sock.recv(256));geometry_changes+=1
        dirty=lib.changes()
        if dirty and pending is not None and lib.sample(ox+cw//2,oy+ch//2)==(0xf01020 if sent_keys%2 else 0x1020f0):
            keytimes.append(1000*(time.monotonic()-pending));pending=None
    def issue(w,h):
        ts=time.monotonic();lib.resize_window(w,h);return ts
    def settled(w,h,ts,expect_grid_change):
        end=ts+3;cols,rows=grid(w,h)
        while time.monotonic()<end:
            pump(.002);lib.geometry(C.byref(pos[0]),C.byref(pos[1]))
            if [v.value for v in pos]!=[w,h] or reported[:2]!=[cols,rows]:continue
            if expect_grid_change and reported[4]<ts:continue
            if lib.sample(ox+(cols-1)*cw+cw//2,oy+(rows-1)*ch+ch//2)==color(cols,rows):
                return dict(width=w,height=h,pty_ms=(reported[4]-ts)*1000 if expect_grid_change else None,pixel_ms=(time.monotonic()-ts)*1000)
        raise RuntimeError(f'corner did not reach {w}x{h}, last report: {reported}')
    if scene=='resize-step':
        for w,h in [(w0//2,h0//2),(w0,h0),(w0//2,h0//2),(w0,h0)]:
            ts=issue(w,h);steps.append(settled(w,h,ts,True))
    else:
        same=(scene=='resize-subcell');wbase=w0-2*cw;hbase=h0-2*ch;ts=issue(wbase,hbase);settled(wbase,hbase,ts,True)
        start=time.monotonic()
        for i in range(72):
            w=wbase+i%cw if same else wbase-(i%30)*cw;h=hbase if same else hbase-(i%12)*ch
            ts=issue(w,h)
            if i%8==1 and pending is None:pending=time.monotonic();sent_keys+=1;lib.press()
            deadline=start+(i+1)/60
            while time.monotonic()<deadline:
                pump(min(.004,max(0,deadline-time.monotonic())))
        # End on a distinct grid after the crossed-grid sweep, same grid for subcell.
        # For sub-cell: issue a real width change, not the last size for a second time.
        w=wbase+((i+1)%cw) if same else w0;h=hbase if same else h0;ts=issue(w,h);steps.append(settled(w,h,ts,not same))
        deadline=time.monotonic()+1
        while pending is not None and time.monotonic()<deadline:pump(.005)
        if pending is not None or not keytimes:raise RuntimeError('lost drag keystroke')
    sock.send(b'settle')
    while sock.recv(8192)!=b'settled':pass  # drain any older grid reports
    time.sleep(.1);baseline=lib.screen_hash();sock.send(b'repaint');json.loads(sock.recv(256));time.sleep(.1)
    if not baseline or lib.screen_hash()!=baseline:raise RuntimeError('final resize screen differs from a full reference repaint')
    sock.send(b'stop')
    while True:
        state=json.loads(sock.recv(8192))
        if isinstance(state,dict):break
    if state['keys']!=sent_keys:raise RuntimeError('lost key in PTY')
    return state,keytimes,dict(resize_samples=steps,wm_base=[bw,bh],wm_increment=[dx,dy],cell_px=[cw,ch],pty_reports=geometry_changes,final_rgb_hash=hex(baseline))
