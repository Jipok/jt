"""Runs *inside* the PTY of st; only writes terminal bytes, never draws X pixels."""
import fcntl
import json
import math
import os
import select
import socket
import struct
import sys
import time
import tty

ESC=b'\x1b['
HOME=ESC+b'H'
RESET=ESC+b'0m'
RED=(ESC+b'48;2;240;16;32m '+RESET)
BLUE=(ESC+b'48;2;16;32;240m '+RESET)

def at(row,col=1):return f'\x1b[{row};{col}H'.encode()

def put(b):
    while b:b=b[os.write(1,b):]

def run(sock,scene,hz,seconds,cols,rows):
    # Fixed-length lines with changing foregrounds and UTF-8. Leave last column
    # unused, so an autowrap cannot accidentally cause a second scroll.
    def row(k):
        word=('\u0441\u0442\u0440\u043e\u043a\u0430 INFO \u043d\u043e\u043c\u0435\u0440 %05d src/main.c:42 | '%k)
        return ESC+str(31+k%6).encode()+b'm'+((word*cols)[:cols-1]).encode()+RESET
    count=rows-2
    lines=[row(i) for i in range(count+int(seconds*hz)+3)]
    header=b' harness | test chat'; footer=b' > prompt'
    def body(t):return b''.join(at(y+2)+ESC+b'K'+lines[y+t] for y in range(count))
    def full(t):return HOME+ESC+b'K'+header+body(t)+at(rows)+ESC+b'K'+footer
    put(ESC+b'?1049h'+ESC+b'2J'+HOME+ESC+b'?25l')
    cell=scene.startswith('cell-');stream=scene in ('llm-stream','input-stream')
    chat=scene.startswith('chat-'); keys=scene.startswith('input'); busy=scene in ('input-scroll','input-stream'); bars=scene.startswith('bars-')
    if chat or busy or stream:put(full(0))
    if cell:put(HOME+BLUE)
    if scene in ('chat-region','input-scroll'):put(f'\x1b[2;{rows-1}r'.encode())
    if scene=='idle':put(ESC+b'?25h'+HOME+b'$ ')
    if scene=='cyrillic-digit':put(at(2)+('\u0441\u0442\u0430\u0442\u0443\u0441 ' * cols)[:cols-2].encode()+b'0')
    if keys:put(HOME+BLUE)
    time.sleep(.12);sock.send(b'armed'); assert sock.recv(4)==b'go'
    start=time.monotonic();end=start+seconds; tick=start; n=0; writes=0; total=0;keycount=0
    heights=[0]*64;bw=max(1,(cols//64)-1);block=('█'*bw).encode();blank=b' '*bw
    if scene in ('frame-grid','double-grid'):
        # Recolor a fixed table to force an actual redraw, not just repeated PTY writes.
        rowspec=('┌'+'───┬'*15+'───┐','│'+'   │'*16,'├'+'───┼'*15+'───┤','└'+'───┴'*15+'───┘')
        if scene=='double-grid':
            double=str.maketrans('┌─┬┐│├┼┤└┴┘','╔═╦╗║╠╬╣╚╩╝')
            rowspec=tuple(row.translate(double) for row in rowspec)
        table=b''.join(at(2+i,2)+rowspec[r].encode() for i,r in enumerate((0,1,2,1,2,1,2,1,3)))
    elif scene=='round-frames':
        # Thirty panels whose four corners must join the straight edges.
        table=b''.join(at(2+i,2)+(row*10).encode() for i,row in enumerate(('╭───╮ ','│   │ ','╰───╯ ')*3))
    elif scene=='underline-rows':
        table=b''.join(at(2+i,2)+ESC+f'4:{i%5+1}m'.encode()+b'status  '*9 for i in range(10))
    elif scene=='overhang-grid':
        pair=ESC+b'37m'+'⬡'.encode()+ESC+b'32m '
        table=b''.join(at(y,2)+pair*32 for y in range(2,11))
    elif scene=='shade-grid':
        row=('░'*8+'▒'*8+'▓'*8+'░▒▓'*2+'▒▓')*2
        table=b''.join(at(2+i,2)+row.encode() for i in range(9))
    def frame(t):
        if scene=='overhang-grid':return ESC+(b'40m' if t%2 else b'44m')+table+RESET
        if scene=='cyrillic-digit':return at(2,cols-1)+str(t%10).encode()
        if scene in ('frame-grid','double-grid','round-frames','shade-grid','underline-rows'):return ESC+(b'32m' if t%2 else b'33m')+table+RESET
        if scene=='braille-wave':
            # 64 columns of moving Braille bars, with blank cells above each bar.
            levels=[int(16+15*math.sin(j*.15+t*.1)) for j in range(min(cols-1,64))]
            fill=' ⣀⣤⣶⣿'
            return b''.join(at(2+i,2)+''.join(fill[max(0,min(4,h-4*(7-i)))] for h in levels).encode()
                            for i in range(8))
        if cell:return HOME+f'\x1b[48;2;173;{(t>>8)&255};{t&255}m '.encode()+RESET
        if stream:
            # Typical TUI row diff: erase the active line and re-emit its growing prefix.
            chunks=max(4,(cols-2)//5);line_no,chunk=divmod(t,chunks)
            tail=at(rows-1)+ESC+b'K'+(f'[{line_no}] token '*cols)[:min(cols-1,(chunk+1)*5)].encode()
            if chunk==0:return body(min(line_no,len(lines)-count))+tail
            return tail
        if scene=='chat-region':return at(rows-1)+b'\r\n'+lines[t+count-1]
        if scene=='chat-diff':return body(t)
        if scene=='chat-full':return full(t)
        if busy:return at(rows-1)+b'\r\n'+lines[t%len(lines)]
        if not bars:return b''
        parts=[]
        for j,old in enumerate(heights):
            # Exact same sequence at 60 and 120 Hz as a function of virtual time.
            k=t/hz;h=int((rows-1)*(.49+.46*math.sin(j*.33+5*k)*math.cos(j*.13-2*k)))
            heights[j]=h
            for level in range(min(h,old),max(h,old)):
                parts.append(at(rows-level,1+j*cols//64)+(block if h>old else blank))
        return b''.join(parts)
    app_read_ns=[] if keys and os.getenv('BENCH_CLEAN_LATENCY') else None
    if keys:
        # Stay active until the controller finishes randomized key probes.
        while True:
            readable,_,_=select.select([0,sock],[],[],max(0,tick-time.monotonic()) if busy else None)
            if sock in readable:sock.recv(8);break
            if 0 in readable:
                for ch in os.read(0,64):
                    if ch==ord('a'):
                        if app_read_ns is not None:app_read_ns.append(time.monotonic_ns())
                        keycount+=1;put(HOME+(RED if keycount%2 else BLUE))
            if busy and time.monotonic()>=tick:
                n+=1;data=frame(n);put(data);total+=len(data);writes+=1;tick=max(tick+1/hz,time.monotonic())
    elif scene.startswith('idle'):
        time.sleep(seconds)
    else:
        while time.monotonic()<end:
            n+=1;data=frame(n);put(data);total+=len(data);writes+=1
            tick=max(tick+1/hz,time.monotonic());time.sleep(max(0,min(tick,end)-time.monotonic()))
    info=dict(producer_frames=writes,bytes=total,keys=keycount,actual_seconds=time.monotonic()-start)
    if app_read_ns is not None:info['app_read_ns']=app_read_ns
    sock.send(json.dumps(info).encode())
    # Compare the actual final incremental screen to an independently full-painted
    # reference. The observer requests this only after finishing timed counters.
    cmd=sock.recv(32)
    if cmd==b'reference':
        if chat:reference=full(n)
        elif stream:
            chunks=max(4,(cols-2)//5);line_no,chunk=divmod(n,chunks)
            text=(f'[{line_no}] token '*cols)[:min(cols-1,(chunk+1)*5)].encode()
            reference=full(line_no)+at(rows-1)+ESC+b'K'+text
            if keys:reference+=HOME+(RED if keycount%2 else BLUE)
        else:raise RuntimeError('unexpected reference requested')
        put(ESC+b'2J'+reference);sock.send(b'painted');sock.recv(32)

if __name__=='__main__':
    sock=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET);sock.connect('\0'+sys.argv[1]);tty.setraw(0)
    sock.send(str(os.getpid()).encode());scene,hz,seconds=json.loads(sock.recv(1024))
    rows,cols,xp,yp=struct.unpack('HHHH',fcntl.ioctl(1,tty.TIOCGWINSZ,b'\0'*8))
    sock.send(json.dumps([cols,rows,xp//cols,yp//rows]).encode())
    if scene.startswith('history-'):
        from history_st import child
        child(sock,cols,rows)
    elif scene.startswith('bulk-'):
        from bulk_st import child
        child(sock,scene=='bulk-input',cols,rows)
    elif scene in ('sync','underline-ink','overhang','cursor-blink','hex-inline','cursor-contrast'):
        from sync_st import child
        child(sock)
    elif scene=='file-drop':
        from dnd_st import child
        child(sock)
    elif scene in ('theme','keyboard','clipboard','wheel','links'):
        from keys_st import key_child
        key_child(sock)
    elif scene.startswith('cava-'):
        from cava_st import run as cava
        cava(sock,hz,seconds)
    elif scene.startswith('resize-'):
        from resize_st import resize_child
        resize_child(sock)
    else:run(sock,scene,hz,seconds,cols,rows)
