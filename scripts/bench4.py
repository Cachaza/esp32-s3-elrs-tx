"""One controlled 4.x test using the villimikko receiver fixture."""
import time
import pathlib
import argparse
import serial
from check_log import check

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tx',required=True)
    parser.add_argument('--rx',required=True)
    parser.add_argument('--log',required=True,type=pathlib.Path)
    parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
    parser.add_argument('--telemetry', action='store_true')
    parser.add_argument('--fixture',action='store_true')
    args = parser.parse_args()
    if args.fixture: args.telemetry = True
    with args.log.open('x') as out, serial.Serial(args.rx,115200,timeout=.5) as rx, \
         serial.Serial(args.tx,115200,timeout=.2) as tx:
        def log(*parts):
            print(*parts,flush=True)
            print(*parts,file=out,flush=True)
        def ask(cmd):
            rx.write((cmd+'\n').encode())
            reply=rx.readline().decode(errors='replace').strip()
            log('RX',cmd,reply)
            if not reply.startswith(('TXOK','TXS ')):
                raise RuntimeError(cmd)
            return reply
        time.sleep(1)
        tx.reset_input_buffer()
        rx.reset_input_buffer()
        tx.write(b'STATUS\n')
        if not tx.readline().startswith(b'STATUS rf_build=1'):
            raise RuntimeError('Expected idle transmitter')
        ask('TXOFF')
        ask('TXHEAT?')
        ask('TXRATE 27')
        ask('TXN?')
        try:
            if args.telemetry:
                ask('TXLONG 1')
                if args.fixture: ask('TXDEMO 1')
                ask('TXON')
            mode = 'FIXTURE' if args.fixture else 'TLM' if args.telemetry else 'TEST'
            tx.write(f'SHIELDED {mode} 4 12345679\n'.encode())
            start = time.monotonic()
            # Center of each 1.28 s block after the measured ~330 ms setup.
            for t in (0.97,2.25,3.53):
                time.sleep(max(0,t+start-time.monotonic()))
                ask('TXSERCH?')
            while time.monotonic()-start < 6:
                line=tx.readline().decode(errors='replace').strip()
                if line: log('TX',line)
                if line.startswith('RESULT'): break
            ask('TXN?')
            ask('TXW?')
            ask('TXACQ?')
        finally:
            ask('TXOFF')
            if args.fixture: ask('TXDEMO 0')
            ask('TXHEAT?')
    check(args.log, 'fixture' if args.fixture else 'stats' if args.telemetry else 'v4')

if __name__ == '__main__':
    main()
