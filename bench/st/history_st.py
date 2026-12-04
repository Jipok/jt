"""Main-screen build transcript followed by a quiet prompt. Never use DEC 1049."""
import ctypes as C
import fcntl
import json
import os
import select
import struct
import termios
import time

from workload import ESC, BLUE, RED, RESET, at, put

READY, KEY = 0x1020f0, 0xf01020
FINAL = 0x2cc741


def tag(i):
    return f'\x1b[48;2;173;{i//256};{i%256}m '.encode()+RESET


def child(sock, cols, rows):
    count=int(os.environ['BENCH_HISTORY_LINES'])
    put(ESC+b'?25l')
    for i in range(1,count+1):
        msg=f'[{i:05d}] cc -c src/unit_{i%71}.c'.encode()
        if i%9==0:msg+=b' -Ibuild/generated/include'*(cols//15)
        put(tag(i)+msg+b'\r\n')
    # Exactly rows-1 hard breaks in either condition; no scrolling in control.
    for y in range(rows-1):put(f'  [OK] build/test_{y:03} passed\r\n'.encode())
    put(BLUE+b'$ ')
    _,_,xp,yp=struct.unpack('HHHH',fcntl.ioctl(0,termios.TIOCGWINSZ,b'\0'*8))
    sock.send(b'armed');sock.send(json.dumps([xp//cols,yp//rows]).encode())
    typed=0
    while True:
        ready=select.select([0,sock],[],[])[0]
        if 0 in ready:
            data=os.read(0,256);ns=time.monotonic_ns()
            if data!=b'a':raise RuntimeError(f'unexpected PTY input: {data!r}')
            typed+=1;put(b'\r'+(RED if typed%2 else BLUE)+b'$ '+b'a'*typed)
            sock.send(json.dumps(['key',ns]).encode())
        if sock in ready:
            cmd=sock.recv(64)
            if cmd==b'exit':return
            if cmd==b'append':
                put(b'\r\n'+b'compiler: background job complete\r\n'*7+BLUE+b'$ ')
                # A DSR reply writes to the PTY and can itself scroll siduck to bottom.
                # A title change fences parsing without simulating keyboard input.
                put(b'\033]2;st-history-appended\007')
            elif cmd==b'corner':
                c,r=os.get_terminal_size(1)
                put(at(r,c)+ESC+b'48;2;44;199;65m '+RESET)
                sock.send(json.dumps([c,r]).encode())
            else:raise RuntimeError(f'unexpected command {cmd!r}')


def measure(args,lib,fd,sock,pid,grid,scene):
    from metrics import cpu, pss_kib
    cw,ch=json.loads(sock.recv(64));cols,rows=grid;w,h=args.width,args.height
    hints=(C.c_int*4)();assert lib.grid_hints(hints);bw,bh=hints[:2]
    ox,oy=bw//2+cw//2,bh//2+ch//2
    bottom=lambda:lib.sample(ox,oy+(rows-1)*ch)
    def wait(test):
        end=time.monotonic()+4
        while not test():
            if time.monotonic()>end:raise RuntimeError(f'{scene}: timed out waiting for displayed state')
            select.select([fd],[],[],.005);lib.changes()
    def anchor():
        for y in range(5):
            p=lib.sample(ox,oy+y*ch)
            if p>>16==0xad and 0<(p&65535)<=args.history_lines:return [p&65535,y]
        return None
    wait(lambda:bottom()==READY)
    # Local shortcut, not ANSI output. Check before measuring, then restore prompt.
    lib.history_page(1)
    if args.history_lines:wait(anchor)
    else:
        time.sleep(.05)
        if anchor():raise RuntimeError('control unexpectedly has build history')
    lib.history_page(0);wait(lambda:bottom()==READY);lib.changes()
    pss=pss_kib(pid)
    if scene=='history-anchor':
        for _ in range(3):
            prev=anchor();lib.history_page(1);wait(lambda:anchor() not in (None,prev))
        before=anchor();sock.send(b'append');wait(lambda:lib.window_named(b'st-history-appended'))
        time.sleep(.12);after=anchor();width=w-22*cw
        lib.resize_window(width,h);x,y=C.c_int(),C.c_int()
        wait(lambda:lib.geometry(C.byref(x),C.byref(y)) and (x.value,y.value)==(width,h))
        time.sleep(.12);resized=anchor()
        return dict(pss_kib=pss,anchor_before=before,anchor_append=after,anchor_resize=resized)

    pixels=[];delivery=[];injected=0;sent=None;ack=False;seen=False
    def press():
        nonlocal injected,sent,ack,seen
        injected+=1;sent=time.monotonic_ns();ack=seen=False;lib.press()
    def pump(seconds):
        nonlocal sent,ack,seen
        ready=select.select([fd,sock],[],[],max(0,seconds))[0]
        if sock in ready:
            kind,ns=json.loads(sock.recv(80));assert kind=='key' and sent is not None and not ack
            delivery.append((ns-sent)/1e6);ack=True
        dirty=lib.changes()
        if sent is not None and not seen and dirty and bottom()==(KEY if injected%2 else READY):
            pixels.append((time.monotonic_ns()-sent)/1e6);seen=True
        if ack and seen:sent=None
    def drain():
        end=time.monotonic()+3
        while sent is not None:
            if time.monotonic()>end:raise RuntimeError('missing key acknowledgement or echo pixel')
            pump(.005)
    a=cpu(pid),cpu(args.server_pid);start=time.monotonic();extra={}
    if scene=='history-input':
        for _ in range(args.keys):time.sleep(.05);press();drain()
    else:
        # Same height: the prompt remains on the bottom row. No app repaint loop.
        for i in range(72):
            delta=i%cw if scene=='history-subcell' else -(i%30)*cw
            lib.resize_window(bw+cols*cw+delta,h)
            if i%8==1 and sent is None:press()
            deadline=start+(i+1)/60
            while time.monotonic()<deadline:pump(min(.004,deadline-time.monotonic()))
        drain()
        last=time.monotonic();lib.resize_window(w,h);x,y=C.c_int(),C.c_int()
        wait(lambda:lib.geometry(C.byref(x),C.byref(y)) and (x.value,y.value)==(w,h))
        while True:
            sock.send(b'corner');c,r=json.loads(sock.recv(64))
            if [c,r]==grid:break
            if time.monotonic()-last>3:raise RuntimeError('PTY did not regain original grid')
            time.sleep(.002)
        wait(lambda:lib.sample(ox+(cols-1)*cw,oy+(rows-1)*ch)==FINAL)
        extra['settle_ms']=1000*(time.monotonic()-last)
    dt=time.monotonic()-start;b=cpu(pid),cpu(args.server_pid)
    return dict(elapsed=dt, key_to_app_ms=delivery,latency_ms=pixels,pss_kib=pss,
                st_cpu=100*(b[0]-a[0])/dt,x_cpu=100*(b[1]-a[1])/dt,**extra)
