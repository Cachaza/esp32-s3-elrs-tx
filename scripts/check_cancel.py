"""One isolated endurance abort test. The RX must stay silent."""
import argparse
import time
from pathlib import Path
import serial
from bench4 import validate

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tx',required=True)
parser.add_argument('--rx',required=True)
parser.add_argument('--log',required=True,type=Path)
parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
args=parser.parse_args()
with args.log.open('x') as out, serial.Serial(args.rx,115200,timeout=.5) as rx, serial.Serial(args.tx,115200,timeout=.5) as tx:
    time.sleep(1)
    def ask(port,cmd):
        port.reset_input_buffer()
        port.write((cmd+'\n').encode())
        reply=port.readline().decode().strip()
        print(cmd,reply,file=out,flush=True)
        return reply
    for cmd in ('TXOFF','TXDEMO 0','TXOUT?','TXSER?','TXHEAT?'):
        result=validate(cmd,ask(rx,cmd))
    if int(result.split('temp=')[1].split()[0])>=60: raise SystemExit('RX at thermal stop')
    if not ask(tx,'STATUS').startswith('STATUS rf_build=1') or 'cycle=3840' not in ask(tx,'BUILD').split():
        raise SystemExit('Idle endurance build required')
    tx.write(b'SHIELDED CYCLE 4 12345679\n')
    try:
        # One sync interval, including setup, puts the stop inside sequence 1.
        time.sleep(1.28)
    finally:
        tx.write(b'!')
    start=time.monotonic()
    # Read the complete age table too, over the same 115200 baud UART.
    while time.monotonic()-start<6:
        line=tx.readline().decode().strip()
        if line: print(line,file=out,flush=True)
        if line.startswith('RESULT '):
            fields=dict(x.split('=') for x in line.split()[1:])
            # ECANCELED is 140 in the pinned Xtensa newlib.
            if int(fields['rc'])!=-140 or not 0<int(fields['frames'])<900:
                raise SystemExit(line)
            print(line)
            break
    else:
        raise SystemExit('Stop unconfirmed. Reset TX.')
