"""Run inside st -t initial -e python3 ... on X11."""
import os
import subprocess
import tty


tty.setraw(0)
def check(seq, title, icon):
    os.write(1, seq.encode() + b'\x1b[5n')
    assert os.read(0, 64) == b'\x1b[0n'  # parsed, not merely written to the PTY
    props = subprocess.check_output(['xprop', '-id', os.environ['WINDOWID'],
        '_NET_WM_NAME', '_NET_WM_ICON_NAME'], text=True).splitlines()
    assert [s.split(' = ', 1)[1] for s in props] == [f'"{s}"' for s in (title, icon)], props

both = 'build;\u0442\u0435\u0441\u0442' + ';' * 24 + '42;'
check('\x1b]0;' + both + '\a', both, both)
check('\x1b]1;;icon;;\x1b\\', both, ';icon;;')
check('\x1b]2;build;test;42\a', 'build;test;42', ';icon;;')
check('\x1b[22t\x1bklegacy;title\x1b\\', 'legacy;title', ';icon;;')
check('\x1b[23t', 'build;test;42', ';icon;;')
check('\x1b]0;\a', 'initial', 'initial')
