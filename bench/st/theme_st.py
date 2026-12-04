import ctypes as C
import json
import os
import subprocess as sp
import time


def load(resources):
    if not os.getenv('BENCH_SERVER'):
        raise RuntimeError('theme test needs an isolated display')
    sp.run([os.getenv('BENCH_XRDB','xrdb'),'-nocpp','-load','-'],input=resources.encode(),check=True)


def check(lib,sock):
    def send(data):
        sock.send(b'write:'+data);assert sock.recv(32)==b'listening'
        return bytes.fromhex(json.loads(sock.recv(4096)))
    def pixel(want):
        end=time.monotonic()+1
        while lib.marker_pixel()!=want:
            if time.monotonic()>end:raise AssertionError(('expected pixel',hex(want),hex(lib.marker_pixel())))
            time.sleep(.005)
    query=b'\033]4;1;?\a'
    red=b'\033]4;1;rgb:ffff/0000/0000\a'
    green=red.replace(b'ffff/0000',b'0000/ffff')
    blue=red.replace(b'ffff/0000/0000',b'0000/0000/ffff')
    assert send(b'\033[?25l\033[H\033[41m \033[0m'+query)==red,'startup palette not loaded'
    hints=(C.c_int*4)();assert lib.grid_hints(hints) and hints[:2]==[14,14]
    pixel(0xff0000)
    assert send(b'\033]4;1;#00ff00\a'+query)==green
    pixel(0x00ff00)
    load('st.color1: #0000ff\nst.background: #ffffff\n')
    assert send(query)==green,'reload discarded OSC override'
    assert send(b'\033]104;1\a'+query)==blue
    pixel(0x0000ff)
    load('st.color1: #ff0000\n');pixel(0xff0000)
    assert send(b'\033]4;1;#00ff00\a'+query)==green
    pixel(0x00ff00);send(b'\033]104\a');pixel(0xff0000)
    assert lib.grid_hints(hints) and hints[:2]==[14,14], 'palette reload resized grid'

    mode=b'\033[?2031'; query=b'\033[?996n'
    dark=b'\033[?997;1n';light=b'\033[?997;2n'
    assert send(query)==dark, 'missing private theme DSR'
    assert send(mode+b'$p')==mode+b';2$y'
    assert send(mode+b'h'+mode+b'$p')==mode+b';1$y'
    assert send(b'\033]11;#ffffff\a'+query)==dark, 'OSC changed the user preference'
    load('st.background: #ffffff\n');assert send(b'')==light
    load('st.background: #ffffff\nst.color3: #663322\n');assert send(b'')==light
    load('st.background: #ffffff\nst.color3: #663322\nst.unrelated: 1\n');assert not send(b'')
    assert send(query)==light
    assert not send(mode+b'l');load('st.background: #000000\n');assert not send(b'')
    assert send(query)==dark
    assert send(mode+b'h\033c'+mode+b'$p')==mode+b';2$y', 'RIS retained subscription'


def nvim_theme(binary,nvim,env,cred):
    """Inspect the option in a second, unconfigured TUI, not a headless editor."""
    from pathlib import Path
    log=Path(env['HOME'])/'observed-background'
    timer="call timer_start(50, {-> writefile([&background], $ST_BACKGROUND_LOG)}, {'repeat': -1})"
    env=dict(env, ST_BACKGROUND_LOG=str(log), NVIM_LOG_FILE=str(log.with_suffix('.log')),
             XDG_STATE_HOME=env['HOME'], XDG_CACHE_HOME=env['HOME'])
    p=sp.Popen([binary,'-e',nvim,'--clean','-c',timer],env=env,**cred)
    try:
        for bg,color in [('dark','#000000'),('light','#ffffff'),('dark','#101010')]:
            load(f'st.background: {color}\n')
            end=time.monotonic()+4
            while True:
                value=log.read_text().strip() if log.exists() else None
                if value==bg:break
                if p.poll() is not None or time.monotonic()>=end:raise AssertionError((bg,value))
                time.sleep(.05)
    finally:
        p.terminate();p.wait(3)
        log.unlink(missing_ok=True)
