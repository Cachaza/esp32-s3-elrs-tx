"""Offline analysis of the wrong CRC-valid update at slot 2908. See docs/incident.md.

Needs NumPy, a C compiler and the pinned receiver source. Never opens a device.
"""
from argparse import ArgumentParser
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

import numpy as np

from analyze import CYCLE, MASK, expected_input, packet_crc, relative_us, require
from rc_loss import captures, fields
from soak_iq import encode, extract
from soak_report import bitmap, transmitted

ROOT = Path(__file__).resolve().parents[1]
EVIDENCE = ROOT/'docs/evidence'
REJECTED = EVIDENCE/'endurance/rejected/12345679-shift.log'
DECODER = ROOT/'upstream/esp32-s3-elrs-receiver/firmware/main/elrs'
UID, SLOT = 0x12345679, 2908
WRONG = bytes.fromhex('dce80d0de2bbe2cf')
SENT = expected_input(SLOT, UID, 1)


def crc_ok(word, slot=SLOT, uid=UID):
    kind = word[0] & 3
    # Locked receivers check all 14 bits of a sync too (clean_sync14=1).
    return kind in (0,2) and packet_crc(word,slot,kind==2,uid)==(word[0]>>2)*256+word[7]


def tone_shift(word, reference):
    """Best common shift and how many of ten tones are within two bins of it.

    The eleventh data symbol is left out: only four of its six bits are message bits.
    """
    delta = (encode(word)-encode(reference))[:10]
    def score(shift):
        return int((abs((delta-shift+32)%64-32)<=2).sum())
    best = max(range(-32,32), key=lambda s: (score(s),-abs(s)))
    return best, score(best)


def records(path):
    """slot: (stamp, stamp-to-decode latency, path tag or empty, payload)."""
    out = {}
    for line in path.read_text().splitlines():
        if re.match(r'^RX TRACE \d+ TXS',line):
            for word in line.split()[4:]:
                raw = bytes.fromhex(word)
                stamp, done = struct.unpack('>II',raw[:8])
                out[CYCLE[raw[8],raw[9]]] = stamp, (done-stamp)&MASK, tuple(raw[18:20]), raw[10:18]
    return out


def tagged_logs():
    base = EVIDENCE/'endurance'
    return sorted(base.glob('guard/[0-9]/*.log'))+sorted(base.glob('matrix/*.log'))


def isolated(runs):
    """(path, latency) of packets whose two neighbors each side were quick short captures.

    Slots next to a reply have another schedule, so a neighbor there is ignored.
    """
    for run in runs:
        for slot,row in run.items():
            near = [k for k in (slot-2,slot-1,slot+1,slot+2) if k%16 not in (0,1,15)]
            if slot>60 and 2<=slot%16<=14 and all(k in run and 2000<run[k][1]<2350 for k in near):
                yield row[2], row[1]


def rc_losses():
    """Missing RC slots per run, an upper bound on failed decodes."""
    out = {}
    # The hex names leave out the deliberately cancelled runs.
    first = [p for p in sorted((EVIDENCE/'endurance').glob('*.log'))
             if re.fullmatch('[0-9a-f]{8}(-reset)?',p.stem)]
    for path in [*first,REJECTED,*tagged_logs()]:
        run = records(path)
        out[path.relative_to(EVIDENCE)] = sum(s%320!=1 and s not in run for s in CYCLE.values())
    for path in sorted(EVIDENCE.glob('soak/*.log'))+sorted(EVIDENCE.glob('rc/*.log')):
        pages = [fields(l) for l in path.read_text().splitlines() if l.startswith('RX TRACE PAGE ')]
        if not pages or 'test=silence' in path.read_text():
            continue
        got = {256*int(p['page'])+i+1 for p in pages for i in range(256) if bitmap(p['mask'])>>i&1}
        out[path.relative_to(EVIDENCE)] = sum(
            s%16!=0 and s%320!=1 and s not in got for s in range(1,256*len(pages)+1))
    return out


def build(output=ROOT/'.local/incident_fine'):
    require((DECODER/'elrs_fine.h').exists(),'pinned receiver source missing, run scripts/setup.sh')
    output.parent.mkdir(exist_ok=True)
    subprocess.run(['cc','-std=gnu11','-O2','-Wall','-Wextra','-Wno-unused-function',
                    '-Wno-unknown-pragmas','-I',str(DECODER),str(ROOT/'tests/incident_fine.c'),
                    '-lm','-o',str(output)],check=True)
    return output


def replay(binary, recordings):
    """All (path, candidate, signal gate, word) in the receiver's search order."""
    data = bytearray()
    for samples,tfix,cfo,dt in recordings:
        data += struct.pack('=4i',len(samples)//2,tfix,cfo,dt)+samples.astype('=i2').tobytes()
    result = subprocess.run([binary],input=bytes(data),stdout=subprocess.PIPE,check=True)
    out = []
    for line in result.stdout.decode().splitlines():
        rows = [r.split(':') for r in line.split()]
        out.append([(int(p),int(c),g=='1',bytes.fromhex(w)) for p,c,g,w in rows])
    require(len(out)==len(recordings),'decoder output')
    return out


def accepted(rows, slot=SLOT, uid=UID):
    return next(((p,c,w) for p,c,gate,w in rows if gate and crc_ok(w,slot,uid)),None)


def interleave(q):
    return np.stack([q.real,q.imag],axis=1).ravel()


def archived():
    """(name, slot, uid, transmitted word, live verdict, recording) with tracker metadata."""
    for name in ('grid-probe','final-probe','mirror-probe'):
        path = EVIDENCE/f'soak/{name}.log'
        lines = path.read_text().splitlines()
        q,slot,uid = extract(path)
        event, = [fields(l) for l in lines if l.startswith('RX TRACE EVENT ')]
        meta = [int(event[k]) for k in ('tfix','cfo_milli','dt_milli')]
        yield name,slot,uid,transmitted(lines)[slot],True,(interleave(q),*meta)
    for name in ('miss-adapt','miss-whole'):
        lines = (EVIDENCE/f'rc/{name}.log').read_text().splitlines()
        sent = transmitted(lines)
        drops = {int(f['slot']):f for f in map(fields,(l for l in lines if l.startswith('RX TRACE DROP ')))}
        for meta,raw in captures(lines):
            slot = meta['slot']
            # The fine decoder needs 40 learned packets. Slot 17 used the older one.
            if slot>60:
                yield name,slot,UID,sent[slot],False,(
                    np.frombuffer(raw,'>i2'),int(drops[slot]['tfix']),meta['cfo'],meta['dt'])


KINDS = ('noise','burst','tone')


def disturbed(kind, count, seed):
    """Real slot 2908 samples, cut to a short capture, plus synthetic interference.

    A short capture starts 45 us (73 samples) later than a whole one and keeps
    1,653 samples. Strengths are sweeps chosen to cause failures, not measured RF.
    """
    path = EVIDENCE/'soak/grid-probe.log'
    q,slot,uid = extract(path)
    event, = [fields(l) for l in path.read_text().splitlines() if l.startswith('RX TRACE EVENT ')]
    require((slot,uid)==(SLOT,UID),'source recording')
    base = q[73:73+1653]
    n, rms = len(base), np.sqrt((abs(base)**2).mean())
    meta = int(event['tfix'])-73,int(event['cfo_milli']),int(event['dt_milli'])
    rng = np.random.default_rng([SLOT,KINDS.index(kind),seed])
    def gauss(size):
        return (rng.normal(size=size)+1j*rng.normal(size=size))/2**.5
    for _ in range(count):
        z = base.copy()
        if kind=='noise':
            z += rms*rng.uniform(1,5)*gauss(n)
        elif kind=='burst':
            length = rng.integers(100,1000)
            start = rng.integers(-length//2,n-length//2)
            lo,hi = max(start,0),min(start+length,n)
            z[lo:hi] += rms*rng.uniform(1,8)*gauss(hi-lo)
        else:
            phase = rng.uniform(-.5,.5)*np.arange(n)+rng.random()
            z += rms*rng.uniform(.8,4)*np.exp(2j*np.pi*phase)
        yield np.rint(interleave(z)).clip(-32768,32767),*meta


def simulate(binary, kind, count, seed=0):
    total, wrong = Counter(), []
    for rows in replay(binary,list(disturbed(kind,count,seed))):
        hit = accepted(rows)
        if hit and hit[2]==SENT:
            total['correct'] += 1
            total['correct_by_swap'] += hit[0]==3 and hit[1]>0
            continue
        total['failed'] += 1
        total['words'] += len({w for _,_,gate,w in rows if gate})
        if hit:
            wrong.append(hit)
    total['wrong'] = len(wrong)
    return total, wrong


def unsafe(word):
    """RC word with arm high or nonzero throttle, as in the incident."""
    return word[0]&3==0 and bool(word[3]&0xf0 or word[4]&0x3f or word[6]&0x80)


def main(count):
    print('sent',SENT.hex(),'received',WRONG.hex())
    print('nonces that validate it',[n for n in range(256) if crc_ok(WRONG,n)])
    print('tone shift, matches out of 10',tone_shift(WRONG,SENT))
    run = records(REJECTED)
    print('latency us, slots 2904-2911',[run[n][1] for n in range(2904,2912)])
    rows = list(isolated(map(records,tagged_logs())))
    for path in sorted({p for (p,_),_ in rows}):
        us = [t for (p,_),t in rows if p==path]
        print('isolated short capture path',path,'n',len(us),'us',min(us),'to',max(us),
              '2700 us or more',sum(t>=2700 for t in us))
    losses = rc_losses()
    print('missing RC slots',sum(losses.values()),'in',len(losses),'runs,',
          sum(list(losses.values())[:13]),'in the 13 up to the incident')
    binary = build()
    for name,slot,uid,sent,live,recording in archived():
        rows, = replay(binary,[recording])
        hit = accepted(rows,slot,uid)
        print(name,slot,'live','accepted' if live else 'rejected','host',
              f'path {hit[0]} {hit[2].hex()}' if hit else 'rejected',
              'quick look tone shift',tone_shift(rows[0][3],sent))
    # Batches are seeded separately, so the result doesn't depend on the worker count.
    # Half the cores keeps the machine usable while this runs.
    sizes = [min(10000,count-n) for n in range(0,count,10000)]
    with ProcessPoolExecutor(max(1,(os.cpu_count() or 1)//2)) as pool:
        jobs = {kind:[pool.submit(simulate,binary,kind,size,seed) for seed,size in enumerate(sizes)]
                for kind in KINDS}
        results = {kind:[job.result() for job in jobs[kind]] for kind in KINDS}
    for kind in KINDS:
        total = sum((t for t,_ in results[kind]),Counter())
        wrong = [hit for _,hits in results[kind] for hit in hits]
        print(kind,dict(total),'if CRC were random',round(total['words']/16384,1),
              'by path',dict(sorted(Counter(p for p,_,_ in wrong).items())),
              'after swaps',sum(p==3 and c>0 for p,c,_ in wrong),
              'arm or throttle',sum(unsafe(w) for _,_,w in wrong))
        print('  examples',[f'{p}:{c}:{w.hex()}' for p,c,w in wrong if unsafe(w)][:4])


if __name__=='__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('--trials',type=int,default=50000,help='simulated captures per interference type')
    args = parser.parse_args()
    if args.trials<1:
        sys.exit('--trials must be positive')
    main(args.trials)
