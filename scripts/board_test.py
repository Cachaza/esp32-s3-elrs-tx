"""Non-radiating USB-JTAG checks. Refuse an RF-capable build."""
import argparse
import re
import time
from serial import Serial

def frame(channels,status=b""):
    bits = sum(c << (11*i) for i, c in enumerate(channels))
    body = b'\x16' + bits.to_bytes(22, 'little') + status
    crc = 0
    for byte in body:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ (0xd5 if crc & 128 else 0)) & 255
    return bytes([0xee,len(body)+1]) + body + bytes([crc])


def run(port, disconnected):
    # A full hop cycle is 3.84 s plus LUT setup and USB transport.
    with Serial(port,115200,timeout=6) as dev:
        def command(line):
            dev.write((line+'\n').encode())
            reply = dev.readline().decode().strip()
            print(reply,flush=True)
            return reply
        if not command('STATUS').startswith('STATUS rf_build=0'):
            raise RuntimeError('Flash the dry image first')
        assert command('SHIELDED TEST 4 12345679') == 'INVALID'
        assert command('DRY 5 12345679') == 'INVALID'
        assert command('DRY 3 00000000') == 'INVALID'
        if disconnected:
            for invert in (0, 1):
                assert command(f'INVERT {invert}') == 'OK'
                reply = command('PADTEST DISCONNECTED')
                assert reply.startswith(f'PAD invert={invert} bytes=12 match=1 released=1 us=')
                # Must fit before the next 5 ms RC frame, less 650 us input wire time.
                assert int(reply.split('=')[-1]) < 5000-650
        channels = [0,1,172,1811,992,993,191,1792,255,256,511,512,1023,1024,1984,2047]
        packed = frame(channels)
        expected = ' '.join(map(str,channels))
        assert command('RC '+packed.hex()) == 'RC '+expected
        extended = frame(channels,b'\x01')
        assert command('RC '+extended.hex()) == 'RC '+expected
        assert command('LOOP '+extended.hex()) == 'LOOP 27 27'
        assert command('STATUS') == 'STATUS rf_build=0 uart=fresh '+expected
        corrupt = packed[:-1] + bytes([packed[-1]^1])
        assert command('RC '+corrupt.hex()) == 'BAD RC'
        assert command('LOOP '+packed.hex()) == 'LOOP 26 26'
        time.sleep(.001)  # UART RX task polls each ms. Sample inside the 16 ms freshness window.
        assert command('STATUS') == 'STATUS rf_build=0 uart=fresh '+expected
        assert command('LOOP '+corrupt.hex()) == 'LOOP 26 26'
        time.sleep(.020)
        assert command('STATUS') == 'STATUS rf_build=0 uart=stale'
        assert 'frames=0 fills=0' in command('UART 3 12345679')
        assert command('WAVE 0123456789abcdef') == open('.local/wave.txt').read().strip()
        for fault in ('DROP','BADCRC','LOSS'):
            print(fault)
            first = command(f'{fault} 4 12345679')
            if fault != 'LOSS':
                # First 4 ms scheduling check after the one-hop 16 ms timeout.
                age=int(re.fullmatch(r'CUTOFF age_us=(\d+) slot=\d+',first).group(1))
                assert 16000 < age <= 20000
                sent = dev.readline().decode().strip()
                print(sent)
                n = int(sent.split('=')[1])
                assert (n==256 if fault=='DROP' else n>256)
            else:
                assert first == 'FIXTURE sent=768'
            result = dev.readline().decode().strip()
            print(result)
            if fault == 'LOSS':
                assert 'tx=0 rc=0 frames=960 fills=8640 misses=0' in result
            else:
                assert 'rc=-61' in result and 320 <= int(re.search(r'frames=(\d+)',result).group(1)) <= 324
            assert command('STATUS') == 'STATUS rf_build=0 uart=stale'
        for version in (3,4):
            result = command(f'DRY {version} 1234567{6+version%2}')
            assert 'tx=0 rc=0 frames=960 fills=8640 misses=0' in result
            worst,budget = map(int,re.search(r'worst_cycles=(\d+) budget=(\d+)',result).groups())
            assert 0 < worst < budget

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('port')
    parser.add_argument('--gpio17-disconnected',action='store_true',
                        help='drive GPIO17 for the disconnected pad test')
    args = parser.parse_args()
    run(args.port, args.gpio17_disconnected)
