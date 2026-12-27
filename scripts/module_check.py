"""One module-check boot, or offline verification of a saved boot."""
import argparse
from contextlib import ExitStack
from hashlib import sha256
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

from analyze import CYCLE, expected_input, packet_crc, require
from bench4 import shutdown, validate
from rc_loss import fields


def verify(lines):
    def rows(prefix):
        return [fields(l) for l in lines if l.startswith(prefix+' ')]
    def one(prefix):
        row, = rows(prefix)
        return row

    image=one('TX MODULE')
    rf=int(image['rf'])
    require(rf in (0,1) and image['check']=='1' and image['return']=='0','wrong module')
    require(image['elf']==one('HOST')['tx'] and lines.count('TX DONE')==1,'identity or end')
    require(not any(re.search(r'panic|watchdog|rst:|ESP-ROM|\bLOCKED\b',s,re.I) for s in lines),'fault')
    stops=rows('TX STOP')
    require(len(stops)==len(rows('TX STREAM'))==len(rows('TX FIXTURE'))==2-rf,'session count')
    for start,stop in zip(rows('TX STREAM'),stops):
        require(int(start['start_us'])>=16000 and stop['rc']=='-61' and stop['misses']=='0',
                'startup or stale cutoff')
        # One 4 ms slot of quantization after the 16 ms input deadline.
        require(16000<int(stop['age_us'])<=20000 and int(stop['max_us'])<=16000,'input age')
        n=int(stop['frames'])+int(stop['windows'])
        require(n//16==int(stop['windows']) and n//3840==int(stop['periods']) and
                int(stop['high'])+int(stop['low'])+(n+319)//320==int(stop['frames']),'slot accounting')
    first=stops[0]
    sessions=rows('TX SESSION')
    require(len(sessions)==len(stops) and all(s['restarted']=='0' for s in sessions)
            and int(sessions[0]['min_yield_us'])>0,'watchdog yield or replaced stream')
    require(int(first['low']) and int(first['high']) and
            int(rows('TX FIXTURE')[0]['sent'])==(3072 if rf else 6400),'incomplete stimulus')
    if not rf:
        require(first['periods']=='2' and int(stops[1]['frames'])>0 and
                256<int(rows('TX FIXTURE')[1]['sent'])<768 and int(stops[1]['frames'])<=320,
                'wrap or corrupt stream')
        return stops
    require(one('RX TRACE BUILD')['elf']==one('HOST')['rx'] and
            lines.count('RX TXOFF TXOK off')==2 and rows('RX TXHEAT?')[-1]['on']=='0' and
            all(f'RX {cmd} TXERR outputs disabled' in lines for cmd in ('TXOUT?','TXSER?')),
            'receiver build or shutdown')
    require(min(map(int,one('TX TURN').values()))>0 and int(sessions[0]['temp10'])<600,'timing or heat')
    mapping=[]
    for line in lines:
        if line.startswith('TX MAP '):
            _,_,pos,bits=line.split()
            require(int(pos)==len(mapping) and re.fullmatch('[a-f0-9]{64}',bits),'bad map')
            mapping.extend((int(bits[i:i+4],16),int(bits[i+4:i+8],16)) for i in range(0,64,8))
    end=int(first['frames'])+int(first['windows'])
    require(2908<=end<=3840 and len(mapping)==240,'missing incident slot or overflow')
    words={}
    digest=2166136261
    for n in range(1,end+1):
        if not n%16: continue
        axis,ack=mapping[(n-1)//16]
        shift=(n-1)%16
        data=bytearray(expected_input(n,0x12345679,(ack>>shift)&1))
        if n%320!=1:
            data[1:3]=b'\xff\x03' if (axis>>shift)&1 else b'\0\0'
            crc=packet_crc(data,n,False,0x12345679)
            data[0]=(crc>>8)<<2
            data[7]=crc&255
        words[n]=bytes(data)
        for b in data:
            digest=((digest^b)*16777619)&0xffffffff
    require(f'TX DIGEST {digest:08x}' in lines and first['slot2908']==words[2908].hex(),
            'TX packet inputs')
    seen=[]
    for line in lines:
        if re.match(r'^RX TRACE \d+ ',line):
            require(line.startswith(f'RX TRACE {len(seen)} TXS '),'trace order')
            for record in line.split()[4:]:
                raw=bytes.fromhex(record)
                n=CYCLE[raw[8],raw[9]]
                require(len(raw)==20 and (not seen or n>seen[-1]) and raw[10:18]==words.get(n),
                        f'RX mismatch at {n}')
                seen.append(n)
    state=rows('RX TRACE STATE')[-1]
    require(len(seen)==int(one('RX TRACE STOP')['records']) and
            sum(n%320!=1 for n in seen)==int(state['updates']) and
            state['lost']==state['trips']=='1' and 501<=int(state['cutoff_ms'])<=510 and
            one('RX TRACE REPLIES')['blocked']=='0','receiver counts or cutoff')
    tlm=one('TX TLM')
    require(0<int(tlm['valid'])<=int(tlm['captures'])==int(first['windows']),'telemetry')
    require(2908 in seen,'missing receiver witness at slot 2908')
    rc=int(state['updates'])
    scheduled=len(words)-(end+319)//320
    valid,windows=int(tlm['valid']),int(tlm['captures'])
    return dict(integrity='pass',matched=len(seen),sent=len(words),incident_slot=True,
                rc=rc,scheduled=scheduled,cutoff=state['cutoff_ms'],replies=valid,windows=windows,
                target=(1000*rc>=999*scheduled and 1000*valid>=999*windows))


def confirm_abort(tx,log):
    # One 1 s serial timeout covers the 64 ms polling window, the measured
    # ~330 ms setup and ~200 ms map dump at 115200 baud. Fail closed if late.
    deadline=time.monotonic()+tx.timeout
    while time.monotonic()<deadline:
        line=tx.readline().decode(errors='replace').strip()
        if not line:
            break
        log('TX',line)
        if line in ('LOCKED','DONE'):
            return
    raise RuntimeError('TX stop unconfirmed, reset TX')


def run(args):
    import serial
    rf=bool(args.rx)
    require(rf==args.shielded_no_actuators and args.tx!=args.rx,'use isolated pair for RF only')
    variant='module-check-rf' if rf else 'module-check-dry'
    boot=sha256(Path(f'build-{variant}/s3link.elf').read_bytes()).hexdigest()
    rx_hash=sha256(Path('build-rx4-endurance/esp_sdr.elf').read_bytes()).hexdigest() if rf else '-'
    with ExitStack() as stack:
        out=stack.enter_context(args.log.open('x'))
        def log(*parts):
            print(*parts,file=out,flush=True)
        log('HOST',f'tx={boot}',f'rx={rx_hash}')
        tx=stack.enter_context(serial.Serial(args.tx,115200,timeout=1))
        # Match esptool's RTS reset. Verify the fresh banner before the trigger.
        tx.dtr=False
        tx.rts=True
        time.sleep(.1)
        tx.reset_input_buffer()
        tx.rts=False
        require(tx.read_until(b'MODULE rf=').endswith(b'MODULE rf='),'no module banner')
        banner='MODULE rf='+tx.readline().decode().strip()
        log('TX',banner)
        require(banner==f'MODULE rf={int(rf)} check=1 return=0 elf={boot}','wrong check image')
        if rf:
            subprocess.run([sys.executable,'-m','esptool','--chip','esp32s3','-p',args.rx,'run'],
                           check=True,stdout=subprocess.DEVNULL)
            time.sleep(2) # same cold boot window as run_soak.sh
            rx=stack.enter_context(serial.Serial(args.rx,115200,timeout=.6))
            def ask(cmd):
                rx.write((cmd+'\n').encode())
                reply=rx.readline().decode().strip()
                log('RX',cmd,reply)
                return validate(cmd,reply,True)
            rx.reset_input_buffer()
            shutdown(rx,ask,True)
            require(int(fields(ask('TXHEAT?'))['temp'])<60,'hot receiver')
            require(fields(ask('TRACE BUILD'))['elf']==rx_hash,'receiver mismatch')
            require(ask('TRACE FIXTURE')=='TXS uid=12345679 slots=3840 guard=1 bytes=76800','wrong guard')
            ask('TXOUT?')
            ask('TXSER?')
            prep=fields(ask('TRACE SEEK'))
            require(prep['age']=='-1' and int(prep['primed'])>0 and int(prep['at'])<6000000,'fresh reset')
            ask('TXACQ 8 1')
            ask('TRACE START')
            require(fields(ask('TRACE STATE'))['updates']=='0','RX not idle')
        def interrupt(signum,frame):
            raise InterruptedError(signum)
        old={s:signal.signal(s,interrupt) for s in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP)}
        done=triggered=locked=False
        try:
            if rf:
                ask('TXLONG 1')
                ask('TXDEMO 1')
                ask('TXON')
            triggered=True
            tx.write(b'SHIELDED MODULE CHECK\n' if rf else b'MODULE CHECK\n')
            # The input lasts 15.36 s RF or 32 + 1.28 s dry. Include a watchdog
            # period for setup, USB and fault reporting, as in the soak runner.
            end=time.monotonic()+(15.36 if rf else 33.28)+5
            while time.monotonic()<end:
                line=tx.readline().decode().strip()
                if not line: continue
                log('TX',line)
                if line=='DONE':
                    done=True
                    break
                locked=line=='LOCKED'
                require(not re.search('LOCKED|panic|watchdog|rst:|ESP-ROM',line,re.I),line)
            require(done,'missing module stop')
        finally:
            for sig in old: signal.signal(sig,signal.SIG_IGN)
            try:
                try:
                    if triggered and not done and not locked: tx.write(b'!')
                finally:
                    if rf: shutdown(rx,ask,True)
                if triggered and not done and not locked: confirm_abort(tx,log)
            finally:
                for sig,handler in old.items(): signal.signal(sig,handler)
        if rf:
            n=int(fields(ask('TRACE STOP'))['records'])
            require(0<n<=3840,'receiver trace size')
            ask('TRACE REPLIES')
            for i in range(0,n,4): ask(f'TRACE {i}')
            time.sleep(.510)
            ask('TRACE STATE')


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log',type=Path)
    parser.add_argument('--tx')
    parser.add_argument('--rx')
    parser.add_argument('--shielded-no-actuators',action='store_true')
    args=parser.parse_args()
    if args.tx: run(args)
    result=verify(args.log.read_text().splitlines())
    print(result)
    if isinstance(result,dict) and not result['target']:
        sys.exit(2)
