"""Run under jt -e to verify the default terminal contract over the PTY."""
import os
import select
import time
import tty


def check():
    assert os.environ['TERM'] == 'xterm-256color'
    assert os.environ['COLORTERM'] == 'truecolor'
    tty.setraw(0)
    fence = b'\x1b[0n'

    def exchange(seq, want):
        os.write(1, seq + b'\x1b[5n')
        end = time.monotonic() + 2
        reply = b''
        while not reply.endswith(fence):
            assert select.select([0], [], [], max(0, end-time.monotonic()))[0], (seq, reply)
            reply += os.read(0, 512)
        assert reply == want + fence, (seq, reply, want)

    exchange(b'\x1b[c', b'\x1b[?62;22;52c')
    query = b'\x1bP$qm\x1b\\'
    for sgr, report in [(b'0', b'0'), (b'4:3', b'0;4:3'),
                        (b'0;48;2;1;2;3', b'0;48:2::1:2:3'),
                        (b'0;1;2;3;5;7;8;9;21;91', b'0;1;2;3;5;7;8;9;4:2;38:5:9'),
                        (b'0;38;5;0;58:2::255:0:128', b'0;38:5:0;58:2::255:0:128'),
                        (b'4:5;58;5;0', b'0;4:5;38:5:0;58:5:0'), (b'24;39;59', b'0')]:
        exchange(b'\x1b[' + sgr + b'm' + query, b'\x1bP1$r' + report + b'm\x1b\\')
    exchange(b'\x1bP$qm;junk\x1b\\', b'\x1bP0$r\x1b\\')
    exchange(b'\x1bPother\x1b\\', b'')
    exchange(b'\x1b[?2026$p', b'\x1b[?2026;2$y')


if __name__ == '__main__':
    check()
    print('TERM, COLORTERM, DA1, SGR status strings and sync: PASS')
