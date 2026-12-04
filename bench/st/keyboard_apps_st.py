"""Exercise real Neovim mappings directly and inside an isolated tmux server."""
import os
import re
from pathlib import Path
import shlex
import subprocess as sp
import tempfile
import time

from keys_st import load_layout

LUA = '''
local function log(value)
  vim.fn.writefile({value}, vim.env.BENCH_KEY_LOG, 'a')
end
for _, k in ipairs({'<CR>', '<S-CR>', '<Tab>', '<C-I>'}) do
  vim.keymap.set('i', k, function() log(k) end)
end
vim.keymap.set('i', '<F12>', function()
  log(vim.api.nvim_get_current_line())
  vim.cmd('qa!')
end)
vim.api.nvim_create_autocmd('VimEnter', {callback = function()
  vim.cmd('startinsert')
  vim.defer_fn(function() log('ready') end, 300)
end})
'''


def wait_for(predicate, reason):
    end = time.monotonic() + 6
    while not predicate():
        if time.monotonic() > end:
            raise RuntimeError(reason)
        time.sleep(.01)


def recorded(argv, log):
    # Record both directions of the PTY conversation.
    return ['script', '-qef', '-I', str(log)+'.in', '-O', str(log)+'.out',
            '-c', shlex.join(map(str, argv))]


def kitten_shortcut(binary, lib, creds, env, root, kitten):
    # No English group: the base key can only come from the terminal event.
    load_layout('ru')
    log = root/'kitten'
    transcript = log.with_suffix('.out')
    def output():
        data = transcript.read_bytes() if transcript.exists() else b''
        return re.sub(rb'\x1b\[[0-9;:]*m', b'', data).decode('utf-8', 'replace')
    def ctrl(name):
        for key,down in [('Control_L',1),(name,1),(name,0),('Control_L',0)]:
            lib.key_state(key.encode(),down)
    cmd = recorded([kitten, 'show-key', '-m', 'kitty'], log)
    with sp.Popen([binary, '-g', '80x24', '-e', *cmd], env=dict(env,SHELL='/bin/sh'), **creds) as p:
        try:
            wait_for(lib.mapped, 'kitten: window not mapped')
            lib.key_focus(1)
            wait_for(lambda:'Ctrl+D will terminate' in output(), 'kitten: not ready')
            lib.typed(lib.physical_q(),0,0,0)
            wait_for(lambda:'Alternate key: q' in output(), 'kitten did not decode base q')
            ctrl('Cyrillic_ve')  # Physical D in the Russian layout.
            # A release may still be printed after Quit on the press; it is not a failed shortcut.
            def printed_press():return 'ctrl+\u0432 press' in output().casefold()
            wait_for(lambda:p.poll() is not None or printed_press(), 'kitten did not handle Ctrl+D')
            used_base = not printed_press()
            if not used_base:
                load_layout('us')
                ctrl('d')
            if p.wait(timeout=4):raise RuntimeError('kitten exited unsuccessfully')
            received = log.with_suffix('.in').read_bytes()
            ctrl_d = re.search(rb'\x1b\[1074::100;5(?:;1074)?u', received)
            if b'\x1b[1081::113;1;1081u' not in received or not ctrl_d:
                raise RuntimeError(f'missing alternate key in kitten PTY input: {received!r}')
            return dict(base_q=True, ctrl_d_hex=ctrl_d[0].hex(), ctrl_d_via_base=used_base)
        finally:
            if p.poll() is None:p.kill()


def measure(args, lib, creds, env):
    load_layout('us+ru:2')
    q = lib.physical_q()
    if not q:
        raise RuntimeError('no XKB AD01 key')
    nvim = os.getenv('BENCH_NVIM', 'nvim')
    env = dict(env, XMODIFIERS='@im=none', NVIM_APPNAME='nvim-st-bench')
    versions = {name: sp.check_output(cmd, env=env, text=True).splitlines()[0]
                for name, cmd in [('nvim', [nvim, '--version']), ('tmux', ['tmux', '-V'])]}
    results = {}
    with tempfile.TemporaryDirectory(prefix='st-key-apps-') as tmp:
        root = Path(tmp)
        if creds:
            os.chown(root, creds['user'], creds['group'])
        env['TERMINFO'] = str(root/'terminfo')
        sp.run(['tic', '-x', '-o', env['TERMINFO'], str(Path(__file__).resolve().parents[2]/'st.info')],
               env=env, check=True, **creds)
        for mode in ('direct', 'tmux-default', 'tmux-extended'):
            path = root/mode
            path.mkdir()
            if creds:
                os.chown(path, creds['user'], creds['group'])
            init, log = path/'init.lua', path/'mappings'
            init.write_text(LUA)
            child_env = dict(env, SHELL='/bin/sh', BENCH_KEY_LOG=str(log),
                             XDG_STATE_HOME=str(path/'state'), NVIM_LOG_FILE=str(path/'nvim.log'))
            inner = recorded([nvim, '-u', init, '-i', 'NONE', '--noplugin'], path/'nvim')
            tmux = ['tmux', '-S', str(path/'tmux.sock')]
            cfg = path/'tmux.conf'
            cfg.write_text('set -g default-terminal tmux-256color\n' + (
                'set -s extended-keys on\nset -s extended-keys-format csi-u\n'
                "set -as terminal-features ',st-256color:extkeys'\n" if mode == 'tmux-extended' else ''))
            cmd = inner if mode == 'direct' else recorded(
                [*tmux, '-f', cfg, 'new-session', shlex.join(inner)], path/'tmux')
            p = sp.Popen([args.binary, '-g', '80x24', '-f', args.font, '-e', *cmd],
                         env=child_env, **creds)
            try:
                wait_for(lambda: lib.mapped() or p.poll() is not None, f'{mode}: window not mapped')
                if p.poll() is not None:
                    raise RuntimeError(f'{mode}: terminal exited before input ({p.returncode})')
                lib.key_focus(1)
                wait_for(log.exists, f'{mode}: Neovim did not start')
                lib.typed(q, 0, 0, 0)
                lib.typed(q, 1, 0, 0)
                lib.typed(0, 0, 0, 0)
                lib.typed(0, 0, 1, 0)
                for k, down in [('Tab', 1), ('Tab', 0), ('Control_L', 1),
                                ('i', 1), ('i', 0), ('Control_L', 0), ('F12', 1), ('F12', 0)]:
                    lib.key_state(k.encode(), down)
                p.wait(timeout=6)
                events = log.read_text().splitlines()
                if p.returncode or len(events) != 6 or events[-1] != 'q\u0439':
                    raise RuntimeError(f'{mode}: unexpected exit or input: {p.returncode}, {events!r}')
                nvim_out = (path/'nvim.out').read_bytes()
                outer_out = nvim_out if mode == 'direct' else (path/'tmux.out').read_bytes()
                sent = (path/'nvim.in').read_bytes()
                keys = events[1:-1]
                if mode == 'direct' and (keys != ['<CR>', '<S-CR>', '<Tab>', '<C-I>'] or
                                         b'\x1b[>3u' not in nvim_out or b'\x1b[?0u' not in sent):
                    raise RuntimeError(f'Neovim did not negotiate Kitty Keyboard: {events!r}')
                results[mode] = dict(text=events[-1], mappings=keys,
                                     kitty_probe_reply=b'\x1b[?0u' in sent,
                                     kitty_request=b'\x1b[>3u' in nvim_out,
                                     xterm_request=b'\x1b[>4;2m' in nvim_out,
                                     outer_xterm_request=b'\x1b[>4;2m' in outer_out)
            except Exception as exc:
                detail = {f.name: repr(f.read_bytes()[-800:]) for f in path.glob('*.out')}
                raise RuntimeError(f'{mode}: {exc}; PTY output: {detail}') from exc
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
                if mode != 'direct':
                    sp.run([*tmux, 'kill-server'], env=child_env, **creds, capture_output=True)
        trial = dict(versions=versions, apps=results)
        if kitten := os.getenv('BENCH_KITTEN'):
            versions['kitten'] = sp.check_output([kitten,'--version'],text=True).strip()
            trial['kitten'] = kitten_shortcut(args.binary, lib, creds, env, root, kitten)
        return trial
