"""Optional real CAVA: deterministic 44.1-kHz stereo PCM, no audio device."""
import array
import json
import math
import os
import shutil
import subprocess
import time


def run(sock,hz,seconds):
    binary=shutil.which(os.environ.get('BENCH_CAVA','cava'))
    if not binary:raise RuntimeError('real CAVA requested but not installed; set BENCH_CAVA')
    data=array.array('h');freqs=(55,140,360,1200,4100)
    for i in range(88200):
        t=i/44100
        v=int(sum(4000*max(0,math.cos(2*math.pi*(2+j*.5)*t+j))**3*math.sin(2*math.pi*h*t) for j,h in enumerate(freqs)))
        data.extend((v,v))
    pcm=data.tobytes();rd,wr=os.pipe();config=os.memfd_create('cava-config');os.write(config,f'[general]\nframerate = {hz}\nbars = 64\n[input]\nmethod = fifo\nsource = /proc/self/fd/{rd}\nsample_rate = 44100\nsample_bits = 16\nchannels = 2\n[output]\nmethod = noncurses\n'.encode());os.lseek(config,0,0)
    proc=subprocess.Popen([binary,'-p',f'/proc/self/fd/{config}'],pass_fds=(rd,config));os.close(rd);os.close(config);os.set_blocking(wr,False)
    try:
        def feed(duration):
            t0=time.monotonic();idx=0;written=0
            while time.monotonic()-t0<duration:
                if proc.poll() is not None:raise RuntimeError(f'CAVA exited {proc.returncode}')
                pos=(idx*1764)%len(pcm)
                try:written+=os.write(wr,pcm[pos:pos+1764])
                except BlockingIOError:pass
                idx+=1;time.sleep(max(0,t0+idx*.01-time.monotonic()))
            return written
        feed(.6);sock.send(json.dumps({'cava_pid':proc.pid}).encode());assert sock.recv(4)==b'go';t0=time.monotonic();sent=feed(seconds)
        sock.send(json.dumps(dict(actual_seconds=time.monotonic()-t0,producer_frames=0,bytes=0,pcm_bytes=sent,keys=0)).encode());sock.recv(32)
    finally:
        os.close(wr)
        if proc.poll() is None:
            proc.terminate()
            try:proc.wait(.75)
            except subprocess.TimeoutExpired:proc.kill();proc.wait()
