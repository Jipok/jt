"""Protocol correctness, not throughput. Only change XKB on a disposable display."""
import fcntl
import json
import os
import re
import select
import struct
import subprocess as sp
import termios
import time


def key_child(sock):
    sock.send(b'armed');assert sock.recv(4)==b'go'
    while True:
        msg=sock.recv(128)
        if msg==b'exit':return
        if msg==b'grid':
            size=fcntl.ioctl(0,termios.TIOCGWINSZ,b'\0'*8)
            sock.send(json.dumps(struct.unpack('HHHH',size)).encode());continue
        if msg.startswith(b'write:'):os.write(1,msg[6:])
        sock.send(b'listening');out=b''
        while select.select([0],[],[],.35 if msg==b'repeat' else .04 if out else .25)[0]:out+=os.read(0,4096)
        sock.send(json.dumps(out.hex()).encode())


def load_layout(symbols, extra=''):
    if not os.getenv('BENCH_SERVER'):
        raise RuntimeError('XKB smoke requires a dedicated bench display')
    spec='xkb_keymap { xkb_keycodes { include "evdev+aliases(qwerty)" }; xkb_types { include "complete" }; xkb_compatibility { include "complete" }; xkb_symbols { include "pc+'+symbols+'+inet(evdev)" '+extra+' }; xkb_geometry { include "pc(pc105)" }; };'
    sp.run(['xkbcomp','-w','0','-',os.environ['DISPLAY']],input=spec.encode(),check=True)


def legacy_matrix(expect, modes, send):
    import curses
    from pathlib import Path
    import tempfile

    # Compare against this checkout's compiled terminfo, not the host's entry.
    with tempfile.TemporaryDirectory() as tmp:
        sp.run(['tic','-x','-o',tmp,str(Path(__file__).resolve().parents[2]/'st.info')],check=True)
        old=os.environ.get('TERMINFO');os.environ['TERMINFO']=tmp
        try:curses.setupterm('st-256color')
        finally:
            if old is None:os.environ.pop('TERMINFO')
            else:os.environ['TERMINFO']=old
    nav=[('Insert','2~','kich1','kIC'),('Delete','3~','kdch1','kDC'),
         ('Prior','5~','kpp','kPRV'),('Next','6~','knp','kNXT'),
         ('Home','1H','khome','kHOM'),('End','1F','kend','kEND'),
         ('Up','1A','kcuu1','kUP'),('Down','1B','kcud1','kDN'),
         ('Left','1D','kcub1','kLFT'),('Right','1C','kcuf1','kRIT')]
    fn=[(f'F{i}',code,'', '') for i,code in enumerate(
        ('1P','1Q','1R','1S','15~','17~','18~','19~','20~','21~','23~','24~'),1)]
    keys=nav+fn+[('KP_'+name,code,cap,shift) for name,code,cap,shift in nav]
    modifiers=('Shift_L','Alt_L','Control_L','Super_L')
    def chord(name, mask=0):
        held=[key for i,key in enumerate(modifiers) if mask & (1<<i)]
        send(*[(key,1) for key in held],(name,1),(name,0),*[(key,0) for key in reversed(held)])
    # Default XKB function-key bindings, before disabling VT switching for the matrix.
    for name,mask,want in [('F2',5,b'\x1b[1;6Q'),('F4',3,b'\x1b[1;4S'),('F1',8,b'\x1b[1;9P')]:
        expect(want,lambda:chord(name,mask))
    # Do not let the X server consume Ctrl+Alt+Fn as VT switches.
    load_layout('us',' '.join(f'replace key <FK{i:02}> {{ type="ONE_LEVEL", [ F{i} ] }};' for i in range(1,13)))
    count=0
    for cursor in (False,True):
        for keypad in (False,True):
            assert modes(b'\x1b[?1049h'+(b'\x1b[?1h' if cursor else b'\x1b[?1l')+(b'\x1b=' if keypad else b'\x1b>')+b'\x1b[?u')==[0]
            for mask in range(16):
                cases=[]
                for name,code,cap,shift in keys:
                    if name=='Insert' and mask==1:continue # local paste
                    base,end=code[:-1],code[-1]
                    kpapp=keypad and not mask and name in ('KP_Up','KP_Down','KP_Left','KP_Right')
                    if mask:want=f'\x1b[{base};{mask+1}{end}'.encode()
                    elif kpapp:want=b'\x1bO'+dict(KP_Up=b'x',KP_Down=b'r',KP_Left=b't',KP_Right=b'v')[name]
                    elif end=='~':want=f'\x1b[{code}'.encode()
                    else:want=f'\x1b{"O" if cursor or name.startswith("F") else "["}{end}'.encode()
                    if name.startswith('F'):
                        index={0:0,1:12,4:24,5:36,2:48,3:60}.get(mask)
                        if index is not None and index+int(name[1:])<=63:
                            assert curses.tigetstr(f'kf{index+int(name[1:])}')==want
                    elif mask and mask<8:
                        assert curses.tigetstr(shift+(str(mask+1) if mask!=1 else ''))==want
                    elif not mask and cursor and not kpapp:
                        assert curses.tigetstr(cap)==want
                    cases.append((name,want))
                expect(b''.join(want for _,want in cases),lambda:[chord(name,mask) for name,_ in cases])
                count+=len(cases)
    assert modes(b'\x1b[?1049l\x1b[?1l\x1b>\x1b[?u')==[0]
    # Without the alternate screen, Shift+PageUp/Down belong to history.
    expect(b'',lambda:[chord(name,1) for name in ('Prior','Next')])
    # Legacy control characters and numeric keypad remain ordinary text.
    for name,mask,want in [('BackSpace',0,b'\x7f'),('BackSpace',4,b'\x08'),
        ('BackSpace',2,b'\x1b\x7f'),('BackSpace',6,b'\x1b\x08'),
        ('Return',2,b'\x1b\r'),('Tab',1,b'\x1b[Z'),('KP_Enter',0,b'\r')]:
        expect(want,lambda:chord(name,mask))
    chord('Num_Lock')
    expect(b'1+.',lambda:[chord(k) for k in ('KP_1','KP_Add','KP_Decimal')])
    assert modes(b'\x1b=\x1b[?u')==[0]
    expect(b'1+.\x1bOM',lambda:[chord(k) for k in ('KP_1','KP_Add','KP_Decimal','KP_Enter')])
    chord('Num_Lock',5) # st's internal application keypad override
    chord('Num_Lock')   # the XKB Num Lock also toggled, restore numeric keys
    expect(b'\x1bOq\x1bOk\x1bOn',lambda:[chord(k) for k in ('KP_1','KP_Add','KP_Decimal')])
    chord('Num_Lock',5)
    expect(b'\x1bOu',lambda:chord('KP_Begin'))
    assert modes(b'\x1b>\x1b[?u')==[0]
    load_layout('us')
    return count


def check(lib,sock,strict):
    # Reinstall the same fixed evdev/pc105 map, varying only the order of groups.
    results=[]
    def capture(msg=b'key',action=None):
        sock.send(msg);assert sock.recv(32)==b'listening'
        if action:action()
        return bytes.fromhex(json.loads(sock.recv(4096)))
    for symbols,ru,us in (('us+ru:2',1,0),('ru+us:2',0,1),('ru',0,None)):
        load_layout(symbols)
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
        # Fill the 16-entry main stack past capacity. Only modes 2..17 survive.
        pushes=b''.join(f'\x1b[>{n}u'.encode() for n in range(1,18))
        pop=b'\x1b[<u'+query
        assert modes(pushes+query)==[17]
        assert modes(pop*8)==list(range(16,8,-1))
        assert modes(pop*8)==[*range(8,1,-1),0]
        # Overflow on main must not evict the saved alternate-screen mode.
        assert modes(b'\x1b[?1049h'+query+b'\x1b[>u'+query+pop+b'\x1b[?1049l'+query)==[31,0,31,0]
        assert modes(b'\x1b[>8u\x1bc'+query+b'\x1b[?1049h'+query+b'\x1b[?1049l')==[0,0]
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

        def tap(name):
            send((name,1),(name,0))
        assert modes(b'\x1b[=3u'+query)==[3]
        # Match the wire format, not just the numeric prefix (F3 and Enter both use 13).
        functions = [('F1','1P'), ('F2','1Q'), ('F3','13~'), ('F4','1S'),
                     *[(f'F{i}',f'{n}~') for i,n in enumerate((15,17,18,19,20,21,23,24),5)],
                     ('Insert','2~'), ('Delete','3~'), ('Prior','5~'), ('Next','6~'),
                     ('Up','1A'), ('Down','1B'), ('Right','1C'), ('Left','1D'),
                     ('Home','1H'), ('End','1F')]
        for name, encoding in functions:
            num, end = encoding[:-1], encoding[-1]
            press = '' if num == '1' else num
            expect(f'\x1b[{press}{end}\x1b[{num};1:3{end}'.encode(),lambda:tap(name))
            # The release carries the modifiers still held at that instant.
            for ctrl_first in (False,True):
                releases = ('Control_L',name) if ctrl_first else (name,'Control_L')
                expect(f'\x1b[{num};5{end}\x1b[{num};{1 if ctrl_first else 5}:3{end}'.encode(),
                       lambda:send(('Control_L',1),(name,1),(releases[0],0),(releases[1],0)))
        expect(b'\r',lambda:tap('Return'))
        expect(b'1+',lambda:(tap('Num_Lock'),tap('KP_1'),tap('KP_Add')))
        assert modes(b'\x1b[=31u'+query)==[31]
        keypad=expect(b'\x1b[57400;129;49u\x1b[57400;129:3u',lambda:tap('KP_1'))
        tap('Num_Lock')
        assert modes(b'\x1b[=3u'+query)==[3]
        expect(b'\x1b[57423u\x1b[57423;1:3u',lambda:tap('KP_Home'))
        assert modes(b'\x1b[=2u'+query)==[2]
        for name, encoding in functions[12:]:
            num, end = encoding[:-1], encoding[-1]
            press = '' if num == '1' else num
            expect(f'\x1b[{press}{end}\x1b[{num};1:3{end}'.encode(),lambda:tap('KP_'+name))
        expect(b'\r',lambda:tap('KP_Enter'))
        assert modes(b'\x1b[=31u'+query)==[31]
        load_layout('fr(basic)', 'replace key <FK12> { [ XF86MediaPlayPause ] };')
        def euro():
            send(('ISO_Level3_Shift',1));tap('e');send(('ISO_Level3_Shift',0))
        azerty=expect(b'\x1b[97::113;1;97u\x1b[97::113;1:3u',lambda:lib.typed(lib.physical_q(),0,0,0))
        altgr=expect(b'\x1b[57453u\x1b[101;1;8364u\x1b[101;1:3u\x1b[57453;1:3u',euro)
        media=expect(b'\x1b[57437u\x1b[57437;1:3u\x1b[57430u\x1b[57430;1:3u',
                     lambda:(tap('XF86AudioRecord'),tap('XF86MediaPlayPause')))
        assert modes(b'\x1b[=1u'+query)==[1]
        expect('€'.encode(),euro)
        assert modes(b'\x1b[<u'+query)==[0]
        expect('€'.encode(),euro)
        expect(b'\x1bOR',lambda:tap('F3'))
        load_layout('us')
        # Legacy Delete must agree with kdch1 regardless of application keypad mode.
        for keypad_mode in (b'\x1b=', b'\x1b>'):
            assert modes(keypad_mode+query)==[0]
            for name in ('Delete','KP_Delete'):
                expect(b'\x1b[3~',lambda:tap(name))
        results[-1]['legacy_matrix']=legacy_matrix(expect,modes,send)
        # These pairs share one byte in legacy mode. Check both sides of negotiation.
        pairs = [('Tab','i',105,b'\t'), ('Return','m',109,b'\r'), ('Escape','bracketleft',91,b'\x1b')]
        def ctrl(name):
            send(('Control_L',1),(name,1),(name,0),('Control_L',0))
        def grid():
            sock.send(b'grid');return json.loads(sock.recv(128))
        def cell_height(size):
            return size[3]//size[0]
        for flags in (0,31):
            assert modes(f'\x1b[={flags}u'.encode()+query)==[flags]
            mods=capture(action=lambda:send(('Control_L',1),('Control_L',0)))
            baseline=grid()
            for inc,dec in (('equal','minus'),('KP_Add','KP_Subtract')):
                # Font metrics can stay unchanged over a single pixel of zoom.
                for _ in range(3):expect(mods,lambda:ctrl(inc))
                assert cell_height(grid())>cell_height(baseline)
                for _ in range(3):expect(mods,lambda:ctrl(dec))
                assert grid()==baseline
                for _ in range(3):expect(mods,lambda:ctrl(dec))
                assert cell_height(grid())<cell_height(baseline)
                expect(mods,lambda:ctrl('0'));assert grid()==baseline
        assert modes(b'\x1b[=0u'+query)==[0]
        for request,flags in ((b'',0),(b'\x1b[>3u',3),(b'\x1b[<u',0)):
            assert modes(request+query)==[flags]
            for plain, modified, n, legacy in pairs:
                expect(b'\x1b[27u\x1b[27;1:3u' if flags and plain=='Escape' else legacy,lambda:tap(plain))
                expect(f'\x1b[{n};5u\x1b[{n};5:3u'.encode() if flags else legacy,lambda:ctrl(modified))
        # A local Unicode commit has no Return key (or release); prior modifier
        # presses must still have matching releases even with all Kitty flags.
        def chord(u):
            send(('Control_L',1),('Shift_L',1));tap(u);send(('Shift_L',0),('Control_L',0))
        def entry(u,*digits):
            chord(u)
            for name in digits:tap(name)
        for flags in (0,3,31):
            assert modes(f'\x1b[={flags}u'.encode()+query)==[flags]
            mods=capture(action=lambda:send(('Control_L',1),('Shift_L',1),('Shift_L',0),('Control_L',0)))
            text=b'\x1b[0;1;11041u' if flags==31 else '⬡'.encode()
            expect(mods+text,lambda:entry('u','2','b','2','0','BackSpace','1','Return'))
            expect(mods,lambda:entry('u','d','8','0','0','Return','Escape'))
        assert modes(b'\x1b[=0u'+query)==[0]
        expect('🙂'.encode(),lambda:entry('u','1','f','6','4','2','Return'))
        load_layout('ru')
        expect('⬡'.encode(),lambda:entry('Cyrillic_ghe','2','Cyrillic_i','2','1','Return'))
        load_layout('us(dvorak)')
        assert modes(b'\x1b[>31u'+query)==[31]
        dvorak=expect(b'\x1b[39::113;1;39u\x1b[39::113;1:3u',lambda:lib.typed(lib.physical_q(),0,0,0))
        assert modes(b'\x1b[<u'+query)==[0]
        results.append(dict(groups='non-qwerty',legacy=True,flags=31,kitty_pass=True,
                            keypad_hex=keypad,azerty_hex=azerty,altgr_hex=altgr,media_hex=media,dvorak_hex=dvorak))
    if strict and not all(r['kitty_pass'] for r in results):raise RuntimeError('missing requested kitty layout/modified-key support: '+repr(results))
    return results
