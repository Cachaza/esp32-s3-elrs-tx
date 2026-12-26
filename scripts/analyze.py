"""Read-only 4.x fixture analysis. Raw RX records are big-endian hex, see rx_trace.py."""
from argparse import ArgumentParser
from collections import defaultdict
from itertools import groupby
from math import ceil
from pathlib import Path
import re
import struct
from contextlib import redirect_stdout
from io import StringIO
from check_log import check

# Unique within a single 240-hop run even across the 8-bit nonce rollovers.
SLOTS = {(n % 256, n // 4 % 240): n for n in range(1,961) if n % 16}
assert len(SLOTS) == 900
SFD_US = 16 * 64 / .8125  # 14 preamble + 2 sync chirps, 812.5 kHz SF6
MASK = (1 << 32)-1


def require(test, message):
    if not test:
        raise ValueError(message)


def verify_payload(data, slot):
    sync = slot in (1,321,641)
    crc = 0x5679 ^ 0x400 ^ (0 if sync else slot & 255)
    for value in bytes([data[0] & 3])+data[1:7]:
        crc ^= value << 6
        for _ in range(8):
            crc = ((crc << 1) ^ (0x2e57 if crc & 8192 else 0)) & 16383
    require(crc == (data[0] >> 2)*256+data[7], f'CRC mismatch at {slot}')
    if sync:
        require(data[0]&3 == 2 and data[1:7]==bytes([slot//4,slot%256,27,8,86,121]),'sync fields')
        return
    # Distinct profile RC inputs, CH3 and CH5 low. ACK changes with the link.
    bits = int.from_bytes(data[1:6], 'little')
    switches = [3,11,19,27,35,43,51,0]
    index = (slot+((slot//8)&1))%8
    require(data[0]&3 == 0 and bits >> 10 == 256+(767<<20) and
            data[6]&0xbf == switches[index],f'RC fields at {slot}')
    require(bits&1023 == (1023 if 321 < slot < 641 else 0), f'CH1 at {slot}')


def analyze(path):
    text = path.read_text()
    def rows(prefix):
        return [dict(re.findall(r'(\w+)=(-?\d+)',l)) for l in text.splitlines() if l.startswith(prefix+' ')]
    def one(prefix):
        row, = rows(prefix)
        return {k:int(v) for k,v in row.items()}
    result = one('TX RESULT')
    require(result['rc']==0 and result['frames']==900 and result['misses']==0,'incomplete schedule')
    require('RX TXOFF TXOK off\nRX TXDEMO 0 TXOK demo=0\nRX TXHEAT?' in text and
            rows('RX TXHEAT?')[-1]['on']=='0','shutdown')
    before, after = rows('RX TXN?')
    delta = {k:int(after[k])-int(before[k]) for k in ('valid','tries','err','acks')}
    t = one('TX TLM')
    p = one('TX PROFILE')
    gain = one('TX BUILD')['rxgain']
    require(0<=t['valid']<=delta['tries']<=t['captures']==60, 'reply counts')
    ages, packets = [], []
    for line in text.splitlines():
        if line.startswith('TX AGE '):
            _,_,start,data = line.split()
            require(int(start)==len(ages)+1,'age offset')
            ages.extend(struct.unpack('>16H',bytes.fromhex(data)))
        if re.match(r'^RX TRACE \d+ ',line):
            _,_,offset,tag,*words = line.split()
            require(int(offset)==len(packets) and tag=='TXS','trace offset')
            packets.extend(struct.unpack('>IIBB8s',bytes.fromhex(w)) for w in words)
    require(len(packets)==one('RX TRACE STOP')['records']==delta['valid'],'trace count')
    require(len(ages)==960 and all(bool(v)==bool((i+1)%16) for i,v in enumerate(ages)), 'age slots')
    slots, jitter, latency, decode = [], [], [], []
    for stamp,done,nonce,hop,data in packets:
        n = SLOTS[nonce,hop]
        verify_payload(data,n)
        if slots:
            require(n>slots[-1], 'nonmonotonic trace')
            jitter.append(abs(((stamp-prev)&MASK)-(n-slots[-1])*4000))
        prev = stamp
        slots.append(n)
        if data[0]&3 == 0:
            interval = (done-stamp)&MASK
            decode.append(interval)
            latency.append(ages[n-1]+SFD_US+interval)
    got = set(slots)
    opportunities = sorted(n for n in SLOTS.values() if slots and n>=slots[0])
    longest = max((len(list(group)) for missing,group in groupby(n not in got for n in opportunities)
                   if missing),default=0)
    try:
        with redirect_stdout(StringIO()):
            check(path,'fixture')
        verdict = 'pass'
    except ValueError as exc:
        verdict = str(exc).split(': ',1)[-1]
    return dict(gain=gain,first=(slots[0]-1)*4 if slots else None,rx=len(slots),
                post=len(opportunities),gap=longest,reply=t['valid'],tries=delta['tries'],
                errors=delta['err'],stats=t['stats'],battery=t['crsf'],acks=delta['acks'],
                cpu0=100*(1-p['idle0']/p['us']),cpu1=100*(1-p['idle1']/p['us']),
                heap=p['heap'],low=p['minheap'],stack=p['stack'],txC=p['temp10']/10,
                rxC=int(rows('RX TXHEAT?')[-1]['temp']),lead=one('TX CYCLES')['min_lead']/240,
                fill=result['worst_cycles']/240,filter=t['filter_cycles']/240,
                check=verdict,jitter=jitter,latency=latency,decode=decode)


def report(paths):
    groups = defaultdict(list)
    for path in paths:
        r = analyze(path)
        print(path.name,*(f'{k}={v:.2f}' if isinstance(v,float) else f'{k}={v}'
                          for k,v in r.items() if not isinstance(v,list)))
        groups[r['gain']].append(r)
    for gain,runs in sorted(groups.items()):
        print('gain',gain,'runs',len(runs),'fixture_pass',sum(r['check']=='pass' for r in runs))
        for key in ('rx','post','tries','reply','errors','stats','battery','acks'):
            print(key,sum(r[key] for r in runs),end=' ')
        print()
        for key in ('first','gap','cpu0','cpu1','heap','low','stack','txC','rxC','lead','fill','filter','jitter','latency','decode'):
            values = [r[key] for r in runs if r[key] is not None]
            if values and isinstance(values[0],list):
                values = [v for a in values for v in a]
            if values:
                values.sort()
                print(key,len(values),'min/median/p95/max',
                      *(round(values[ceil(len(values)*q)-1],2) for q in (1/len(values),.5,.95,1)))


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('logs',nargs='+',type=Path)
    report(parser.parse_args().logs)
