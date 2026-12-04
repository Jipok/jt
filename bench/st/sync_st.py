"""DEC 2026 correctness on the actual PTY and displayed pixels; not a timing trial."""
import ctypes as C
import os
import select
import time
import unicodedata

from workload import ESC, HOME, RED, BLUE, put

BEGIN, END, QUERY = (ESC + s for s in (b'?2026h', b'?2026l', b'?2026$p'))

def child(sock):
    sock.send(b'armed')
    assert sock.recv(8) == b'go'
    while (data := sock.recv(1024)) != b'exit':
        if data == b'mouse':
            reply=b''
            while not reply.endswith(b'm'):
                assert select.select([0],[],[],1)[0], 'missing mouse report'
                reply+=os.read(0,64)
            sock.send(reply)
            continue
        put(data + QUERY)  # response fences parsing, not presentation
        reply = b''
        while not reply.endswith(b'y'):
            if not select.select([0], [], [], 1)[0]:
                raise RuntimeError('no DECRQM response')
            reply += os.read(0, 64)
        sock.send(reply)

def origin(lib, cw, ch, bx, by, color):
    # Locate the leading edge of a solid first cell; WM increments are not glyph metrics.
    mx,my=bx//2+cw//2,by//2+ch//2
    return (next(x for x in range(mx+1) if lib.sample(x,my)==color),
            next(y for y in range(my+1) if lib.sample(mx,y)==color))

def hex_inline(lib,sock,cw,ch,cols):
    from workload import at
    color=ESC+b'38;2;240;221;197;48;2;48;61;80m'
    ref,edit,edge=2,4,6; col=7; tick=0
    def frame(seq,typed=b''):
        nonlocal tick
        tick^=1;marker=0x1020f0 if tick else 0xf01020
        sock.send(BEGIN+HOME+(BLUE if tick else RED)+ESC+b'0m'+seq+END)
        assert sock.recv(128)==typed+ESC+b'?2026;2$y'
        until=time.monotonic()+1
        while lib.marker_pixel()!=marker:
            if time.monotonic()>until:raise AssertionError('missing frame')
            time.sleep(.005)
    frame(ESC+b'?25l'+color+at(ref,col)+ESC+b'4mu2b21'+ESC+b'24m'+at(edit,col)+b'HELLO'+at(edge,cols-4)+b'world'+at(edit,col))
    hints=(C.c_int*4)();assert lib.grid_hints(hints)
    ox,oy=origin(lib,cw,ch,*hints[:2],0x1020f0)
    def rect(row,x,n):
        buf=(C.c_uint*(cw*n*ch))();assert lib.rgb_rect(ox+(x-1)*cw,oy+(row-1)*ch,cw*n,ch,buf)
        return bytes(buf)
    def wait(row,x,n,want):
        until=time.monotonic()+1
        while rect(row,x,n)!=want:
            if time.monotonic()>until:raise AssertionError(('incorrect inline preview',row,x,n))
            time.sleep(.005)
    def tap(k):lib.key_state(k.encode(),1);lib.key_state(k.encode(),0)
    def begin():
        for k in (b'Control_L',b'Shift_L'):lib.key_state(k,1)
        tap('u')
        for k in (b'Shift_L',b'Control_L'):lib.key_state(k,0)
    sample=rect(ref,col,5);before=rect(edit,col,5);last=rect(edge,cols-4,5)
    begin();wait(edit,col,1,rect(ref,col,1))
    for k in '2b21':tap(k)
    wait(edit,col,5,sample)
    # Move the application cursor while the code is still being edited.
    frame(at(edge,cols));wait(edit,col,5,before);wait(edge,cols-4,5,sample)
    tap('BackSpace');wait(edge,cols-3,4,rect(ref,col,4))
    tap('Escape');wait(edge,cols-4,5,last)
    begin()
    for k in '2b21':tap(k)
    wait(edge,cols-4,5,sample);tap('Return');wait(edge,cols-4,5,last)
    frame(at(edit,col),'⬡'.encode())


def cursor_contrast(lib,sock,cw,ch):
    """Compare the displayed cursor with the actual cell it covers, not its SGR value."""
    from workload import at
    tick=0; report={}
    def frame(edit,reverse=False):
        nonlocal tick
        tick^=1; marker=0x1020f0 if tick else 0xf01020
        sock.send(BEGIN+ESC+b'0m'+HOME+(BLUE if tick else RED)+ESC+b'0m'+edit+END)
        assert sock.recv(64)==ESC+b'?2026;2$y'
        end=time.monotonic()+1
        while lib.marker_pixel()!=(marker^0xffffff if reverse else marker):
            if time.monotonic()>end:raise AssertionError('missing cursor contrast frame')
            time.sleep(.003)
    def osc(key,color):return f'\x1b]{key};#{color:06x}\a'.encode()
    def light(c):
        def lin(x):return x/12.92 if x<=.04045 else ((x+.055)/1.055)**2.4
        return .05+sum(w*lin(((c>>i)&255)/255) for i,w in [(16,.2126),(8,.7152),(0,.0722)])
    dark,pale=0x181b20,0xcedbf2
    frame(ESC+b'?25l'+osc(11,dark)+osc(12,pale)+osc('4;1',dark)+osc('4;9',pale)+osc('4;2',pale)+osc('4;3',dark))
    hints=(C.c_int*4)();assert lib.grid_hints(hints)
    ox,oy=origin(lib,cw,ch,*hints[:2],0x1020f0); pos=at(3,3)
    def cell(row=3):
        buf=(C.c_uint*(cw*ch))();assert lib.rgb_rect(ox+2*cw,oy+(row-1)*ch,cw,ch,buf);return list(buf)
    def check(label,sgr,want=None,style=2,reverse=False,glyph=b' '):
        frame(ESC+b'?25l'+pos+ESC+sgr+b'm'+glyph+pos,reverse);under=set(cell());assert len(under)==1;bg=under.pop()
        frame(pos+ESC+f'{style} q'.encode()+ESC+b'?25h',reverse);colors=set(cell())-{bg}
        assert len(colors)==1, (label,'cursor invisible',hex(bg),colors)
        fill=colors.pop(); a,b=sorted((light(bg),light(fill)))
        assert b/a>=2.99 and (want is None or fill==want),(label,hex(bg),hex(fill),b/a)
        frame(at(4,4),reverse);assert set(cell())=={bg}, (label,'stale cursor after move')
        report[label]=[f'{bg:06x}',f'{fill:06x}',round(b/a,2)]
    def ink(sgr):
        frame(pos+ESC+sgr+b';48;2;0;0;0mH')
        return cell()
    for weight in (b'',b'1;'):
        normal=ink(weight+b'31'); bright=ink(weight+b'91')
        assert normal==ink(weight+b'38;2;24;27;32') and bright==ink(weight+b'38;2;206;219;242')
        assert normal!=bright and any(normal), 'missing glyph or indistinguishable test colors'
    check('ordinary',b'31;43',pale)
    check('exact',b'48;2;206;219;242',dark)
    check('near',b'48;2;201;213;239',dark)
    check('indexed',b'42',dark)
    check('reverse-bold',b'1;7;31;43',pale)
    check('reverse-bold-bright',b'1;7;91;43',dark)
    for style in (4,6):check(f'shape-{style}',b'42',dark,style)
    block='█'.encode()
    check('solid-dark',b'31;43',pale,glyph=block)
    for style in (2,4,6):check(f'solid-pale-{style}',b'32;43',dark,style,glyph=block)
    check('solid-hidden',b'8;32;43',pale,glyph=block)
    # Text on the contrasting block must match an independently drawn glyph.
    frame(ESC+b'?25l'+at(4,3)+ESC+b'32;43mX'+pos+ESC+b'42mX'+pos+ESC+b'2 q'+ESC+b'?25h')
    assert len(set(cell()))>1 and cell()==cell(4), 'unreadable block text'
    frame(ESC+b'?5h',True);check('screen-reverse',b'48;2;49;36;13',dark,reverse=True)
    frame(ESC+b'?5l'+osc(11,0xf7f7f2)+osc(12,0x284e85))
    check('light-theme',b'48;2;41;78;134',0xf7f7f2)
    frame(osc(12,0x777777)+osc(11,0x777777));check('flat-palette',b'49')
    # Selection reverses the painted cell independently of its SGR 7 bit.
    frame(ESC+b'?25l'+osc(10,0xf0f0f0)+at(5,3)+ESC+b'38;2;85;85;85;43mXXX'+at(5,3))
    for _ in range(2):lib.click_at(ox+2*cw+cw//2,oy+4*ch+ch//2)
    end=time.monotonic()+1
    while cell(5)[0]!=0x555555:
        if time.monotonic()>end:raise AssertionError('word not selected')
        time.sleep(.003)
    frame(at(5,3)+ESC+b'2 q'+ESC+b'?25h'); assert cell(5)[0]==0xf0f0f0, 'selected cursor disappeared'
    return report


def cursor_blink(lib,sock,cw,ch,pid):
    """Compare both cursor phases with steady and hidden reference cells."""
    from pathlib import Path
    from workload import at
    tick=0;idle={}
    def frame(seq):
        nonlocal tick
        tick^=1;color=0x1020f0 if tick else 0xf01020
        sock.send(BEGIN+HOME+(BLUE if tick else RED)+ESC+b'0m'+at(2,3)+seq+END)
        assert sock.recv(64)==ESC+b'?2026;2$y'
        end=time.monotonic()+1
        while lib.marker_pixel()!=color:
            if time.monotonic()>end:raise AssertionError('missing cursor frame')
            time.sleep(.005)
    frame(ESC+b'?25lX'+at(2,3))
    hints=(C.c_int*4)();assert lib.grid_hints(hints)
    ox,oy=origin(lib,cw,ch,*hints[:2],0x1020f0)
    def cell(col=3):
        buf=(C.c_uint*(cw*ch))();assert lib.rgb_rect(ox+(col-1)*cw,oy+ch,cw,ch,buf)
        return bytes(buf)
    def wait(want,col=3):
        end=time.monotonic()+1.5
        while cell(col)!=want:
            if time.monotonic()>end:raise AssertionError('missing cursor/text phase')
            time.sleep(.025)
    def quiet(label,want):
        wait(want);time.sleep(.06);lib.changes()
        def switches():return int(Path(f'/proc/{pid}/status').read_text().split('voluntary_ctxt_switches:')[1].split()[0])
        start=switches();time.sleep(1.75)
        idle[label]=[lib.changes(),switches()-start]
        assert cell()==want and idle[label]==[0,0], (label,idle[label])
    bare=cell();frame(ESC+b'?25h');default=cell();assert default!=bare
    quiet('default',default)
    refs={}
    for style in (2,4,6):
        frame(ESC+f'{style} q'.encode());refs[style]=cell()
        assert refs[style]!=bare
        quiet(str(style),refs[style])
    assert len(set(refs.values()))==3 and refs[2]==default
    from theme_st import load
    frame(ESC+b'1 q');quiet('default_blink_disabled',default)
    load('st.blinktimeout: 200\n')
    for style,steady in ((1,2),(0,2),(3,4),(5,6)):
        frame(ESC+f'{style} q'.encode());wait(refs[steady]);wait(bare);wait(refs[steady])
    frame(ESC+b'?25l');quiet('hidden',bare)
    frame(ESC+b'?25h');wait(refs[6]);lib.key_focus(0);time.sleep(.08)
    outline=cell();assert outline not in (bare,refs[6]);quiet('unfocused',outline)
    lib.key_focus(1);wait(refs[6]);wait(bare)
    # SGR blink remains independent of cursor visibility.
    frame(ESC+b'?25l'+at(2,5)+b'X '+at(2,7)+ESC+b'5mX'+ESC+b'0m')
    wait(cell(10),7);wait(cell(5),7)
    sock.send(b'\x1bc');assert sock.recv(64)==ESC+b'?2026;2$y'
    frame(b'X'+at(2,3));quiet('reset',default)

    # Reload while both the text and the application-selected bar are invisible.
    frame(at(2,5)+b'X '+ESC+b'5mX'+ESC+b'0m'+at(2,3)+ESC+b'5 q')
    wait(bare);wait(cell(10),7)
    load('st.blinktimeout: 0\nst.cursorshape: 2\n')
    wait(cell(5),7);quiet('xrdb_off',refs[6])
    assert cell(7)==cell(5)
    load('st.blinktimeout: 200\n');wait(bare)
    load('');quiet('resource_removed',refs[6]);assert cell(7)==cell(5)
    return dict(idle_damage_and_switches=idle)


def overhang(lib,sock,cw,ch):
    """Keep the original hexagon raster, including ink in the next column."""
    import hashlib
    from workload import at
    white=ESC+b'38;2;255;255;255;48;2;0;0;0m'; green=ESC+b'38;2;0;255;0m'
    bluebg=ESC+b'48;2;0;0;255m'; glyph='⬡'.encode(); tick=0
    def frame(edit):
        nonlocal tick
        tick^=1; color=0x1020f0 if tick else 0xf01020
        sock.send(BEGIN+HOME+(BLUE if tick else RED)+white+edit+ESC+b'0m'+END)
        assert sock.recv(64)==ESC+b'?2026;2$y'
        until=time.monotonic()+1
        while lib.marker_pixel()!=color:
            if time.monotonic()>until:raise AssertionError('missing overhang frame')
            time.sleep(.002)
    frame(ESC+b'?25l'+at(3,3)+glyph+b'  '+at(4,3)+bluebg+glyph+b'  ')
    hints=(C.c_int*4)();assert lib.grid_hints(hints)
    ox,oy=origin(lib,cw,ch,*hints[:2],0x1020f0)
    def cell(row,col):
        buf=(C.c_uint*(cw*ch))();assert lib.rgb_rect(ox+(col-1)*cw,oy+(row-1)*ch,cw,ch,buf)
        return bytes(buf)
    a,b=cell(3,3),cell(3,4); tinted=cell(4,4)
    digest=hashlib.sha256(a+b).hexdigest()
    assert any(b), 'fixture requires a fallback hexagon wider than its cell'
    frame(at(3,4)+green+b' ')
    assert (cell(3,3),cell(3,4))==(a,b), ('color cut or resized hexagon',digest)
    frame(at(3,4)+green+bluebg+b' ')
    assert (cell(3,3),cell(3,4))==(a,tinted), 'ink must blend onto the new background'
    frame(at(3,4)+b' '+at(3,4)+ESC+b'2 q'+ESC+b'?25h')
    assert cell(3,4)!=b, 'cursor overlay missing'
    frame(at(5,1));assert (cell(3,3),cell(3,4))==(a,b), 'old cursor erased overhang'
    frame(ESC+b'?25l'+at(3,3)+b' '+at(3,4)+green+b' ')
    assert not any(cell(3,3)+cell(3,4)), 'stale ink after erase'
    frame(at(6,3)+glyph+b'X ')
    pair=cell(6,3)+cell(6,4)
    frame(at(6,4)+ESC+b'7;38;2;0;0;0;48;2;255;255;255mX')
    assert cell(6,3)+cell(6,4)==pair, 'style change altered overlapping letter ink'
    frame(at(3,3)+ESC+b'8m'+glyph+ESC+b'28m'+bluebg+b' ')
    assert not any(cell(3,3)) and cell(3,4)==bytes(C.c_uint(255))*(cw*ch), 'invisible ink leaked'
    return digest


def line_spacing(args,lib,creds,env):
    """Extra leading must translate the font and its decorations, not scale either."""
    import hashlib
    import subprocess as sp
    from theme_st import load
    text='H\033[9m \033[0;1mW\033[3mM\033[0m⬡  '
    styles=''.join(f'\033[4:{i}m    ' for i in range(1,6))
    frame='\033[?2026h\033[?25l\033[2;1H'+text+styles+'\033[0m\033[3;1H█\033[H\033[48;2;240;16;32m \033[?2026l'
    seen=[];p=None
    try:
        for scale in (1,1.35,2,.75):
            load('st.borderpx: 0\nst.background: #000000\n'+('' if scale==1 else f'st.chscale: {scale}\n'))
            p=sp.Popen([args.binary,'-g','32x4','-f',args.font,'-e','sh','-c','printf %s "$1"; read hold','sh',frame],env=env,**creds)
            end=time.monotonic()+3
            for ready in (lib.mapped,lambda:lib.sample(0,0)==0xf01020):
                while not ready():
                    if time.monotonic()>end or p.poll() is not None:raise AssertionError('missing line-spacing frame')
                    time.sleep(.003)
            w,h=C.c_int(),C.c_int();assert lib.geometry(C.byref(w),C.byref(h))
            cw,ch=w.value//32,h.value//4
            buf=(C.c_uint*(w.value*ch))();assert lib.rgb_rect(0,ch,w.value,ch,buf)
            rows=[bytes(buf)[i*w.value*4:(i+1)*w.value*4] for i in range(ch)]
            block=(C.c_uint*(cw*ch))();assert lib.rgb_rect(0,2*ch,cw,ch,block)
            assert len(set(block))==1 and block[0], 'block must fill the entire cell'
            ink=lambda col:[i for i,r in enumerate(rows) if any(r[col*4*cw:(col+1)*4*cw])]
            letter,strike=ink(0),ink(1)
            seen.append(dict(cell=[cw,ch],letter=[min(letter),max(letter)],strike=strike))
            if scale==1:
                ref=rows;digest=hashlib.sha256(b''.join(ref)).hexdigest()
            else:
                assert (ch-len(ref))*(scale-1)>0, 'resource did not change cell height'
                dy=(ch-len(ref)+1)//2
                for i,r in enumerate(rows):
                    want=ref[i-dy] if 0<=i-dy<len(ref) else bytes(len(r))
                    # In short cells, underlines can be pinned to the bottom edge.
                    n=len(r) if scale>1 else 7*cw*4
                    assert r[:n]==want[:n], ('incorrect line spacing',digest,seen)
            assert len(strike)==1 and strike[0] in letter
            p.terminate();p.wait(2);p=None
        return dict(default_raster=digest,spacing=seen)
    finally:
        if p and p.poll() is None:p.kill();p.wait()
        load('')


def underline_ink(lib, sock, cw, ch):
    """Count bright glyph pixels overwritten by a colored wave, not just antialias fringes."""
    from workload import at
    text=b'gjpqy'*8  # sample different positions within the period
    color=ESC+b'0;38;2;255;255;255;48;2;0;0;0m'
    wave=ESC+b'4:3;58:2::255:0:0m'
    sock.send(BEGIN+ESC+b'?25l'+at(2)+color+text+at(3)+wave+text+
              at(4)+b' '*len(text)+ESC+b'0m'+HOME+BLUE+END)
    assert sock.recv(64)==ESC+b'?2026;2$y'
    until=time.monotonic()+1
    while lib.marker_pixel()!=0x1020f0:
        if time.monotonic()>=until: raise RuntimeError('missing underline frame')
        time.sleep(.002)
    hints=(C.c_int*4)(); assert lib.grid_hints(hints)
    ox,oy=origin(lib,cw,ch,*hints[:2],0x1020f0)
    w=len(text)*cw
    def row(n):
        rgb=(C.c_uint*(w*ch))(); assert lib.rgb_rect(ox,oy+(n-1)*ch,w,ch,rgb)
        return rgb
    plain,marked,spaces=map(row,(2,3,4))
    stripe={i for i,p in enumerate(spaces) if p==0xff0000}
    ink={i for i,p in enumerate(plain) if (p>>8 & 255)>=128}
    assert stripe and ink and all(v==(0xff0000 if i in stripe else plain[i]) for i,v in enumerate(marked))
    return dict(cell=[cw,ch], bright=len(ink), covered=len(ink & stripe),
                bottom_gap=ch-1-max(stripe)//w)

def check(lib, sock, cw, ch, *, boxdraw_bold=True):
    blue, red = 0x1020f0, 0xf01020
    def write(data, active):
        sock.send(data)
        expected = ESC + (b'?2026;1$y' if active else b'?2026;2$y')
        assert sock.recv(64) == expected
    def visible(color):
        limit = time.monotonic() + 1
        while lib.marker_pixel() != color:
            if time.monotonic() >= limit: raise RuntimeError('wrong final pixel')
            time.sleep(.002)
    def holds(color):
        limit = time.monotonic() + .035
        while time.monotonic() < limit:
            if lib.marker_pixel() != color: raise RuntimeError('partial frame visible')
            time.sleep(.002)
    write(ESC+b'?25l'+HOME+BLUE, False)
    visible(blue)
    write(BEGIN+HOME+RED, True)
    holds(blue)
    lib.clear_marker()  # Expose while newer text is deliberately unpublished
    visible(blue)
    holds(blue)
    # First frame completes and the next starts in a single write.
    write(END+BEGIN+HOME+BLUE, True)
    holds(red)
    write(END, False)
    visible(blue)
    write(BEGIN+HOME+RED, True)
    holds(blue)
    visible(red)  # no more PTY writes: only the watchdog can release the frame
    write(b'', False)
    # Moving only the cursor must erase the old row and paint the new row.
    write(ESC+b'?25h'+ESC+b'2;3H', False)
    time.sleep(.04); original=lib.screen_hash()
    write(ESC+b'20;5H', False)
    time.sleep(.04); assert lib.screen_hash()!=original
    write(ESC+b'2;3H', False)
    time.sleep(.04); assert lib.screen_hash()==original

    # Force the original whole-row path with reverse video, then restore it.
    # The RGB image after local edits must already match the restored image.
    write(ESC+b'?25l'+HOME+BLUE, False)
    visible(blue)
    def compare_full(edit):
        write(BEGIN+edit+HOME+RED+END, False)
        visible(red); incremental=lib.screen_hash()
        write(ESC+b'?5h', False)
        visible(red ^ 0xffffff)
        write(ESC+b'?5l', False)
        visible(red)
        assert lib.screen_hash()==incremental, 'partial text differs from full redraw'
        write(HOME+BLUE, False); visible(blue)
    at=lambda r,c: ESC+f'{r};{c}H'.encode()
    compare_full(at(3,1)+b'x'*80+at(4,3)+b'italics: '+ESC+b'3mfff'+ESC+b'0m')
    compare_full(at(3,5)+b'A'+at(3,42)+ESC+b'4;42m B '+ESC+b'0m'+at(4,13)+'界'.encode())
    compare_full(at(3,4)+ESC+b'2P'+at(4,1)+ESC+b'2K'+b'plain again')
    compare_full(at(4,1)+('│ \u0441\u0447\u0451\u0442: 9 │ \u0414\u0434 \u0407\u0457 ' * 4).encode())
    compare_full(at(4,9)+b'0'+at(4,13)+' \u042b'.encode()+at(4,16)+b'  ')
    # Adjacent blocks can have ink wider than one cell at fractional sizes.
    blocks=(' ▃▅██▆▁ '*7).encode()
    compare_full(at(5,1)+blocks+at(6,1)+blocks)
    compare_full(at(5,7)+b' '+at(5,29)+'▅'.encode()+at(6,42)+ESC+b'7m '+ESC+b'0m')

    # A spinner stays a font glyph until an orthogonal Braille neighbor appears.
    hints=(C.c_int*4)(); assert lib.grid_hints(hints)
    bx,by,dx,dy=hints
    ox,oy=origin(lib,cw,ch,bx,by,blue)
    def pixels(r,c):
        rgb=(C.c_uint*(cw*ch))()
        assert lib.rgb_rect(ox+(c-1)*cw,oy+(r-1)*ch,cw,ch,rgb)
        return list(rgb)
    def bitmap(mask):
        bits=((1,2,4,64),(8,16,32,128))
        return [0xffffff if mask & bits[int(x>=cw//2)][((y+1)*4-1)//ch] else 0
                for y in range(ch) for x in range(cw)]
    def frame(edit):
        write(BEGIN+ESC+b'38;2;255;255;255;48;2;0;0;0m'+edit+HOME+RED+END, False)
        visible(red)
    def nextframe():
        write(HOME+BLUE, False); visible(blue)
    # A colored underline is independent of the text, background and reverse video.
    linecolor=at(5,2)+ESC+b'0;4;38:2::240:240:240;48;2;0;0;0;58:5:196m'
    frame(linecolor+b'X'+ESC+b'58;2;12;34;56mX'+ESC+b'7mX'+ESC+b'27;59mX'+ESC+b'8;58:2::12:34:56mX'+ESC+b'0;38;2;240;240;240;48;2;0;0;0mX'+ESC+b'0m')
    first,plain=pixels(5,2),pixels(5,7); stripe=[i for i,v in enumerate(first) if v==0xff0000]
    assert len(stripe)==cw and any(plain) and all(v==plain[i] for i,v in enumerate(first) if i not in stripe)
    for c,color in ((3,0x0c2238),(4,0x0c2238),(5,0xf0f0f0)):
        img=pixels(5,c); assert all(img[i]==color for i in stripe),(c,color)
    concealed=pixels(5,6)
    nextframe(); frame(at(5,6)+ESC+b'0;48;2;0;0;0m '+ESC+b'0m')
    assert pixels(5,6)==concealed, 'concealed cell differs from a blank with the same neighbors'
    nextframe(); frame(linecolor+ESC+b'58:2::1:2:3mX'+ESC+b'0m')
    changed=pixels(5,2); assert all(changed[i]==0x010203 for i in stripe), 'color-only edit not published'
    nextframe()
    # RGB masks across an entire run, then across a one-cell recolor inside that run.
    from itertools import groupby
    span=15
    def profiles(row):
        buf=(C.c_uint*(span*cw*ch))()
        assert lib.rgb_rect(ox+cw,oy+(row-1)*ch,span*cw,ch,buf)
        return [tuple(y for y in range(ch) if buf[y*span*cw+x]) for x in range(span*cw)]
    def styled(r,c,s):return at(r,c)+ESC+f'4:{s}m'.encode()
    frame(b''.join(styled(8+s,2,s)+b' '*span for s in range(1,6))+ESC+b'0m')
    shapes=[profiles(8+s) for s in range(1,6)]
    straight,double,wave,dots,dashes=shapes
    assert len(set(straight))==1 and len(straight[0])==1
    assert len(set(double))==1 and any(b>a+1 for a,b in zip(double[0],double[0][1:])), 'no double line'
    assert all(wave) and len(set(wave))>=3 and max(abs(a[0]-b[0]) for a,b in zip(wave,wave[1:]))<=1,'broken wave'
    def runs(cols):return [(k,len(list(g))) for k,g in groupby(map(bool,cols))][1:-1]
    for cols in (dots,dashes):assert {k for k,_ in runs(cols)}=={True,False}
    assert max(n for k,n in runs(dots) if k)<min(n for k,n in runs(dashes) if k)
    nextframe()
    # Redraw just the interior cells; the period must not restart at a span boundary.
    frame(b''.join(styled(8+s,6,s)+ESC+b'58:5:196m   ' for s in (3,4,5))+ESC+b'0m')
    for s in (3,4,5):
        assert profiles(8+s)==shapes[s-1],('phase shift',s)
        assert 0xff0000 in pixels(8+s,6) and 0xff0000 not in pixels(8+s,5)
    nextframe()
    # Put both weights in one row. Frame strokes change; filled shapes do not.
    shapes='─━═╭▌░⣿⡇'
    frame(at(6,2)+ESC+b'22m'+shapes.encode()+ESC+b'1m'+shapes.encode()+ESC+b'22m')
    for i,u in enumerate(shapes,2):
        normal,bold=pixels(6,i),pixels(6,i+len(shapes))
        if u in '─━═╭' and boxdraw_bold and min(cw,ch)>=7:
            assert sum(bold)>sum(normal),(u,'missing bold stroke')
        else:
            assert normal==bold,(u,'unexpected change in weight')
    nextframe()
    # Compare each arm with a canonical straight stroke, independently of the C table.
    lines=''.join(chr(0x2500+i) for i in [*range(4),*range(12,76),*range(116,128)])
    def check_lines():
        images={u:pixels(6,c) for c,u in enumerate(lines,2)}
        center=ch//2*cw+cw//2
        for u,img in images.items():
            ink={i for i,v in enumerate(img) if v==0xffffff}
            assert ink and center in ink and set(img)<={0,0xffffff}, u
            # Every painted pixel must belong to the same connected component.
            seen={center}; todo=[center]
            while todo:
                p=todo.pop(); x=p%cw
                for q in (p-cw,p+cw,p-1 if x else p,p+1 if x+1<cw else p):
                    if q in ink and q not in seen: seen.add(q);todo.append(q)
            assert seen==ink,u
            arms={}; name=unicodedata.name(u).removeprefix('BOX DRAWINGS ')
            for part in name.split(' AND '):
                heavy='HEAVY' in part or ('LIGHT' not in part and name.startswith('HEAVY '))
                for d in part.replace('VERTICAL','UP DOWN').replace('HORIZONTAL','LEFT RIGHT').split():
                    if d not in ('HEAVY','LIGHT'): arms[d]=heavy
            for d,edge in [('LEFT',slice(0,None,cw)),('RIGHT',slice(cw-1,None,cw)),
                           ('UP',slice(0,cw)),('DOWN',slice(-cw,None))]:
                straight='─━' if d in ('LEFT','RIGHT') else '│┃'
                expected=images[straight[arms[d]]][edge] if d in arms else [0]*len(img[edge])
                assert img[edge]==expected,(u,d)
        assert sum(images['━'])>sum(images['─']) and sum(images['┃'])>sum(images['│'])
    for style in (b'0',b'1'):
        frame(at(6,2)+ESC+style+b';38;2;255;255;255;48;2;0;0;0m'+lines.encode()+ESC+b'0m')
        check_lines();nextframe()
    # Compare each arc with the matching square corner at the same weight.
    for style in (b'0',b'1'):
        glyphs='─│╭╮╯╰┌┐┘└'
        frame(at(6,2)+ESC+style+b';38;2;255;255;255;48;2;0;0;0m'+glyphs.encode()+ESC+b'0m')
        horizontal,vertical,*corners=[pixels(6,c) for c in range(2,2+len(glyphs))]
        for img,square,right,down in zip(corners[:4],corners[4:],(1,0,0,1),(1,1,0,0)):
            assert img[cw-1::cw]==[v*right for v in horizontal[cw-1::cw]]
            assert img[::cw]==[v*(1-right) for v in horizontal[::cw]]
            assert img[-cw:]==[v*down for v in vertical[-cw:]]
            assert img[:cw]==[v*(1-down) for v in vertical[:cw]]
            if style==b'0':
                assert not any(v for a,b,v in zip(horizontal,vertical,img) if a and b)
            assert img!=square,'square elbow instead of arc'
            # Thin staircase arcs may use diagonal (8-connected) pixel steps.
            ink={i for i,v in enumerate(img) if v};stack=[ink.pop()]
            while stack:
                p=stack.pop()
                for dx in (-1,0,1):
                    for dy in (-1,0,1):
                        q=p+dx+dy*cw
                        if 0<=p%cw+dx<cw and q in ink:ink.remove(q);stack.append(q)
            assert not ink,'broken arc'
        nextframe()
    # Double strokes have two distinct rails. Edge profiles alone cannot catch a
    # short circuit inside a corner, tee or crossing, so count components too.
    doubles=''.join(chr(u) for u in range(0x2550,0x256d))
    for style in (b'0',b'1'):
        frame(at(6,2)+ESC+style+b';38;2;255;255;255;48;2;0;0;0m'+('─│'+doubles).encode()+ESC+b'0m')
        images={u:pixels(6,c) for c,u in enumerate('─│'+doubles,2)}
        for u in doubles:
            img=images[u];arms={};name=unicodedata.name(u).removeprefix('BOX DRAWINGS ')
            for part in name.split(' AND '):
                for d in part.replace('HORIZONTAL','LEFT RIGHT').replace('VERTICAL','UP DOWN').split():
                    if d not in ('SINGLE','DOUBLE'):arms[d]='SINGLE' not in part
            for d,edge in [('LEFT',slice(0,None,cw)),('RIGHT',slice(cw-1,None,cw)),
                           ('UP',slice(0,cw)),('DOWN',slice(-cw,None))]:
                ref='─═' if d in ('LEFT','RIGHT') else '│║'
                strip=img[edge];expected=images[ref[arms[d]]][edge] if d in arms else [0]*len(strip)
                runs=sum(v and (i==0 or not strip[i-1]) for i,v in enumerate(map(bool,strip)))
                assert strip==expected and runs==(1+arms[d] if d in arms else 0),(u,d)
            todo={i for i,v in enumerate(img) if v==0xffffff}; components=0
            while todo:
                components+=1; work=[todo.pop()]
                while work:
                    p=work.pop(); x=p%cw
                    for q in (p-cw,p+cw,p-1 if x else p,p+1 if x+1<cw else p):
                        if q in todo:todo.remove(q);work.append(q)
            # A single branch ending at a through double touches only its near rail.
            rails=sum(arms.values())
            want=len(arms) if all(arms.values()) else 2 if len(arms)==3 and rails==2 else 1
            assert components==want,(u,components,want)
        nextframe()
    # Shades use the displayed foreground and background, including SGR effects.
    shades='█░░▒▓█'
    for sgr,fg,bg in [(b'0',(192,48,96),(16,176,32)),(b'7',(16,176,32),(192,48,96)),
                      (b'2',(96,24,48),(16,176,32)),(b'8',(16,176,32),(16,176,32))]:
        frame(at(8,2)+ESC+b'0;38;2;192;48;96;48;2;16;176;32m'+(ESC+sgr+b'm' if sgr!=b'0' else b'')+shades.encode()+ESC+b'0m')
        for c,(u,weight) in enumerate(zip(shades,(4,1,1,2,3,4)),2):
            r,g,b=[(f*weight+k*(4-weight))//4 for f,k in zip(fg,bg)]
            assert set(pixels(8,c))=={r<<16|g<<8|b},(u,sgr)
        nextframe()
    # Cross several rectangle batches, then change foreground via reverse video.
    frame(at(10,2)+'⣾'.encode()*60+ESC+b'38;2;12;34;56;48;2;78;90;123;7m'+'▌'.encode()+ESC+b'0m')
    for c in range(2,62): assert pixels(10,c)==bitmap(254)
    assert pixels(10,62)==[0x4e5a7b if x<cw//2 else 0x0c2238 for y in range(ch) for x in range(cw)]
    nextframe()
    # Tile both odd and even cells without leaking ink across cell boundaries.
    blocks='▀▁▂▃▄▅▆▇██▉▊▋▌▍▎▏▐▔▕▖▗▘▙▚▛▜▝▞▟'
    frame(at(10,2)+blocks.encode())
    for c,u in enumerate(blocks,2):
        n=ord(u)-0x2580
        def filled(x,y):
            if n==0: return y<ch//2
            if n<=8: return y>=((8-n)*ch+3)//8
            if n<=15: return x<((16-n)*cw+3)//8
            if n==16: return x>=cw//2
            if n==20: return y<(ch+3)//8
            if n==21: return x>=(7*cw+3)//8
            mask=(4,8,1,13,9,7,11,2,6,14)[n-22]
            return mask & (1 << (2*(y>=ch//2)+(x>=cw//2)))
        assert pixels(10,c)==[0xffffff if filled(x,y) else 0 for y in range(ch) for x in range(cw)],u
    nextframe()
    spinner='⠋'.encode(); other=chr(0x28ff ^ 11).encode()
    frame(at(7,7)+spinner); single=pixels(7,7); nextframe()
    assert single!=bitmap(11) and len(set(single))>1
    for r,c in ((6,7),(8,7),(7,6),(7,8),(6,6)):
        frame(at(r,c)+other)
        if r==7 or c==7:
            assert pixels(7,7)==bitmap(11) and pixels(r,c)==bitmap(255^11), 'Braille pair is not 2x4'
        else: assert pixels(7,7)==single, 'diagonal neighbor counted'
        nextframe(); frame(at(r,c)+b' ')
        assert pixels(7,7)==single, 'stale pixels after removing neighbor'
        nextframe()
    # Scroll only the lower half of the pair. Neither old bitmap may survive.
    frame(at(8,7)+spinner); nextframe()
    frame(at(9,7)+'⣿⣿'.encode()); assert pixels(9,7)==pixels(9,8)==bitmap(255)
    nextframe(); frame(at(9,7)+b'  '); nextframe()
    frame(ESC+b'8;12r'+at(8,1)+ESC+b'L'+ESC+b'r')
    upper,lower=pixels(7,7),pixels(9,7)
    assert upper==lower==single, [(p==single,p==bitmap(11),len(set(p))) for p in (upper,lower)]
    nextframe()
    # Dirty source, cursor overlay, exposed rows and both copy directions.
    compare_full(b''.join(at(r,1)+f'painted row {r:02}'.encode() for r in range(2,25)))
    write(ESC+b'?25h'+at(8,5), False)
    time.sleep(.04)
    region=lambda top,bot: ESC+f'{top};{bot}r'.encode()
    compare_full(at(9,1)+b'edited'+region(3,15)+at(15,1)+b'\n\n'+at(14,2)+b'new'+ESC+b'r')
    compare_full(region(4,18)+at(4,1)+ESC+b'M'+at(4,1)+b'top'+ESC+b'r')
    compare_full(region(3,17)+ESC+b'2S'+region(9,22)+ESC+b'3T'+ESC+b'r')
    compare_full(ESC+b'?25l'+at(999,1)+b'\r\nmain history\r\n'+at(4,4)+b'X')
    # Expose must see the last published pixmap, not an eager scroll copy.
    write(at(2,1)+RED+HOME+BLUE, False)
    visible(blue)
    write(BEGIN+ESC+b'S', True)
    lib.clear_marker(); visible(blue); holds(blue)
    write(END, False); visible(red)

    # Grow right and bottom edges within one grid while the next frame is
    # unpublished. The newly exposed strips must match the last frame's border.
    w,h=C.c_int(),C.c_int()
    assert lib.geometry(C.byref(w),C.byref(h)) and cw>1 and ch>1
    # Leave a full cell inside the physical screen for XGetImage at the edge.
    w0=w.value-(w.value-bx)%cw-cw; h0=h.value-(h.value-by)%ch-ch
    lib.resize_window(w0,h0)
    # With zero padding (0,0) belongs to the marker. Use a default-background
    # space in cell (2,2) as the reference, even when the grid moves by half a cell.
    ref=(bx//2+2*cw-1,by//2+2*ch-1)
    write(ESC+b'?5h'+at(2,2)+ESC+b'0m '+HOME+BLUE, False); visible(blue ^ 0xffffff)
    border=lib.sample(*ref)
    write(BEGIN+ESC+b'?5l'+HOME+RED, True)
    w1,h1=w0+cw-1,h0+ch-1; lib.resize_window(w1,h1)
    limit=time.monotonic()+.1
    while not (lib.geometry(C.byref(w),C.byref(h)) and (w.value,h.value)==(w1,h1)
               and all(lib.sample(x,y)==border for x,y in [(w1-1,2),(2,h1-1),(w1-1,h1-1)])):
        if time.monotonic()>=limit:raise RuntimeError('wrong exposed subcell border')
    holds(blue ^ 0xffffff); write(END, False); visible(red)
    assert lib.sample(w1-1,h1-1)==lib.sample(*ref)!=border
    centered=os.getenv('BENCH_CENTERGRID')
    if centered is not None:
        assert (dx,dy)==(1,1)
        ox,oy=origin(lib,cw,ch,bx,by,red)
        assert (ox,oy)==(bx//2+int(centered)*((cw-1)//2),by//2+int(centered)*((ch-1)//2))
        # Last pixel of cell (2,2), not (3,3), at the shifted origin.
        write(ESC+b'?1000h'+ESC+b'?1006h', False)
        lib.click_at(ox+2*cw-1,oy+2*ch-1)
        sock.send(b'mouse'); assert sock.recv(128)==ESC+b'<0;2;2M'+ESC+b'<0;2;2m'
