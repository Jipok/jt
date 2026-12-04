#!/usr/bin/env python3
"""First, second and eighth independent windows; start->map vs first actual output."""
import ctypes as C
import os
import select
import subprocess as sp
import time

from metrics import cpu,pss_kib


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
