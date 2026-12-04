#!/usr/bin/env python3
"""Summarize each complete PTY run; never merge GPU and CPU-server results."""
import collections
import json
import math
from pathlib import Path
import statistics as stats
import sys


def load(path):
    meta,*trials=map(json.loads,Path(path).read_text().splitlines());params=meta['args']; groups=collections.defaultdict(list)
    for row in trials:groups[row['scene']].append(row)
    if set(groups)!=set(params['scenes']) or any(sorted(t['rep'] for t in g)!=list(range(params['repeat'])) for g in groups.values()):
        raise ValueError(f'{path}: incomplete run')
    return meta,groups


def median(group,key):return stats.median(r[key] for r in group)


def report(path):
    meta,groups=load(path);params=meta['args']
    print(f"{meta['host']} {meta['server']} {params['width']}x{params['height']} {meta['sha256'][:12]}")
    print('scene        app Hz  full/s    st%     X%  writer%  X GPU%  key-to-pixel p50/p95 ms')
    for name in params['scenes']:
        group=groups[name]
        if name=='history-anchor':
            for r in group:print(f"anchor [record,row]: {r['anchor_before']} -> {r['anchor_append']} -> {r['anchor_resize']}")
            continue
        if name.startswith('history-'):
            def p95(field):
                v=sorted(x for r in group for x in r[field]);return v[math.ceil(.95*len(v))-1]
            print(f"{name}: prefill={params['history_lines']}  p95 app/pixel {p95('key_to_app_ms'):.2f}/{p95('latency_ms'):.2f} ms; CPU st/X {median(group,'st_cpu'):.1f}/{median(group,'x_cpu'):.1f}%; PSS {median(group,'pss_kib')/1024:.2f} MiB")
            if 'settle_ms' in group[0]:print(f"  release to verified corner: {median(group,'settle_ms'):.1f} ms")
            continue
        if name=='sync':
            print(f'sync: {sum(r["sync_verified"] for r in group)}/{len(group)} passed');continue
        if name=='keyboard':
            for k in group[0]['keyboard']:print(f"{k['groups']}: legacy={k['legacy']} flags={k['flags']} kitty={k['kitty_pass']}")
            continue
        if name=='keyboard-apps':
            print(', '.join(group[0]['versions'].values()))
            if 'kitten' in group[0]:
                used=sum(r['kitten']['ctrl_d_via_base'] for r in group)
                print(f'  kitten: physical Ctrl+D shortcut in ru: {used}/{len(group)}')
            for mode in group[0]['apps']:
                for text,keys in sorted({(r['apps'][mode]['text'],tuple(r['apps'][mode]['mappings'])) for r in group}):
                    print(f"  {mode}: {text!r}; {' '.join(keys)}")
            continue
        if name=='startup':
            for i,n in enumerate((1,2,8)):
                g=[r['windows'][i] for r in group];xcpu='-' if g[0]['x_cpu'] is None else f"{median(g,'x_cpu'):.1f}";print(f"{n} window(s): map {median(g,'map_ms'):.1f} ms, visible {median(g,'visible_ms'):.1f} ms, total PSS {median(g,'total_pss_kib')/1024:.1f} MiB, idle st/X {median(g,'st_cpu'):.1f}/{xcpu} %")
            continue
        med=lambda fn:stats.median(fn(r) for r in group);key=lambda k:('    -' if group[0][k] is None else '%5.1f'%med(lambda r:r[k]))
        samples=sorted(x for r in group for x in r['latency_ms']);lat='-' if not samples else f'{stats.median(samples):.1f}/{samples[math.ceil(len(samples)*.95)-1]:.1f} (n={len(samples)})'
        print(f"{name:12s} {med(lambda r:r['producer_frames']/r['actual_seconds']):6.1f}  {key('full_updates')}  {key('st_cpu')}  {key('x_cpu')}   {key('app_cpu')}   {key('x_gpu')}  {lat}")
        for field,label in [('key_to_app_ms','PTY application read'),('key_to_flush_ms','echo XFlush returned')]:
            if field in group[0]:
                values=sorted(v for r in group for v in r[field])
                print(f'  key -> {label} p50/p95: {stats.median(values):.2f}/{values[math.ceil(.95*len(values))-1]:.2f} ms')
        if 'mib_s' in group[0]:
            print(f"  bulk: {key('mib_s')} MiB/s to visible end, {group[0]['lines']} lines; st PSS {median(group,'pss_before_kib')/1024:.2f} -> {median(group,'pss_kib')/1024:.2f} MiB")
            keys=sorted(v for r in group for v in r['bulk_key_ms'])
            if keys:print(f'  key -> app during writes p50/p95: {stats.median(keys):.2f}/{keys[math.ceil(.95*len(keys))-1]:.2f} ms (n={len(keys)})')
        if 'damage_bursts_hz' in group[0]:
            print(f"  damage: {key('damage_bursts_hz')} bursts/s (>3 ms gap); {med(lambda r:r['damage_pixels']/r['elapsed']/1e6):.1f} Mpixel/s")
        if 'observed_fraction' in group[0]:print(f"  observed sequence IDs: {100*median(group,'observed_fraction'):.1f}% of writes (readback adds observer cost)")
        if 'resize_samples' in group[0]:
            ss=[s for r in group for s in r['resize_samples']];pty=[s['pty_ms'] for s in ss if s['pty_ms'] is not None];print(f"  resize to correct corner p50 {median(ss,'pixel_ms'):.1f} ms; PTY resize p50 {round(stats.median(pty),1) if pty else 'unchanged'} ms")
        if 'cava_cpu' in group[0]:print(f"  audio producer + CAVA CPU = {median(group,'app_cpu'):.1f}% + {median(group,'cava_cpu'):.1f}%")


def compare(old,new):
    a,ga=load(old);b,gb=load(new)
    if a['server']!=b['server'] or a['host']!=b['host'] or a.get('schema')!=b.get('schema') or set(ga)!=set(gb):raise ValueError('A/B requires the same host, server, schema, scenes')
    if any(k.startswith('bulk-') for k in ga) and a['args']['bulk_mib']!=b['args']['bulk_mib']:raise ValueError('A/B payload sizes differ')
    for k in ('clean_latency','trace_flush'):
        if bool(a['args'].get(k))!=bool(b['args'].get(k)):raise ValueError(f'A/B measurement profiles differ: {k}')
    for k in ('width','height','font','hz','frame_hz','seconds','keys','idle_seconds','repeat','seed'):
        if a['args'].get(k)!=b['args'].get(k):raise ValueError(f'A/B settings differ: {k}')
    print(f"A -> B on {a['server']}: {a['sha256'][:12]} -> {b['sha256'][:12]}; B - A (CPU percentage points, time in ms)")
    for name,g in ga.items():
        h=gb[name]
        if name=='history-anchor':
            print(name,[(r['anchor_before'],r['anchor_append'],r['anchor_resize']) for r in g], '->',[(r['anchor_before'],r['anchor_append'],r['anchor_resize']) for r in h]);continue
        if name.startswith('history-'):
            print(f"  history records: {a['args']['history_lines']} -> {b['args']['history_lines']}")
        if name=='sync':
            print(name,all(r['sync_verified'] for r in g),'->',all(r['sync_verified'] for r in h));continue
        if name=='keyboard':
            print(name,[(k['groups'],k['kitty_pass']) for k in g[0]['keyboard']], '->',[(k['groups'],k['kitty_pass']) for k in h[0]['keyboard']]);continue
        if name=='keyboard-apps':
            if g[0]['versions']!=h[0]['versions']:raise ValueError('A/B keyboard client versions differ')
            for mode in g[0]['apps']:
                print(mode,[r['apps'][mode]['mappings'] for r in g], '->',[r['apps'][mode]['mappings'] for r in h])
            continue
        if name=='startup':
            for i,n in enumerate((1,2,8)):
                x=[r['windows'][i] for r in g];y=[r['windows'][i] for r in h];print(f"{n} windows visible {median(y,'visible_ms')-median(x,'visible_ms'):+.1f} ms, PSS {(median(y,'total_pss_kib')-median(x,'total_pss_kib'))/1024:+.1f} MiB")
            continue
        if {tuple(r['grid']) for r in g+h} != {tuple(g[0]['grid'])}:raise ValueError(f'PTY grids differ: {name}')
        line=' '.join(f'{k} {median(h,k)-median(g,k):+.1f}' for k in ('st_cpu','x_cpu','full_updates','observed_ids') if g[0].get(k) is not None and h[0].get(k) is not None)
        p=lambda rs:sorted(v for r in rs for v in r['latency_ms'])
        if p(g):line+=f' key-p95 {p(h)[math.ceil(.95*len(p(h)))-1]-p(g)[math.ceil(.95*len(p(g)))-1]:+.1f} ms'
        if 'mib_s' in g[0]:line+=f" throughput {median(h,'mib_s')-median(g,'mib_s'):+.2f} MiB/s; PSS {(median(h,'pss_kib')-median(g,'pss_kib'))/1024:+.2f} MiB"
        if 'resize_samples' in g[0]:line+=f" resize-corner {stats.median(s['pixel_ms'] for r in h for s in r['resize_samples'])-stats.median(s['pixel_ms'] for r in g for s in r['resize_samples']):+.1f} ms"
        print(name,line)

if __name__=='__main__':
    if sys.argv[1:2]==['--compare'] and len(sys.argv)==4:compare(*sys.argv[2:])
    else:
        for path in sys.argv[1:]:report(path)
