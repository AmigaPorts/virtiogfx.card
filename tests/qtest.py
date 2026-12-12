# SPDX-License-Identifier: MPL-2.0
"""Run the test executable against an isolated, diskless Q35 guest."""
import json
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time


def timeout(*args):
    raise TimeoutError


def connect(path):
    for _ in range(100):
        with socket.socket(socket.AF_UNIX) as sock:
            try:
                sock.connect(str(path))
                sock.settimeout(5)
                return sock.makefile('rwb', buffering=0)
            except OSError:
                time.sleep(0.05)
    raise RuntimeError(path)


def exercise(root, command):
    qmp = connect(root / 'qmp')
    wire = connect(root / 'qt')

    def request(name, **args):
        qmp.write(json.dumps({'execute': name, 'arguments': args}).encode() + b'\n')
        while True:
            result = json.loads(qmp.readline())
            if 'return' in result:
                return result['return']
            assert 'error' not in result, result

    def qt(line):
        wire.write(line.encode() + b'\n')
        answer = wire.readline().decode().strip()
        assert answer.startswith('OK'), (line[:80], answer)
        return answer[3:]

    assert 'QMP' in json.loads(qmp.readline())
    request('qmp_capabilities')
    time.sleep(2)
    request('stop')
    card, = [d for d in request('query-pci')[0]['devices'] if d['qdev_id'] == 'gpu']
    bars = {r['bar']: r for r in card['regions'] if r['type'] == 'memory'}
    bdf = card['slot'] * 8 + card['function']
    qt('outl 0xcf8 0x80000060')
    ecam = int(qt('inl 0xcfc'), 16) & 0xf0000000
    assert ecam and card['bus'] == 0
    base = ecam + bdf * 4096
    original = int(qt(f'readw {base + 4:#x}'), 16)
    qt(f'writew {base + 4:#x} {(original | 0x402) & ~4:#x}')

    frames = 0
    client = subprocess.Popen(command, text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        for line in client.stdout:
            op, address, width, value = line.split()
            a, w, v = int(address, 16), int(width, 16), int(value, 16)
            answer = '1'
            if op == 'config':
                assert a + w <= 256
                answer = qt(f'read{ {1:"b",2:"w",4:"l"}[w]} {base+a:#x}')
            elif op == 'map':
                bar = bars[a]
                assert w + v <= bar['size'] and bar['address'] > 0
                answer = hex(bar['address'] + w)
            elif op == 'master':
                qt(f'writew {base + 4:#x} {original | 0x406:#x}')
            elif op in ('read', 'write'):
                assert any(r['address'] <= a and a + w <= r['address'] + r['size'] for r in bars.values())
                suffix = {1:'b', 2:'w', 4:'l'}[w]
                if op == 'read':
                    answer = qt(f'read{suffix} {a:#x}')
                else:
                    qt(f'write{suffix} {a:#x} {v:#x}')
            elif op == 'publish':
                qt(f'write {a:#x} {w:#x} 0x{value}')
            elif op == 'collect':
                answer = qt(f'read {a:#x} {w:#x}')[2:]
            elif op == 'mode':
                size = (a, w)
                pitch = (a + 16) * 4
                print('display', size, 'EDID bytes', v, flush=True)
            elif op == 'pixels':
                assert w == pitch * size[1]
                # Mark both edges. Each pan must expose the expected columns.
                bg = bytes((0x12, 0x34, 0x56 + frames, 0xff))
                fg = bytes((0x47, 0x9a, 0xad, 0xff))
                qt(f'memset {a:#x} {w:#x} 0')
                row = bg * size[0] + fg * 16
                for pos in (a, a + w - pitch):
                    qt(f'write {pos:#x} {pitch:#x} 0x{row.hex()}')
            elif op == 'frame':
                assert frames == a
                output = root / 'screen.ppm'
                request('screendump', filename=str(output))
                with output.open('rb') as f:
                    assert f.readline().strip() == b'P6'
                    assert tuple(map(int, f.readline().split())) == size
                    assert f.readline().strip() == b'255'
                    pixels = f.read()
                expected = bg[2::-1] * (size[0] - w) + fg[2::-1] * w
                # Some QEMU versions include the RGB24 surface's row
                # padding in PPM output when the display width is odd.
                row_size = len(expected)
                if len(pixels) != row_size * size[1]:
                    stride = (row_size + 3) & ~3
                    assert len(pixels) == stride * size[1]
                    pixels = b''.join(pixels[i:i + row_size] for i in range(0, len(pixels), stride))
                assert pixels[:len(expected)] == expected, (pixels[:12], expected[:12])
                assert pixels[-len(expected):] == expected
                assert not any(pixels[len(expected):-len(expected)])
                frames += 1
            else:
                raise RuntimeError(op)
            client.stdin.write(answer + '\n')
            client.stdin.flush()
        assert client.wait(timeout=5) == 0 and frames == 4
        print('Four scanout captures matched. Blank and lost-completion reset passed.')
    finally:
        if client.poll() is None:
            client.kill()
        client.wait()
        qt(f'writew {base + 4:#x} {original:#x}')


if __name__ == '__main__':
    signal.signal(signal.SIGALRM, timeout)
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        machine = subprocess.Popen([
            'qemu-system-x86_64', '-machine', 'q35', '-m', '256M', '-accel', 'tcg', '-nic', 'none',
            '-vga', 'none', '-device', sys.argv[1] + ',id=gpu', '-display', 'none', '-no-reboot',
            '-qmp', f'unix:{path}/qmp,server=on,wait=off', '-qtest', f'unix:{path}/qt,server=on,wait=off',
            '-qtest-log', '/dev/null',
        ])
        try:
            signal.alarm(40)
            exercise(path, sys.argv[2:])
        finally:
            signal.alarm(0)
            machine.terminate()
            try:
                machine.wait(timeout=4)
            except subprocess.TimeoutExpired:
                machine.kill()
                machine.wait()
