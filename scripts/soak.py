"""One isolated 4.x soak. Both dedicated images and a fresh RX are required."""
import argparse
from pathlib import Path
import re
import signal
import time

from bench4 import finish, validate
from analyze import require
from soak_report import audit, fields


def run(args):
    import serial
    root = args.log.with_suffix('.sha256')
    hashes = {Path(file).name:digest for digest,file in
              (line.split() for line in root.read_text().splitlines())}
    slots = 3840*args.cycles
    with args.log.open('x') as out, serial.Serial(args.rx,115200,timeout=.6) as rx, \
            serial.Serial(args.tx,115200,timeout=.2) as tx:
        def log(*parts):
            print(*parts,file=out,flush=True)

        def ask(cmd):
            rx.write((cmd+'\n').encode())
            line=rx.readline().decode().strip()
            # Only the previous dump page can be retransmitted. Never
            # retry commands which change RF state.
            if not line and cmd.startswith('TRACE PAGE '):
                log('HOST retry',cmd,'empty')
                rx.reset_input_buffer()
                rx.write((cmd+'\n').encode())
                line=rx.readline().decode().strip()
            log('RX',cmd,line)
            if cmd.startswith(('TRACE MON','TRACE PAGE','TRACE EVENT','TRACE IQ','TRACE FIXTURE',
                               'TRACE SEEK','TRACE REPLIES','TRACE CODES')):
                require(line.startswith('TXS '),f'{cmd}: {line}')
                return line
            if cmd.startswith('TRACE RECOVER '):
                require(line==f'TXOK recover={args.recovery}', 'recovery mode unavailable')
                return line
            if cmd=='TRACE RECOVER?':
                require(line.startswith('TXS recover='), 'missing recovery summary')
                return line
            if cmd=='TRACE PROBE':
                require(line=='TXOK probe','probe unavailable')
                return line
            return validate(cmd,line,True)

        def dump():
            rx.reset_input_buffer()
            count = int(fields(ask('TRACE STOP'))['records'])
            require(0<=count<=61440,'RX trace overflow')
            event = fields(ask('TRACE EVENT'))
            if args.recovery is not None:
                ask('TRACE RECOVER?')
            if int(event['event']):
                index=int(event['index'])
                for i in range(max(0,index-4),min(count,index+5),4):
                    ask(f'TRACE {i}')
                n=int(event['iq'])
                require(0<=n<=8192,'IQ capture capacity exceeded')
                for i in range(0,n,24):
                    f=fields(ask(f'TRACE IQ {i}'))
                    require(int(f['iq'])==i and len(f['data'])==8*min(24,n-i),'truncated IQ')
            ask('TRACE INFO')
            ask('TRACE SEARCH')
            summary=fields(ask('TRACE REPLIES'))
            require(0<=int(summary['n'])<=3840,'reply overflow')
            for i in range((int(summary['n'])+59)//60):
                ask(f'TRACE CODES {i}')
            for i in range(slots//256):
                ask(f'TRACE PAGE {i}')
            time.sleep(.510)
            ask('TRACE STATE')

        time.sleep(1)
        tx.reset_input_buffer()
        rx.reset_input_buffer()
        log('HOST',f'cycles={args.cycles} uid={args.uid} test={args.test}')
        for cmd,expected in [('STATUS','STATUS rf_build=1 '),('RXGAIN 32','OK'),
                             ('BUILD',f"BUILD elf={hashes['s3link.elf']} rxgain=32 pattern=late soak=61440 grid=1")]:
            tx.write((cmd+'\n').encode())
            reply=tx.readline().decode().strip()
            log('TX',reply)
            require(reply.startswith(expected) if cmd=='STATUS' else reply==expected,f'{cmd}: {reply}')
        ask('TXOFF')
        ask('TXDEMO 0')
        require(int(fields(ask('TXHEAT?'))['temp'])<60,'hot RX')
        require(fields(ask('TRACE BUILD'))['elf']==hashes['esp_sdr.elf'],'RX ELF mismatch')
        ask('TXOUT?')
        ask('TXSER?')
        require(ask('TRACE FIXTURE')==f'TXS uid={args.uid} slots=61440 guard=2 bytes=1228800',
                'wrong RX fixture')
        prepared=time.monotonic()
        prep=fields(ask('TRACE SEEK'))
        require(prep['age']=='-1' and 0<int(prep['primed'])<=60 and int(prep['at'])<6_000_000,
                'Reset receiver immediately before test')
        active=tracing=False

        def interrupted(signum,frame):
            raise InterruptedError(f'interrupted by {signum}')
        old={s:signal.signal(s,interrupted) for s in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP)}
        try:
            ask('TXACQ 8 1')
            ask('TXACQ?')
            if args.recovery is not None:
                end = 1920 if args.test=='silence' else slots
                ask(f'TRACE RECOVER {args.recovery} {end}')
            ask('TRACE START')
            tracing=True
            if args.test=='probe': ask('TRACE PROBE')
            state=fields(ask('TRACE STATE'))
            require(state['lost']=='1' and state['updates']=='0','RX not idle')
            ask('TXN?')
            ask('TXLONG 1')
            ask('TXDEMO 1')
            ask('TXON')
            require(time.monotonic()-prepared<1,'RX preparation expired')
            active=True
            tx.write(f'SHIELDED SOAK {args.cycles:02d} 4 {args.uid}\n'.encode())
            start=time.monotonic()
            updates=0
            # The shifted phase avoided most USB/reply collisions. Read
            # the TX between deadlines so a reset or early exit stops RX.
            samples=0
            snapshot=False
            while time.monotonic()-start<slots*.004+6:
                elapsed=time.monotonic()-start
                due=1.898+3.84*samples
                if samples<args.cycles*4 and elapsed>=due:
                    current=fields(ask('TRACE MON'))
                    require(int(current['temp'])<60 and current['on']=='1' and current['blocked']=='0'
                            and current['lost']=='0' and current['trips']=='0'
                            and int(current['updates'])>updates, f'RX stop: {current}')
                    updates=int(current['updates'])
                    log('HOST',f'probe_us={round(elapsed*1e6)}')
                    if args.test!='silence': tx.write(b'+')
                    samples+=1
                    continue
                tx.timeout=max(.001,min(.1,due-elapsed)) if samples<args.cycles*4 else .1
                line=tx.readline().decode(errors='replace').strip()
                if line: log('TX',line)
                # The long serial proof dump can exceed the receiver's
                # one-second lock timeout. Sample at the first RF-off line.
                if line.startswith('FIXTURE sent='):
                    ask('TXN?')
                    ask('TXACQ?')
                    snapshot=True
                if line.startswith('RESULT '):
                    active=False
                    break
                require(not re.search('watchdog|panic|Guru Meditation|rst:|ESP-ROM',line,re.I),line)
            require(not active,'TX timed out')
            require(snapshot,'missing RF-off status')
        finally:
            for sig in old: signal.signal(sig,signal.SIG_IGN)
            try:
                finish(rx,ask,True,dump if tracing else None,restore=True,
                       abort=(tx,log) if active else None, expected_frames=args.cycles*3600)
            finally:
                for sig,handler in old.items(): signal.signal(sig,handler)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tx',required=True)
    parser.add_argument('--rx',required=True)
    parser.add_argument('--log',required=True,type=Path)
    parser.add_argument('--uid',required=True)
    parser.add_argument('--cycles',type=int,required=True,choices=range(1,17))
    parser.add_argument('--recovery',type=int,choices=(0,1),
                        help='explicitly disable or enable the post-reply capture experiment')
    parser.add_argument('--test',choices=('normal','silence','probe'),default='normal')
    parser.add_argument('--shielded-no-actuators',action='store_true',required=True)
    args=parser.parse_args()
    if not re.fullmatch('[0-9a-f]{8}',args.uid) or not int(args.uid,16):
        parser.error('expected a nonzero 8-digit lowercase public UID')
    run(args)
    result = audit(args.log)
    print(result)
    if result.get('target') is False:
        raise SystemExit(2)  # trace is intact, but at least one direction missed 99.9%
