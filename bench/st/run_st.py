#!/usr/bin/env python3
"""PTY workloads on the unmodified st executable, on a dedicated X display."""
import argparse
import ctypes as C
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import random
import secrets
import select
import socket
import statistics
import struct
import subprocess as sp
import tempfile
import sys
import time

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
from metrics import cpu, gpu, pss_kib

SCENES=('idle','idle-hidden','input','input-scroll','input-stream','chat-region','chat-diff','chat-full','llm-stream','bars-60','bars-120','cell-60','cell-120','resize-step','resize-subcell','resize-drag','startup')

def test(args,scene,rep):
    lib=C.CDLL(str(HERE.parent/'build/st-observe.so'));lib.sample.restype=C.c_uint;lib.screen_hash.restype=C.c_uint64
    fd=lib.observe()
    if fd<0:raise RuntimeError('XTEST and DAMAGE required')
    server=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET);name='stbench.'+secrets.token_hex(12)
    server.bind('\0'+name);server.listen(1);server.settimeout(6)
    uid=os.getenv('BENCH_UID');cred={} if uid is None else dict(user=int(uid),group=int(os.environ['BENCH_GID']),extra_groups=[])
    env=dict(os.environ,LANG='C.UTF-8',ST_FRAME_HZ=str(args.frame_hz));env.pop('WINDOWID',None)
    if os.getenv('BENCH_CLIENT_LIB'):env['LD_LIBRARY_PATH']=os.environ['BENCH_CLIENT_LIB']
    env['BENCH_HISTORY_LINES']=str(args.history_lines)
    env['BENCH_BULK_MIB']=str(args.bulk_mib)
    p=None; conn=None; trace=None; linktmp=None
    try:
        if scene=='startup':
            from startup_st import measure
            return dict(type='trial',scene=scene,rep=rep,**measure(args,lib,cred,env))
        if scene=='newterm':
            from startup_st import newterm
            return dict(type='trial',scene=scene,rep=rep,**newterm(args,lib,cred,env))
        if scene=='line-spacing':
            from sync_st import line_spacing
            return dict(type='trial',scene=scene,rep=rep,**line_spacing(args,lib,cred,env))
        if scene=='keyboard-apps':
            from keyboard_apps_st import measure
            return dict(type='trial',scene=scene,rep=rep,**measure(args,lib,cred,env))
        if scene=='theme':
            from theme_st import load
            load('st.color1: #ff0000\nst.background: #101010\nst.borderpx: 7\n')
        if scene=='links':
            from links_st import opener
            linktmp=tempfile.TemporaryDirectory(prefix='st-link-test-')
            linklog=opener(env,linktmp.name,cred)
        if args.trace_flush:
            trace=tempfile.TemporaryFile()
            env['ST_BENCH_FLUSH_FD']=str(trace.fileno())
        p=sp.Popen([args.binary,'-g','320x84','-f',args.font,'-e',sys.executable,str(HERE/'workload.py'),name],env=env,pass_fds=(trace.fileno(),) if trace else (),**cred)
        conn,_=server.accept();conn.settimeout(max(15,args.seconds*3));kid=int(conn.recv(32));end=time.monotonic()+3
        while not lib.mapped():
            if time.monotonic()>end:raise RuntimeError('window not mapped')
            time.sleep(.001)
        lib.prepare(args.width,args.height);time.sleep(.1)
        hz=int(scene.split('-')[1]) if scene.startswith(('bars-','cell-','cava-')) else args.hz
        conn.send(json.dumps((scene,hz,args.seconds)).encode());cols,rows,cw,ch=json.loads(conn.recv(128));grid=[cols,rows];armed=conn.recv(256);audio_pid=None if armed==b'armed' else json.loads(armed)['cava_pid'];audio_cpu0=cpu(audio_pid)
        hints=(C.c_int*4)(); assert lib.grid_hints(hints)
        # This pixel is inside the first cell for both fixed and centered grids.
        lib.marker_point(hints[0]//2+cw//2,hints[1]//2+ch//2)
        if scene.startswith('history-'):
            from history_st import measure
            result=measure(args,lib,fd,conn,p.pid,grid,scene)
            conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('history workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,grid=grid,**result)
        def counters():
            v=(C.c_uint64*4)();lib.counters(v);return tuple(v)
        d0=counters();lat=[];extra={};info=None;xs=args.server_pid;cp=lambda:[cpu(pid) for pid in (p.pid,xs,kid)]
        bulk=scene in ('bulk-log','bulk-input')
        if bulk:
            if lib.marker_pixel()==0x11cb75:raise RuntimeError('stale bulk end marker')
            extra['pss_before_kib']=pss_kib(p.pid)
        a=cp();g=gpu(xs);start=time.monotonic();conn.send(b'go')
        if scene=='theme':
            from theme_st import check, nvim_theme
            check(lib,conn)
            nvim=os.getenv('BENCH_NVIM')
            if nvim:nvim_theme(args.binary,nvim,env,cred)
            conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('theme workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,theme_verified=True,nvim_verified=bool(nvim))
        if scene=='hex-inline':
            from sync_st import hex_inline
            hex_inline(lib,conn,cw,ch,cols);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('hex input workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,inline_verified=True)
        if scene=='cursor-contrast':
            from sync_st import cursor_contrast
            result=cursor_contrast(lib,conn,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('cursor contrast workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,cases=result)
        if scene=='cursor-blink':
            from sync_st import cursor_blink
            result=cursor_blink(lib,conn,cw,ch,p.pid);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('cursor workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,**result)
        if scene=='overhang':
            from sync_st import overhang
            digest=overhang(lib,conn,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('overhang workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,cell=[cw,ch],raster=digest)
        if scene=='underline-ink':
            from sync_st import underline_ink
            result=underline_ink(lib,conn,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('underline workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,**result)
        if scene=='sync':
            from sync_st import check
            check(lib,conn,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('sync workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,sync_verified=True)
        if scene=='wheel':
            from history_st import check_wheel
            check_wheel(lib,conn,cw,ch,rows);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('wheel workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,wheel_verified=True)
        if scene=='clipboard':
            from clipboard_st import check
            check(conn,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('clipboard workload exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,clipboard_verified=True)
        if scene=='file-drop':
            from dnd_st import check
            check(conn,cred,env,cw,ch);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('drop child exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,drop_verified=True)
        if scene=='links':
            from links_st import check
            result=check(lib,conn,linklog,grid,cw,ch)
            assert p.poll() is None, 'opener exit closed the terminal'
            p.terminate();p.wait(4)
            return dict(type='trial',scene=scene,rep=rep,**result)
        if scene=='keyboard':
            from keys_st import check
            results=check(lib,conn,args.require_kitty);conn.send(b'exit')
            if p.wait(4)!=0:raise RuntimeError('keyboard child exited unsuccessfully')
            return dict(type='trial',scene=scene,rep=rep,keyboard=results)
        if bulk:
            from bulk_st import measure
            dt,info=measure(lib,fd,conn,start,args.bulk_mib,scene=='bulk-input')
        elif scene.startswith('resize-'):
            from resize_st import resize_test
            info,lat,extra=resize_test(lib,fd,conn,scene,args.width,args.height)
        elif scene.startswith('cell-'):
            # Count distinct producer sequence numbers seen in the window, never rectangles.
            seen=set();completion=False;last=0
            while not completion:
                ready=select.select([conn,fd],[],[],args.seconds+5)[0]
                if not ready:raise RuntimeError('timed out waiting for cell sequence')
                if conn in ready:info=json.loads(conn.recv(8192));completion=True
                if lib.marker_changed():
                    value=lib.marker_pixel()
                    if value>>16==173:seen.add(value&65535);last=value&65535
            time.sleep(.055);value=lib.marker_pixel();last=value&65535
            if value>>16!=173 or last!=info['producer_frames']:raise RuntimeError('wrong final cell ID')
            seen.add(last);extra.update(observed_ids=len(seen),observed_fraction=len(seen)/last,last_id=last)
        elif scene.startswith('input'):
            pressed=[]
            if lib.marker_pixel()!=0x1020f0:raise RuntimeError('wrong initial input marker')
            rng=random.Random(args.seed+rep)
            for i in range(args.keys):
                # Vary phase relative to scroll frames/timers, one key outstanding.
                time.sleep(rng.uniform(.033,.095));lib.changes();t=time.monotonic_ns();lib.press();pressed.append(t);target=0xf01020 if i%2==0 else 0x1020f0
                while True:
                    if lib.marker_changed() and lib.marker_pixel()==target:break
                    if time.monotonic_ns()-t>1_500_000_000:raise RuntimeError('no changed pixel after key')
                    select.select([fd],[],[],.02)
                lat.append((time.monotonic_ns()-t)/1e6)
            conn.send(b'stop')
        # Drain the observer's X socket during autonomous scenes: a whole
        # CAVA frame can now generate several damage rectangles, not one.
        limit=time.monotonic()+args.seconds+5
        while info is None:
            ready=select.select([fd,conn],[],[],max(0,limit-time.monotonic()))[0]
            if not ready or time.monotonic()>limit:raise RuntimeError('timed out waiting for workload')
            if fd in ready:lib.changes()
            if conn in ready:info=json.loads(conn.recv(32768))
        if not bulk:
            if not scene.startswith('cell-'):time.sleep(.055)
            dt=time.monotonic()-start
        b=cp();g1=gpu(xs);damage,area,full,bursts=(a-b for a,b in zip(counters(),d0));m=pss_kib(p.pid)
        if scene.startswith('input') and info['keys']!=args.keys:raise RuntimeError('lost input event')
        if args.clean_latency:
            reads=info.pop('app_read_ns')
            if len(reads)!=len(pressed) or any(r<t for r,t in zip(reads,pressed)):
                raise RuntimeError('unpaired PTY input')
            extra['key_to_app_ms']=[(r-t)/1e6 for t,r in zip(pressed,reads)]
            if trace:
                trace.seek(0);flushes=[v for v, in struct.iter_unpack('=Q',trace.read())]
                if len(flushes)!=len(pressed) or any(f<r for f,r in zip(flushes,reads)):
                    raise RuntimeError('unpaired echo/flush: use the st-flush-trace build')
                extra['key_to_flush_ms']=[(f-t)/1e6 for t,f in zip(pressed,flushes)]
        if args.verify_screen and (bulk or scene.startswith('chat-') or scene in ('llm-stream','input-stream')):
            before=lib.screen_hash();conn.send(b'reference')
            if conn.recv(32)!=b'painted':raise RuntimeError('missing reference')
            time.sleep(.10);after=lib.screen_hash()
            if not before or before!=after:raise RuntimeError(f'{scene}: incremental/repaint RGB mismatch {before:x}/{after:x}')
            extra['verified_rgb']=hex(after)
        if audio_pid is not None:
            if damage<1:raise RuntimeError('CAVA produced no window damage')
            extra['cava_cpu']=100*(cpu(audio_pid)-audio_cpu0)/dt
        row=dict(type='trial',scene=scene,rep=rep,elapsed=dt,grid=grid,pss_kib=m,st_cpu=100*(b[0]-a[0])/dt,
                 x_cpu=None if a[1] is None else 100*(b[1]-a[1])/dt,app_cpu=100*(b[2]-a[2])/dt,
                 x_gpu=None if g is None or g1 is None else (g1-g)/1e7/dt,full_updates=full/dt,damage_bursts_hz=bursts/dt,damage_rects=damage,damage_pixels=area,latency_ms=lat,**info,**extra)
        conn.send(b'exit')
        if p.wait(4)!=0:raise RuntimeError(f'{scene}: workload exited unsuccessfully')
        return row
    finally:
        if conn:conn.close()
        server.close()
        if p and p.poll() is None:p.kill();p.wait()
        if trace:trace.close()
        if linktmp:linktmp.cleanup()
        if scene=='theme':load('')
        lib.finish()

def main():
    clean=os.getenv('BENCH_CLEAN_LATENCY')=='1'
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--binary',type=Path,required=True);ap.add_argument('--scenes',nargs='+',choices=SCENES+('cursor-contrast','hex-inline','newterm','cursor-blink','line-spacing','overhang-grid','overhang','wheel','clipboard','theme','links','underline-ink','underline-rows','file-drop','cyrillic-digit','shade-grid','round-frames','double-grid','frame-grid','braille-wave','cava-60','cava-120','keyboard','keyboard-apps','sync','bulk-log','bulk-input','history-input','history-subcell','history-drag','history-anchor'),default=['input','input-stream'] if clean else list(SCENES))
    for k,v in [('width',2560),('height',1440),('hz',60),('repeat',3),('keys',50),('seed',42)]:ap.add_argument('--'+k,type=int,default=v)
    ap.add_argument('--frame-hz',type=int,default=120,help='terminal cap (ST_FRAME_HZ); 0 tests RandR auto, independent of producer Hz')
    ap.add_argument('--startup-style',choices=('regular','bold','italic','bolditalic'),default='regular',help='font used in the first visible shell prompt')
    ap.add_argument('--real-cava',action='store_true',help='include both optional real CAVA scenes')
    ap.add_argument('--require-kitty',action='store_true',help='keyboard scenario: require all five Kitty Keyboard enhancements')
    ap.add_argument('--verify-screen',action='store_true',help='untimed final RGB comparison with full repaint for chat and LLM stream')
    ap.add_argument('--history-lines',type=int,default=4000,help='numbered build records before the identical visible tail; use 0 as control')
    ap.add_argument('--bulk-mib',type=int,default=32,choices=range(1,129),metavar='1..128',help='numbered log payload size')
    ap.add_argument('--trace-flush',action='store_true',help='capture echo XFlush with the separate st-flush-trace binary')
    ap.add_argument('--idle-seconds',type=float,default=4,help='window-stack idle interval per 1/2/8 processes')
    ap.add_argument('--seconds',type=float,default=5);ap.add_argument('--font',default='DejaVu Sans Mono:pixelsize=13');ap.add_argument('--server-pid',type=int,default=os.getenv('BENCH_XPID'));args=ap.parse_args();args.binary=args.binary.resolve()
    if min(args.width,args.height,args.keys,args.repeat,args.hz,args.seconds)<=0:ap.error('expected positive settings')
    if not 0<=args.history_lines<=60000:ap.error('invalid number of history records')
    if 'history-anchor' in args.scenes and args.history_lines<args.height//2:ap.error('history-anchor requires several pages of history')
    args.clean_latency=clean
    if clean and (set(args.scenes)-{'input','input-stream','input-scroll'} or args.verify_screen or args.real_cava or args.keys>512):
        ap.error('latency suite: input scenes only, no full-screen verification, max 512 keys/trial')
    if args.trace_flush and not clean:ap.error('--trace-flush requires the dedicated latency suite')
    if not 0<=args.frame_hz<=1000:ap.error('--frame-hz must be 0..1000')
    if args.real_cava:args.scenes=list(dict.fromkeys([*args.scenes,'cava-60','cava-120']))
    if args.require_kitty and 'keyboard' not in args.scenes:ap.error('--require-kitty needs --scenes keyboard')
    if args.idle_seconds<=0 or args.seconds*120>=65536:ap.error('invalid duration for unique cell frame IDs')
    print(json.dumps(dict(type='meta',schema=2,host=platform.node(),kernel=platform.release(),server=os.getenv('BENCH_SERVER'),driver=os.getenv('BENCH_DRIVER'),sha256=hashlib.sha256(args.binary.read_bytes()).hexdigest(),args=vars(args)),default=str),flush=True)
    order=list(args.scenes);rng=random.Random(args.seed)
    for rep in range(args.repeat):
        rng.shuffle(order)
        for scene in order:print(json.dumps(test(args,scene,rep)),flush=True)

if __name__=='__main__':main()
