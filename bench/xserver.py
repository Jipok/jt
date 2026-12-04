#!/usr/bin/env python3
"""Run the suite on an isolated X display. Real modesetting is opt-in, spare machines only."""
import argparse
import os
from pathlib import Path
import pwd
import secrets
import signal
import struct
import subprocess as sp
import sys
import tempfile
import time

HERE=Path(__file__).resolve().parent

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('server',choices=('xvfb','xorg'));ap.add_argument('--suite',choices=('st','latency'),default='st');ap.add_argument('--display',type=int,default=192)
    ap.add_argument('--vt',type=int);ap.add_argument('--card',default='/dev/dri/card0')
    ap.add_argument('--no-randr',action='store_true',help='Xvfb only: verify operation without the RandR extension')
    # Options after '--' belong to the PTY runner.
    left,sep,right='\0'.join(sys.argv[1:]).partition('\0--\0')
    args=ap.parse_args(left.split('\0')); rest=right.split('\0') if sep else []
    n=args.display; sock=Path(f'/tmp/.X11-unix/X{n}');tty=Path('/sys/class/tty/tty0/active')
    if args.no_randr and args.server!='xvfb':ap.error('--no-randr requires xvfb')
    if not 1<=n<=999 or sock.exists() or Path(f'/tmp/.X{n}-lock').exists():ap.error('display occupied or invalid')
    uid,gid=os.getuid(),os.getgid(); oldvt=None
    if not uid:
        nobody=pwd.getpwnam('nobody'); uid,gid=nobody.pw_uid,nobody.pw_gid
    if args.server=='xorg':
        if os.getuid() or args.vt is None or not 1<=args.vt<=63:ap.error('requires root and explicit unused --vt')
        oldvt=tty.read_text().strip(); vt=f'tty{args.vt}'
        if oldvt==vt or sp.run(['ps','-t',vt],stdout=sp.DEVNULL).returncode==0:ap.error('VT in use')
        if sp.run(['pgrep','-x','Xorg|XLibre|X'],stdout=sp.DEVNULL).returncode==0:ap.error('another native X server is running')
        if not Path(args.card).resolve().is_char_device() or not Path(args.card).resolve().as_posix().startswith('/dev/dri/card'):ap.error('invalid DRM card')
    def stop(*_):raise KeyboardInterrupt
    signal.signal(signal.SIGTERM,stop);signal.signal(signal.SIGHUP,stop)
    with tempfile.TemporaryDirectory(prefix='renderbench-') as tmp:
        p=Path(tmp);p.chmod(0o711);home=p/'home';home.mkdir(mode=0o700);os.chown(home,uid,gid)
        auth=home/'cookie'; field=lambda b:struct.pack('>H',len(b))+b
        auth.write_bytes(b'\x01\x00'+field(os.uname().nodename.encode())+field(str(n).encode())+field(b'MIT-MAGIC-COOKIE-1')+field(secrets.token_bytes(16)));auth.chmod(0o600);os.chown(auth,uid,gid)
        env=dict(os.environ,DISPLAY=f':{n}',XAUTHORITY=str(auth),HOME=str(home),BENCH_SERVER=args.server)
        if os.getuid()==0:env.update(BENCH_UID=str(uid),BENCH_GID=str(gid))
        opts=['-nolisten','tcp','-auth',str(auth)]
        if args.no_randr:
            opts+=['-extension','RANDR'];env['BENCH_SERVER']='xvfb-no-randr'
        if args.server=='xvfb':cmd=['Xvfb',f':{n}','-screen','0','2560x1440x24',*opts]
        else:
            conf=p/'xorg.conf';conf.write_text(f'''Section "ServerFlags"
 Option "AutoAddDevices" "false"
 Option "AutoAddGPU" "false"
EndSection
Section "Device"
 Identifier "bench-gpu"
 Driver "modesetting"
 Option "kmsdev" "{Path(args.card).resolve()}"
 Option "AccelMethod" "glamor"
EndSection
Section "Screen"
 Identifier "bench-screen"
 Device "bench-gpu"
 DefaultDepth 24
 SubSection "Display"
 Depth 24
 Virtual 2560 1440
 EndSubSection
EndSection
''');cmd=['Xorg',f':{n}',f'vt{args.vt}','-config',str(conf),'-logfile',str(p/'Xorg.log'),*opts]
        creds=dict(user=uid,group=gid,extra_groups=[]) if os.getuid()==0 and args.server=='xvfb' else {}
        with (home/'server.stderr').open('w') as log:
            server=sp.Popen(cmd,env=env,stdout=log,stderr=log,**creds)
            try:
                for _ in range(200):
                    if server.poll() is not None:raise RuntimeError((home/'server.stderr').read_text()[-3000:])
                    if sock.exists() and sp.run(['xset','q'],env=env,stdout=sp.DEVNULL,stderr=sp.DEVNULL).returncode==0:break
                    time.sleep(.025)
                else:raise RuntimeError('X server did not become ready')
                if oldvt:
                    lines=(p/'Xorg.log').read_text(errors='replace').splitlines()
                    info=[l for l in lines if 'acceleration enabled on' in l or 'glamor initialized' in l]
                    if not info:raise RuntimeError('no confirmed glamor acceleration')
                    env['BENCH_DRIVER']='; '.join(info)
                env['BENCH_XPID']=str(server.pid)
                if args.suite=='latency':env['BENCH_CLEAN_LATENCY']='1'
                runner=HERE/'st/run_st.py'
                sp.run([sys.executable,str(runner),*rest],env=env,check=True)
            finally:
                if server.poll() is None:
                    server.terminate()
                    try:server.wait(timeout=5)
                    except sp.TimeoutExpired:server.kill();server.wait()
                if oldvt and tty.read_text().strip()!=oldvt:sp.run(['chvt',oldvt[3:]],check=True)

if __name__=='__main__':main()
