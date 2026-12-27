"""One controlled 4.x test using the villimikko receiver fixture."""
import time
import signal
import sys
import re
import pathlib
import argparse
from check_log import check

EXPECTED = {'TXOFF':'TXOK off','TXON':'TXOK on','TXDEMO 1':'TXOK demo=1',
            'TXDEMO 0':'TXOK demo=0','TXLONG 1':'TXOK long=1','TXRATE 27':'TXOK rate',
            'TXOUT?':'TXERR outputs disabled','TXSER?':'TXERR outputs disabled',
            'TXACQ 8 1':'TXOK acq','TXACQ 80 1':'TXOK acq',
            'TRACE START':'TXS records=0'}


def validate(cmd, reply, cycle=False):
    if cmd in EXPECTED:
        valid = reply == EXPECTED[cmd]
    elif cmd == 'TRACE FIXTURE':
        valid = re.fullmatch(r'TXS uid=[0-9a-f]{8} slots=3840 guard=1 bytes=76800',reply)
    elif cmd.startswith('TRACE CODES '):
        valid = re.fullmatch(r'TXS chunk='+cmd[-1]+r' codes=(?:[FQ][0-9abc]){0,60}',reply)
    elif cmd == 'TRACE REPLIES' and cycle:
        m = re.fullmatch(r'TXS cal=\d+ n=(\d+) chunks=4 blocked=\d+',reply)
        valid = m and int(m[1])<=240
    elif cmd == 'TRACE BUILD':
        valid = re.fullmatch(r'TXS elf=[0-9a-f]{64}', reply)
    elif cmd == 'TRACE INFO':
        valid = re.fullmatch(r'TXS first=\d+ applied=\d+ sync=\d+ recal=\d+ end=\d+',reply)
    elif cmd == 'TRACE SEARCH':
        valid = re.fullmatch(r'TXS probes=\d+ triggers=\d+ locked=[01]',reply)
    elif cmd == 'TRACE ORDER':
        valid = re.fullmatch(r'TXS priority=[01] reordered=\d+',reply)
    elif cmd in ('TRACE PREP','TRACE PRIME','TRACE PRIORITY','TRACE SEEK'):
        m = re.fullmatch(r'TXS at=(\d+) age=(-1|\d+) did=([01]) took=(\d+) count=(\d+) primed=(\d+) stale=([01])',reply)
        valid = (m and int(m[3]) == (m[7]=="1" or int(m[2]) >= (282_000_000 if cycle else 294_000_000))
                 and int(m[6]) <= (0 if cmd=='TRACE PREP' else 60))
    elif cmd == 'TRACE REPLIES':
        m = re.fullmatch(r'TXS cal=\d+ n=(\d+) codes=((?:[FQ][0-9abc]){0,60})',reply)
        valid = m and len(m[2]) == 2*int(m[1])
    elif cmd == 'TRACE STATE':
        valid = re.fullmatch(r'TXS updates=\d+ age_ms=\d+ lost=[01] trips=\d+ cutoff_ms=\d+',reply)
    elif cmd.startswith('TRACE ') and cmd[6:].isdigit():
        size = 40 if cycle else 36
        valid = re.fullmatch(rf'TXS(?: [0-9a-f]{{{size}}}){{1,4}}',reply)
    else:
        prefix = {'TXSERCH?':'channels us ', 'TXN?':'t=', 'TXW?':'why ',
                  'TXACQ?':'acq ', 'TXHEAT?':'heat ', 'TRACE STOP':'records='}
        valid = reply.startswith('TXS '+prefix[cmd])
        if cmd == 'TXHEAT?':
            valid = valid and 'on=0' in reply.split()
    if not valid:
        raise RuntimeError(f'{cmd} received {reply!r}')
    return reply


def shutdown(rx, ask, fixture):
    errors = []
    for cmd in ['TXOFF'] + (['TXDEMO 0'] if fixture else []) + ['TXHEAT?']:
        try:
            rx.reset_input_buffer()
            ask(cmd)
        except Exception as exc:
            errors.append(str(exc))
    if errors:
        raise RuntimeError(f'Shutdown unconfirmed, reset both boards. {errors}')


def confirm_stop(tx, log, expected_frames=3600):
    # The 115200 baud age dump alone takes ~1.55 s after a stop.
    # Reuse the short fixture's 6 s command budget, including serial delays.
    start = time.monotonic()
    try:
        # Soak polling can leave a 1 ms timeout. Restore at least the normal
        # 200 ms TX read window so a USB delivery gap won't split RESULT.
        if tx.timeout is not None and tx.timeout < .2:
            tx.timeout = .2
        while time.monotonic()-start < 6:
            line = tx.readline().decode(errors='replace').strip()
            if line:
                log('TX',line)
            if line.startswith('RESULT '):
                row = dict(part.split('=',1) for part in line.split()[1:])
                # Xtensa newlib ECANCELED. A completed burst can race '!'.
                if row['tx']=='1' and (row['rc']=='-140' or
                                       (row['rc']=='0' and row['frames']==str(expected_frames))):
                    return row
                break
    except Exception as exc:
        raise RuntimeError('TX stop unconfirmed, reset TX') from exc
    raise RuntimeError('TX stop unconfirmed, reset TX')


def finish(rx, ask, fixture, dump, restore=False, abort=None, expected_frames=3600):
    # Keep the first failure, especially an unconfirmed shutdown, even if
    # recovery or restoration also fails. All cleanup is interrupt-protected.
    def reset_limit():
        rx.reset_input_buffer()
        ask('TXACQ 8 1')

    actions=[]
    if abort:
        tx, log = abort
        actions.append(lambda: tx.write(b'!'))
    actions.append(lambda: shutdown(rx,ask,fixture))
    if abort:
        actions.append(lambda: confirm_stop(tx,log,expected_frames))
    if dump: actions.append(dump)
    if restore: actions.append(reset_limit)
    failure=None
    for action in actions:
        try:
            action()
        except Exception as error:
            if failure is None:
                failure=error
            else:
                print(f'Additional cleanup error: {error}',file=sys.stderr)
    if failure is not None:
        raise failure


def dump_trace(rx, ask, args):
    rx.reset_input_buffer()
    rows = int(ask('TRACE STOP').split('records=')[1])
    capacity=3840 if getattr(args,'cycle_uid',None) else 960
    if not 0 <= rows <= capacity:
        raise RuntimeError(f'RX recorded {rows} packets, capacity {capacity}. Check for other transmissions.')
    for offset in range(0,rows,4):
        ask(f'TRACE {offset}')
    # The RX timer checks a 500 ms timeout every 5 ms, even on a short dump.
    time.sleep(.510)
    ask('TRACE STATE')
    if args.startup: ask('TRACE INFO')
    if args.maintenance: ask('TRACE REPLIES')
    if getattr(args,'cycle_uid',None):
        for i in range(4): ask(f'TRACE CODES {i}')
    if getattr(args,'seek',False): ask('TRACE SEARCH')
    if getattr(args,'probe_order',None):
        order=ask('TRACE ORDER')
        expected=int(args.probe_order=='priority')
        if f'priority={expected}' not in order.split():
            raise RuntimeError(f'Unexpected candidate order: {order}')


def main():
    import serial
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tx',required=True)
    parser.add_argument('--rx',required=True)
    parser.add_argument('--log',required=True,type=pathlib.Path)
    parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
    parser.add_argument('--telemetry', action='store_true')
    parser.add_argument('--trace', action='store_true', help='requires the instrumented RX build')
    parser.add_argument('--stop-c',type=int,help='abort before enabling replies at this RX sensor reading')
    parser.add_argument('--fixture',action='store_true')
    parser.add_argument('--maintenance',action='store_true',
                        help='check the RX calibration deadline before a trace fixture')
    parser.add_argument('--phase-limit',type=int,choices=(8,80),
                        help='unlocked timing miss limit for a prepared comparison')
    parser.add_argument('--after-search',action='store_true',
                        help='on a freshly reset RX, let the 3.2 s search expire before TX starts')
    parser.add_argument('--seek',action='store_true',help='requires the separate --seek RX build')
    parser.add_argument('--probe-order',choices=('normal','priority'))
    parser.add_argument('--prime',action='store_true',help='also cache missing RX reply tuning codes')
    parser.add_argument('--rx-gain',type=int,choices=range(64),metavar='0..63',
                        help='TX telemetry receive index, requires profile build')
    parser.add_argument('--startup', choices=('normal','early','band'), help='record first update, requires current profile and trace builds')
    parser.add_argument('--cycle-uid',help='dedicated 15.36 s public UID endurance fixture, both builds required')
    parser.add_argument('--shift-probes',action='store_true',
                        help='move cycle status queries 32 ms earlier after a TX reset')
    args = parser.parse_args()
    if args.shift_probes and not args.cycle_uid:
        parser.error('--shift-probes requires --cycle-uid')
    if args.cycle_uid is not None:
        if (not re.fullmatch('[0-9a-f]{8}',args.cycle_uid) or args.cycle_uid=='00000000'
                or not args.seek or args.after_search or args.phase_limit or args.rx_gain!=32
                or args.stop_c!=60):
            parser.error('--cycle-uid needs 8 lowercase nonzero hex digits, --seek --rx-gain 32 --stop-c 60 and default timing')
    if args.phase_limit and not args.maintenance:
        parser.error('--phase-limit requires --maintenance')
    if args.after_search and not args.seek:
        parser.error('--after-search requires --seek')
    if args.seek and (not args.prime or args.probe_order or args.startup not in (None,'normal')):
        parser.error('--seek requires --prime with normal TX and default probe order')
    if args.probe_order and not args.prime:
        parser.error('--probe-order requires --prime')
    if args.prime and not args.maintenance:
        parser.error('--prime requires --maintenance')
    if args.maintenance:
        if args.stop_c is None:
            parser.error('--maintenance requires --stop-c')
        args.startup = args.startup or 'normal'
    if args.startup and not (args.fixture and args.trace):
        parser.error('--startup requires --fixture and --trace')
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
            return validate(cmd,reply,bool(args.cycle_uid))
        time.sleep(1)
        tx.reset_input_buffer()
        rx.reset_input_buffer()
        tx.write(b'STATUS\n')
        if not tx.readline().startswith(b'STATUS rf_build=1'):
            raise RuntimeError('Expected idle transmitter')
        if args.rx_gain is not None:
            tx.write(f'RXGAIN {args.rx_gain:02d}\n'.encode())
            if tx.readline().strip()!=b'OK': raise RuntimeError('Profile firmware required')
        tx.write(b'BUILD\n')
        build = tx.readline().decode().strip()
        log('TX',build)
        if args.rx_gain is not None and f'rxgain={args.rx_gain}' not in build.split():
            raise RuntimeError('Gain verification failed')
        ask('TXOFF')
        heat = ask('TXHEAT?')
        if args.stop_c is not None and int(heat.split('temp=')[1].split()[0]) >= args.stop_c:
            raise RuntimeError(f'RX thermal stop at {args.stop_c} C. Allow cooling. {heat}')
        if not args.maintenance: ask('TXRATE 27')
        if args.trace:
            suffix=' cycle=3840 input=1' if args.cycle_uid else ''
            if not re.fullmatch(r'BUILD elf=[0-9a-f]{64} rxgain=\d+ pattern=late'+suffix,build):
                raise RuntimeError('Trace requires the profile TX build with late transitions')
            receiver_build = ask('TRACE BUILD')
            if args.cycle_uid:
                manifest = args.log.with_suffix('.sha256')
                hashes = {pathlib.Path(name).name:digest for digest,name in
                          (line.split() for line in manifest.read_text().splitlines())}
                if ('elf='+hashes['s3link.elf'] not in build.split() or
                        'elf='+hashes['esp_sdr.elf'] not in receiver_build.split()):
                    raise RuntimeError(f'Firmware differs from {manifest}. Verify both boards.')
            ask('TXOUT?')
            ask('TXSER?')
            if args.cycle_uid and f'uid={args.cycle_uid}' not in ask('TRACE FIXTURE').split():
                raise RuntimeError('RX UID mismatch. Flash the matching endurance image.')
            if args.startup:
                ask('TRACE INFO')
            if args.maintenance:
                prepared = time.monotonic()
                if args.seek:
                    prep=ask('TRACE SEEK')
                    if args.cycle_uid and ('age=-1' not in prep.split() or 'primed=0' in prep.split()):
                        raise RuntimeError('Reset RX before each endurance run')
                    if args.after_search and ('age=-1' not in prep.split() or
                            int(prep.split('at=')[1].split()[0])>=6_000_000):
                        raise RuntimeError('Reset RX immediately before the fallback check')
                elif args.probe_order=='priority':
                    ask('TRACE PRIORITY')
                else:
                    ask('TRACE PRIME' if args.prime else 'TRACE PREP')
        active_cycle=False
        def interrupted(signum, frame):
            raise InterruptedError(f'Interrupted by signal {signum}')
        stop_signals = [signal.SIGTERM]
        if hasattr(signal,'SIGHUP'):
            stop_signals.append(signal.SIGHUP)
        old = {sig:signal.signal(sig,interrupted) for sig in stop_signals}
        try:
            # Select even the default explicitly. An interrupted previous
            # process may have left its volatile limit on the powered RX.
            if args.maintenance:
                ask(f'TXACQ {args.phase_limit or 8} 1')
                ask('TXACQ?')
            if args.trace:
                ask('TRACE START')
                ask('TRACE STATE')
            ask('TXN?')
            if args.telemetry:
                ask('TXLONG 1')
                if args.fixture: ask('TXDEMO 1')
                ask('TXON')
            mode = 'FIXTURE' if args.fixture else 'TLM' if args.telemetry else 'TEST'
            if args.startup:
                log('HOST startup',args.startup)
                if args.startup == 'early': mode = 'ACQUIRE'
                if args.startup == 'band': mode = 'BAND'
            # The 6 s (endurance 18 s) lookahead reserves 1 s for the host.
            # Setup, scheduled TX and RX timeout fit in the remaining window.
            if args.maintenance and time.monotonic()-prepared >= 1:
                raise RuntimeError('RX preparation expired')
            if args.after_search:
                # A freshly reset RX is well inside the 300 s calibration
                # interval. Keep the 1 s host budget around the 3.2 s wait.
                waiting=time.monotonic()
                time.sleep(3.2)
                log('HOST wait_us',int((time.monotonic()-waiting)*1e6))
                if time.monotonic()-prepared>=4.2:
                    raise RuntimeError('Fallback preflight expired')
            if args.cycle_uid:
                if args.shift_probes:
                    log('HOST probe_shift_us=-32000')
                mode='CYCLE'
                active_cycle=True
            uid=args.cycle_uid or '12345679'
            tx.write(f'SHIELDED {mode} 4 {uid}\n'.encode())
            start = time.monotonic()
            # Measured ~330 ms setup. Profile CH1 is high from 1.92 to 3.20 s.
            late = args.fixture and 'pattern=late' in build.split()
            times=(1.93,2.89,3.85) if late else (0.97,2.25,3.53)
            repeats=4 if args.cycle_uid else 1
            for i,t in enumerate(base+3.84*k for k in range(repeats) for base in times):
                # Probe input can interrupt a telemetry reply on the RX.
                # Move all three queries by half the 16 x 4 ms reply period.
                if args.shift_probes:
                    t -= .032
                    log('HOST probe_us='+str(round(t*1e6)))
                time.sleep(max(0,t+start-time.monotonic()))
                if args.shift_probes:
                    log('HOST actual_us='+str(round((time.monotonic()-start)*1e6)))
                if args.trace: ask('TRACE STATE')
                ask('TXSERCH?')
                if args.cycle_uid and i%3==2:
                    rx.write(b'TXHEAT?\n')
                    heat=rx.readline().decode().strip()
                    log('RX ACTIVE',heat)
                    if 'on=1' not in heat.split() or int(heat.split('temp=')[1].split()[0])>=args.stop_c:
                        raise RuntimeError(f'RX heat stop or unexpected reply state: {heat}')
            # Four times the original 6 s slot, setup and serial dump budget.
            while time.monotonic()-start < 6*repeats:
                line=tx.readline().decode(errors='replace').strip()
                if line: log('TX',line)
                if line.startswith('RESULT'):
                    active_cycle=False
                    break
            if active_cycle: raise RuntimeError('No endurance result. Reset TX.')
            ask('TXN?')
            ask('TXW?')
            ask('TXACQ?')
        finally:
            # A terminal interrupt during the row dump must not truncate it.
            old[signal.SIGINT] = signal.getsignal(signal.SIGINT)
            for sig in old:
                signal.signal(sig,signal.SIG_IGN)
            try:
                finish(rx,ask,args.fixture,(lambda: dump_trace(rx,ask,args)) if args.trace else None,
                       restore=args.maintenance,abort=(tx,log) if active_cycle else None)
            finally:
                for sig, handler in old.items():
                    signal.signal(sig,handler)
    if args.cycle_uid:
        # Sampling channel snapshots missed a bad RC packet at slot 2908.
        # Always replay every decoded packet before declaring success.
        from endurance_report import audit
        audit(args.log)
    check(args.log, 'fixture' if args.fixture else 'stats' if args.telemetry else 'v4')

if __name__ == '__main__':
    main()
