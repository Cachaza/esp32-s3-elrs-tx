"""Finite, separated 4.x trials. Abort on unconfirmed shutdown, timing fault or heat."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tx', required=True)
parser.add_argument('--rx', required=True)
parser.add_argument('--shielded-no-actuators', action='store_true', required=True)
parser.add_argument('--out', type=Path, required=True)
parser.add_argument('--gains', type=int, nargs='+', required=True)
parser.add_argument('--stop-c', required=True, type=int)
experiment = parser.add_mutually_exclusive_group()
experiment.add_argument('--maintenance',action='store_true')
experiment.add_argument('--compare-prime',action='store_true',
                        help='reset the RX with esptool before each unprimed, primed, primed, unprimed run')
parser.add_argument('--prime',action='store_true')
experiment.add_argument('--compare-phase',action='store_true',
                        help='compare 8 and 80 misses before dropping initial timing')
experiment.add_argument('--compare-seek-reset',action='store_true',
                        help='compare ordinary and sync-only search after an RX reset on each trial')
experiment.add_argument('--compare-seek',action='store_true',
                        help='compare ordinary and sync-only search with a --seek RX')
experiment.add_argument('--compare-priority',action='store_true',
                        help='compare reference-hop order with limit 80 and normal syncs')
experiment.add_argument('--compare-reset',action='store_true',
                        help='repeat the phase comparison with a freshly reset, primed RX each time')
experiment.add_argument('--compare-combined',action='store_true',
                        help='compare normal and revised band TX schedules with phase limit 80 for both')
experiment.add_argument('--compare-band',action='store_true',
                        help='alternate normal and search-band TX schedules with RX preparation')
experiment.add_argument('--compare-startup', action='store_true',
                    help='alternate normal, early, early, normal at one receive gain')
args = parser.parse_args()
if args.prime and not args.maintenance:
    parser.error('--prime requires --maintenance')
band = args.compare_band or args.compare_combined
seek = args.compare_seek or args.compare_seek_reset
phase = args.compare_phase or args.compare_reset or args.compare_priority or seek
reset = args.compare_prime or args.compare_reset or args.compare_seek_reset
prepared = args.maintenance or args.compare_prime or band or phase
if (args.compare_startup or args.compare_prime or band or phase) and (len(args.gains)%4 or len(set(args.gains))!=1):
    parser.error('comparison needs a multiple of four identical gains for balanced order')
args.out.mkdir(exist_ok=False, parents=True)
for index, gain in enumerate(args.gains):
    if index:
        # Keep at least one complete hop sequence of silence between commands.
        time.sleep(3.84)
    log = args.out / f'{index:03d}.log'
    startup = ('normal','early','early','normal')[index%4] if args.compare_startup else None
    alternate = index%4 in (1,2)
    if band:
        startup = 'band' if alternate else 'normal'
    limit = 80 if args.compare_combined or args.compare_priority or (alternate and not seek) else 8
    prime = band or phase or args.prime or (args.compare_prime and alternate)
    if reset:
        subprocess.run([sys.executable,'-m','esptool','--chip','esp32s3','-p',args.rx,'run'],
                       stdout=subprocess.DEVNULL,check=True)
        # Allow native USB to re-enumerate after hard reset, as in the bench probe.
        time.sleep(2)
    process = subprocess.Popen([sys.executable,str(Path(__file__).with_name('bench4.py')),
        '--tx',args.tx,'--rx',args.rx,'--shielded-no-actuators','--fixture','--trace',
        '--stop-c',str(args.stop_c),'--rx-gain',str(gain),'--log',str(log)]
        + (['--startup',startup] if startup else [])
        + (['--maintenance'] if prepared else [])
        + (['--seek'] if seek and alternate else [])
        + (['--probe-order','priority' if alternate else 'normal'] if args.compare_priority else [])
        + (['--prime'] if prime else [])
        + (['--phase-limit',str(limit)] if phase or args.compare_combined else []),
        stdout=subprocess.DEVNULL,stderr=subprocess.PIPE,text=True)
    try:
        _, stderr = process.communicate()
    except KeyboardInterrupt:
        # The foreground child gets the same signal. subprocess.run would
        # kill it before it can confirm TXOFF and finish draining RX records.
        process.communicate()
        raise SystemExit('Series interrupted. Check the last shutdown and trace before resuming.')
    data = log.read_text()
    def fields(key):
        line, = [s for s in data.splitlines() if s.startswith(key+' ')]
        return dict(re.findall(r'(\w+)=(-?\d+)',line))
    error = (stderr.strip().splitlines()[-1:] or [f'exit {process.returncode}']) if process.returncode else []
    print(index, gain, error, flush=True)
    if error and not error[0].startswith('ValueError: '+str(log)+':'):
        raise SystemExit('Run aborted. Check log and reset both boards before continuing.')
    preparation='SEEK' if seek and alternate else 'PRIME' if prime else 'PREP'
    if reset and fields('RX TRACE '+preparation)['age']!='-1':
        raise SystemExit('RX timer was already running after reset')
    if (startup or prepared) and fields('TX STARTUP')['extra'] != str({None:0,'normal':0,'early':1,'band':3}[startup]):
        raise SystemExit('TX startup schedule did not match request')
    if fields('TX RESULT')['rc']!='0' or 'RX TXOFF TXOK off\nRX TXDEMO 0 TXOK demo=0\nRX TXHEAT?' not in data:
        raise SystemExit('TX fault or shutdown unconfirmed. Reset both boards.')
    heat = re.findall(r'RX TXHEAT\? TXS heat temp=(-?\d+) raw=-?\d+ on=0 ',data)
    if len(heat)!=2 or max(int(heat[-1])*10,int(fields('TX PROFILE')['temp10'])) >= args.stop_c*10:
        raise SystemExit('Thermal stop or missing temperature. Check setup before continuing.')
    print('uplinks',fields('RX TRACE STOP')['records'],'telemetry',fields('TX TLM')['valid'],
          'RX C',heat[-1], 'TX 0.1C',fields('TX PROFILE')['temp10'],flush=True)
