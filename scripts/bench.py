"""One controlled 3.x capture with ChiplessLRS on native USB."""
import argparse
import pathlib
import time
import serial
from check_log import check

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tx',required=True)
    parser.add_argument('--rx',required=True)
    parser.add_argument('--log',required=True,type=pathlib.Path)
    parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
    args = parser.parse_args()
    with args.log.open('x') as out, serial.Serial(args.rx,115200,timeout=.1) as rx, \
         serial.Serial(args.tx,115200,timeout=.1) as tx:
        time.sleep(1)  # USB-UART bridges may reset at open
        for port,cmd,want in [(tx,b'STATUS',b'STATUS rf_build=1'), (rx,b'ELRSUID?',b'ELRSUID ')]:
            port.reset_input_buffer()
            port.write(cmd+b'\n')
            reply = port.readline()
            if not reply.startswith(want):
                raise RuntimeError(f'{cmd} failed: {reply!r}')
        # Three 1.28 s sync opportunities. Allow extra time for LUT and PLL setup and loss detection.
        rx.write(b'ELRSHOP 12345679 6 6\n')
        time.sleep(.15)
        if rx.in_waiting:
            raise RuntimeError(rx.readline())
        tx.write(b'SHIELDED TEST 3 12345679\n')
        end = time.monotonic()+8
        seen = 0
        while time.monotonic() < end:
            while tx.in_waiting:
                line = tx.readline().decode(errors='replace').strip()
                print('TX',line,file=out,flush=True)
                print('TX',line[:200])
            line = rx.readline().decode(errors='replace').strip()
            if not line:
                continue
            print(line,file=out,flush=True)
            if line.startswith('H '):
                seen += 1
                if seen <= 3: print(line)
            else:
                print(line)
            if line.startswith(('HOPEND','ERR')):
                break
        print(seen,'logged packets')
    check(args.log, 'v3')

if __name__ == '__main__':
    main()
