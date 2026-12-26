"""One controlled SIGTERM trial after the first active heat sample."""
import argparse
from pathlib import Path
import re
import subprocess
import sys


def check(text):
    if not re.search(r'^RX ACTIVE TXS heat .* on=1 ',text,re.M):
        raise ValueError('missing active RX sample')
    off = text.index('RX TXOFF TXOK off\nRX TXDEMO 0 TXOK demo=0\nRX TXHEAT?')
    result, = re.findall(r'^TX RESULT tx=1 rc=-140 frames=(\d+) fills=\d+ misses=0 ',text,re.M)
    if not (0 < int(result) < 3600 and off < text.index('TX RESULT') < text.index('RX TRACE STOP')
            and ' on=0 ' in text[off:text.index('TX RESULT')]):
        raise ValueError('interrupted shutdown unconfirmed')
    print(f'RX off, TX acknowledged cancellation after {result} uplinks')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tx',required=True)
    parser.add_argument('--rx',required=True)
    parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
    parser.add_argument('--log',required=True,type=Path)
    args = parser.parse_args()
    cmd = [sys.executable,str(Path(__file__).with_name('bench4.py')),
           '--tx',args.tx,'--rx',args.rx,'--log',str(args.log),
           '--shielded-no-actuators','--stop-c','60','--rx-gain','32','--maintenance',
           '--prime','--fixture','--trace','--seek','--cycle-uid','12345679']
    with subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True) as proc:
        for line in proc.stdout:
            if line.startswith('RX ACTIVE '):
                proc.terminate()
                break
        _,error = proc.communicate()
        if 'InterruptedError: Interrupted by signal' not in error or 'unconfirmed' in error:
            raise SystemExit(error or 'Expected an interrupted run')
    check(args.log.read_text())
