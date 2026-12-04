"""Linux procfs counters shared by the terminal workloads."""
import os
from pathlib import Path

HZ = os.sysconf('SC_CLK_TCK')

def cpu(pid):
    if not pid:
        return None
    fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
    return sum(map(int, fields[11:13])) / HZ

def gpu(pid):
    # Only this X server's render engine; DRM fd duplicates can share a client ID.
    if not pid:
        return None
    clients = {}
    try:
        for fd in Path(f'/proc/{pid}/fdinfo').iterdir():
            try:
                info = dict(x.split(':', 1) for x in fd.read_text().splitlines() if ':' in x)
            except FileNotFoundError:
                continue
            if 'drm-engine-render' in info:
                clients[info['drm-client-id']] = int(info['drm-engine-render'].split()[0])
    except PermissionError:
        return None
    return sum(clients.values()) if clients else None

def pss_kib(pid):
    return int(next(l.split()[1] for l in Path(f'/proc/{pid}/smaps_rollup').read_text().splitlines() if l.startswith('Pss:')))
