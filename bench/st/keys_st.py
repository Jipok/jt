"""Protocol correctness, not throughput. Only change XKB on a disposable display."""
import json
import os
import re
import select
import subprocess as sp
import time


def key_child(sock):
    sock.send(b'armed');assert sock.recv(4)==b'go'
    while True:
        msg=sock.recv(128)
        if msg==b'exit':return
        if msg.startswith(b'write:'):os.write(1,msg[6:])
        sock.send(b'listening');out=b''
        while select.select([0],[],[],.35 if msg==b'repeat' else .04 if out else .25)[0]:out+=os.read(0,4096)
        sock.send(json.dumps(out.hex()).encode())


def check(lib,sock,strict):
    if not os.getenv('BENCH_SERVER'):raise RuntimeError('XKB smoke requires a dedicated bench display')
    # Reinstall the same fixed evdev/pc105 map, varying only the order of groups.
    results=[]
    def capture(msg=b'key',action=None):
        sock.send(msg);assert sock.recv(32)==b'listening'
        if action:action()
        return bytes.fromhex(json.loads(sock.recv(4096)))
    for symbols,ru,us in (('us+ru:2',1,0),('ru+us:2',0,1),('ru',0,None)):
        spec='xkb_keymap { xkb_keycodes { include "evdev+aliases(qwerty)" }; xkb_types { include "complete" }; xkb_compatibility { include "complete" }; xkb_symbols { include "pc+'+symbols+'+inet(evdev)" }; xkb_geometry { include "pc(pc105)" }; };'
        sp.run(['xkbcomp','-w','0','-',os.environ['DISPLAY']],input=spec.encode(),check=True)
        code=lib.physical_q()
        if not code:raise RuntimeError('no XKB AD01 key')
        def key(group,enter=False,shift=False,ctrl=False):return capture(action=lambda:lib.typed(0 if enter else code,group,int(shift),int(ctrl)))
        latin=key(us) if us is not None else None;russian=key(ru)
        if latin not in (None,b'q') or russian!='\u0439'.encode():raise RuntimeError(f'legacy layout check failed: {latin!r} {russian!r}')
        answer=capture(b'write:\x1b[>13u\x1b[?u'); flags=re.search(rb'\x1b\[\?(\d+)u',answer);bits=int(flags[1]) if flags else 0
        alt=key(ru);ctrl=key(ru,ctrl=True);enter=key(ru,enter=True,shift=True)
        ok=(bits&13)==13 and re.search(rb'\x1b\[1081::113(?:;1)?u',alt) is not None and b'\x1b[1081::113;5u' in ctrl and b'\x1b[13;2u' in enter
        capture(b'write:\x1b[<u');restored=key(ru)
        if restored!='\u0439'.encode():raise RuntimeError('legacy input not restored')
        results.append(dict(groups=symbols,legacy=True,flags=bits,plain_hex=alt.hex(),ctrl_hex=ctrl.hex(),shift_enter_hex=enter.hex(),kitty_pass=ok))
    if strict:
        def modes(seq):
            return [int(n) for n in re.findall(rb'\x1b\[\?(\d+)u',capture(b'write:'+seq))]
        query=b'\x1b[?u'
        main=b'\x1b[=1u'+query+b'\x1b[=12;2u'+query+b'\x1b[=4;3u'+query
        alt=b'\x1b[?1049h'+query+b'\x1b[>31u'+query+b'\x1b[?1049l'+query
        if modes(main+alt)!=[1,13,9,0,31,9]:raise RuntimeError('bad keyboard flags or screen isolation')
        if modes(b'\x1b[>4u'+query+b'\x1b[<u'+query+b'\x1b[<99u'+query)!=[4,9,0]:raise RuntimeError('bad keyboard stack restoration')
        def send(*events):
            for name, down in events:lib.key_state(name.encode(),down)
        def expect(want,action):
            got=capture(action=action)
            if got!=want:raise RuntimeError(f'keyboard: wanted {want!r}, got {got!r}')
            return got.hex()
        assert modes(b'\x1b[>2u'+query)==[2]
        expect('\u0439'.encode()+b'\r\t\x7f\x1b[A\x1b[1;1:3A',lambda:send(*[
            (k,d) for k in ('Cyrillic_shorti','Return','Tab','BackSpace','Up') for d in (1,0)]))
        assert modes(b'\x1b[=31u'+query)==[31]
        text=expect(b'\x1b[1081::113;1;1081u\x1b[1081::113;1:3u',
                    lambda:send(('Cyrillic_shorti',1),('Cyrillic_shorti',0)))
        shift=expect(b'\x1b[57441;2u\x1b[1081:1049:113;2;1049u\x1b[1081:1049:113;2:3u\x1b[57441;1:3u',
                     lambda:send(('Shift_L',1),('Cyrillic_shorti',1),('Cyrillic_shorti',0),('Shift_L',0)))
        mods=expect(b'\x1b[57442;5u\x1b[57448;5u\x1b[57442;5:3u\x1b[57448;1:3u',
                    lambda:send(('Control_L',1),('Control_R',1),('Control_L',0),('Control_R',0)))
        def refocus():
            send(('Control_L',1));lib.key_focus(0)
            send(('Control_L',0),('Control_R',1));lib.key_focus(1)
            send(('Control_L',1),('Control_L',0),('Control_R',0))
        focus=expect(b'\x1b[57442;5u\x1b[57442;5u\x1b[57442;5:3u',refocus)
        def keepfocus():
            send(('Control_R',1));lib.key_focus(0);lib.key_focus(1);send(('Control_R',0))
        expect(b'\x1b[57448;5u\x1b[57448;1:3u',keepfocus)
        locks=expect(b'\x1b[57358;65u\x1b[57358;65:3u\x1b[57358;65u\x1b[57358;1:3u',
                     lambda:send(('Caps_Lock',1),('Caps_Lock',0),('Caps_Lock',1),('Caps_Lock',0)))
        sp.run(['xset','r','rate','100','30'],check=True)
        def hold():
            send(('Cyrillic_shorti',1));time.sleep(.28);send(('Cyrillic_shorti',0))
        repeat=capture(b'repeat',hold)
        if not re.fullmatch(rb'\x1b\[1081::113;1;1081u(?:\x1b\[1081::113;1:2;1081u)+\x1b\[1081::113;1:3u',repeat):
            raise RuntimeError(f'bad auto-repeat sequence {repeat!r}')
        results[-1].update(associated_hex=text,shifted_text_hex=shift,modifiers_hex=mods,
                           focus_hex=focus,locks_hex=locks,repeat_count=repeat.count(b':2;1081u'))
    if strict and not all(r['kitty_pass'] for r in results):raise RuntimeError('missing requested kitty layout/modified-key support: '+repr(results))
    return results
