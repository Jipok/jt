#!/usr/bin/env python3
"""First, second and eighth independent windows; start->map vs first actual output."""
import ctypes as C
import os
import select
import subprocess as sp
import time

from metrics import cpu,pss_kib


def newterm(args,lib,creds,env):
    from pathlib import Path
    from tempfile import TemporaryDirectory
    from keyboard_apps_st import wait_for
    if not os.getenv('BENCH_SERVER'):raise RuntimeError('needs an isolated display')
    with TemporaryDirectory(dir=env['HOME']) as tmp:
        root=Path(tmp);work=root/'\u043f\u0430\u043f\u043a\u0430 \u0441 \u043f\u0440\u043e\u0431\u0435\u043b\u043e\u043c';work.mkdir()
        shell=root/'shell';shell.write_text('#!/bin/sh\npwd -P > "$TESTDIR/cwd-$PPID"\nexec /bin/sh\n');shell.chmod(0o755)
        if creds:os.chown(root,creds['user'],creds['group'])
        opts=dict(env,SHELL=str(shell),TESTDIR=tmp,WORK=str(work))
        p=sp.Popen([args.binary,'-e','sh','-c','cd "$WORK" && touch "$TESTDIR/ready" && read hold'],env=opts,**creds)
        children=set()
        try:
            wait_for(lib.mapped,'no initial window');wait_for((root/'ready').exists,'no initial cwd')
            def launch():
                lib.key_focus(1)
                for name,down in [('Super_L',1),('Shift_L',1),('Return',1),('Return',0),('Shift_L',0),('Super_L',0)]:lib.key_state(name.encode(),down)
                wait_for(lambda:any(f.stat().st_size for f in root.glob('cwd-*')),'no fresh shell')
                record=next(root.glob('cwd-*'));pid=int(record.name[4:]);children.add(pid)
                assert record.read_text().rstrip('\n')==str(work) and Path(f'/proc/{pid}/exe').samefile(args.binary)
                record.unlink();return pid
            child=launch();os.kill(child,15)
            wait_for(lambda:not Path(f'/proc/{child}').exists(),'second window was not reaped');children.remove(child)
            assert p.poll() is None
            child=launch();p.terminate();p.wait(2)
            assert os.getsid(child)==child and Path(f'/proc/{child}/exe').samefile(args.binary)
            return dict(local_cwd=True,independent=True)
        finally:
            for pid in children:
                try:os.kill(pid,15)
                except ProcessLookupError:pass
            if p.poll() is None:p.terminate();p.wait(2)


def measure(args,lib,creds,env):
    # A shell builtin prints a known marker and blocks on the PTY (no Python startup).
    sgr={'regular':0,'bold':1,'italic':3,'bolditalic':'1;3'}[args.startup_style]
    cmd=rf"printf '\033[?25l\033[H\033[{sgr};48;2;240;16;32m $ \033[0m'; read hold"
    procs=[];rows=[]
    try:
        for i in range(1,9):
            start=time.monotonic();p=sp.Popen([args.binary,'-g','80x24','-f',args.font,'-e','/bin/sh','-c',cmd],env=env,**creds);procs.append(p)
            while not lib.mapped():
                if p.poll() is not None or time.monotonic()-start>4:raise RuntimeError('no new window')
                time.sleep(.0003)
            mapped=time.monotonic()
            while lib.sample(3,3)!=0xf01020:
                if time.monotonic()-start>5:raise RuntimeError('window mapped without first output')
                time.sleep(.0003)
            visible=time.monotonic();time.sleep(.075)
            if i not in (1,2,8):continue
            x=args.server_pid;st0=sum(cpu(q.pid) for q in procs);x0=cpu(x);t=time.monotonic();time.sleep(args.idle_seconds);dt=time.monotonic()-t
            rows.append(dict(windows=i,map_ms=1000*(mapped-start),visible_ms=1000*(visible-start),total_pss_kib=sum(pss_kib(q.pid) for q in procs),
                             idle_seconds=dt,st_cpu=100*(sum(cpu(q.pid) for q in procs)-st0)/dt,x_cpu=None if x0 is None else 100*(cpu(x)-x0)/dt))
        if args.verify_screen:  # Only after the last timing; identify the actual prompt image.
            w,h=C.c_int(),C.c_int();assert lib.geometry(C.byref(w),C.byref(h))
            lib.prepare(w.value,h.value);rows[-1]['prompt_rgb']=hex(lib.screen_hash())
        return dict(windows=rows)
    finally:
        for p in procs:
            if p.poll() is None:p.terminate()
        for p in procs:
            try:p.wait(2)
            except sp.TimeoutExpired:p.kill();p.wait()
