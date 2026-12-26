"""Read-only 4.x fixture analysis. Raw RX records are big-endian hex, see rx_trace.py."""
from argparse import ArgumentParser
from collections import defaultdict
from itertools import groupby
from math import ceil
from pathlib import Path
import re
import struct
from statistics import median
from contextlib import redirect_stdout
from io import StringIO
from check_log import check, fixture_config

# Unique within a single 240-hop run even across the 8-bit nonce rollovers.
SLOTS = {(n % 256, n // 4 % 240): n for n in range(1,961) if n % 16}
assert len(SLOTS) == 900
# lcm(256 nonce values, 960 slots per hop sequence). Longer runs
# would need an extra epoch marker to disambiguate repeated pairs.
CYCLE = {(n % 256, n // 4 % 240): n for n in range(1,3841) if n % 16}
assert len(CYCLE) == 3600
SFD_US = 16 * 64 / .8125  # 14 preamble + 2 sync chirps, 812.5 kHz SF6
MASK = (1 << 32)-1


def require(test, message):
    if not test:
        raise ValueError(message)


def packet_crc(data, slot, sync, uid):
    crc = (uid & 0x3fff) ^ 0x400 ^ (0 if sync else slot & 255)
    for value in bytes([data[0] & 3])+data[1:7]:
        crc ^= value << 6
        for _ in range(8):
            crc = ((crc << 1) ^ (0x2e57 if crc & 8192 else 0)) & 16383
    return crc


def verify_payload(data, slot, late, sync_slots, uid=0x12345679):
    sync = slot in sync_slots
    require(packet_crc(data,slot,sync,uid) == (data[0] >> 2)*256+data[7], f'CRC mismatch at {slot}')
    if sync:
        require(data[0]&3 == 2 and data[1:7]==bytes([slot//4%240,slot%256,27,8,(uid>>8)&255,uid&255]),'sync fields')
        return
    # Distinct profile RC inputs, CH3 and CH5 low. ACK changes with the link.
    bits = int.from_bytes(data[1:6], 'little')
    switches = [3,11,19,27,35,43,51,0]
    index = (slot+((slot//8)&1))%8
    require(data[0]&3 == 0 and bits >> 10 == 256+(767<<20) and
            data[6]&0xbf == switches[index],f'RC fields at {slot}')
    high = 480 <= (slot-1)%960 < 800 if late else 321 < slot < 641
    require(bits&1023 == (1023 if high else 0), f'CH1 at {slot}')


def expected_input(slot, uid, ack):
    sync = slot%320 == 1
    if sync:
        data = bytearray([2,slot//4%240,slot%256,27,8,(uid>>8)&255,uid&255,0])
    else:
        high = 480 <= (slot-1)%960 < 800
        index = (slot+slot//8%2)%8
        aux = 8*index+3 if index<7 else 0
        data = bytearray([0,255 if high else 0,3 if high else 0,4,192,191,aux+64*ack,0])
    crc = packet_crc(data,slot,sync,uid)
    data[0] |= (crc>>8)<<2
    data[7] = crc&255
    return bytes(data)


def verify_inputs(text, uid):
    inputs = {}
    blocks = 0
    for line in text.splitlines():
        if not line.startswith('TX INPUT '):
            continue
        _,_,start,data = line.split()
        require(int(start)==16*blocks+1 and len(data)==8*12,'input offset or length')
        for ack,checksum in struct.iter_unpack('>HI',bytes.fromhex(data)):
            require(ack<32768 and not (blocks%20==0 and ack&1),'ACK outside RC slot')
            h = 2166136261
            for bit in range(15):
                n = blocks*16+1+bit
                inputs[n] = expected_input(n,uid,(ack>>bit)&1)
                for byte in inputs[n]:
                    h = ((h^byte)*16777619)&MASK
            require(h==checksum,f'TX input mismatch in block {blocks}')
            blocks += 1
    require(blocks==240,'incomplete TX input checksums')
    return inputs


def relative_us(t, origin):
    # All times in a burst are much less than half a 32-bit timer period apart.
    half = 1 << 31
    return ((t-origin+half)&MASK)-half


def overlaps(stamp, done, start, end):
    return relative_us(start,done)<0 and relative_us(end,stamp)>0


def first_update(packets, info, sync_slots, slot_map=SLOTS):
    # The first update is recorded after out_values(). Match it to a specific
    # tracked packet, even when the preceding acquisition sync was uncounted.
    index = info['first']
    if not index:
        require(not info['applied'] and not info['sync'], 'missing update index')
        return None, None
    require(1 <= index <= len(packets), 'update index outside trace')
    stamp, done, nonce, hop, data = packets[index-1]
    slot = slot_map.get((nonce,hop))
    require(slot and data[0]&3 == 0, 'first update is not mapped RC')
    elapsed = (info['applied']-stamp)&MASK
    require(((done-stamp)&MASK) <= elapsed < max(slot_map.values())*4000, 'first update time')
    # Infer a slot only for indexing, never add a missing packet to totals.
    sync_slot = slot-round(((stamp-info['sync'])&MASK)/4000)
    require(sync_slot in sync_slots and sync_slot<slot, 'first update sync')
    return sync_slot, (slot-1)*4+(SFD_US+elapsed)/1000


def hop_channels(uid):
    # Rebuild 4.x hops independently of the transmitter.
    seed=uid ^ 4
    for block in range(3):
        hops=list(range(80))
        hops[0],hops[40]=40,0
        for i in range(1,80):
            seed=(214013*seed+2531011) % (1<<31)
            j=1+(seed>>16)%79
            hops[i],hops[j]=hops[j],hops[i]
        yield from hops


def searchable_hops(uid):
    for index,ch in enumerate(hop_channels(uid)):
        if abs(1000*(ch-40)+400)<7450:
            yield index


def band_slots(uid=0x12345679):
    for hop in searchable_hops(uid):
        if hop%80:
            yield 4*hop+2


def legacy_manifest(manifest):
    # The first receiver build predates TRACE BUILD. Its manifest also
    # contains esp_sdr.elf, but the logs have only a TX hash prefix.
    return any(line.split()[-1]=='build-rx4/esp_sdr.elf'
               for line in manifest.read_text().splitlines() if line.strip())


def analyze(path, manifest=None, quarantine=False):
    text = path.read_text()
    def rows(prefix):
        return [dict(re.findall(r'(\w+)=(-?\d+)',l)) for l in text.splitlines() if l.startswith(prefix+' ')]
    def one(prefix):
        row, = rows(prefix)
        return {k:int(v) for k,v in row.items()}
    repeats, uid = fixture_config(text.splitlines())
    slot_map = CYCLE if repeats>1 else SLOTS
    total_slots = 960*repeats
    late = 'pattern=late' in text
    if manifest:
        hashes = {Path(file).name:digest for digest,file in
                  (line.split() for line in manifest.read_text().splitlines())}
        tx, = re.findall(r'^TX BUILD elf=(\w+) ',text,re.M)
        if not legacy_manifest(manifest):
            rx, = re.findall(r'^RX TRACE BUILD TXS elf=(\w+)$',text,re.M)
            require(late and tx==hashes['s3link.elf'] and rx==hashes['esp_sdr.elf'],'ELF mismatch')
        else:
            require(not late and tx==hashes['s3link.elf'][:9],'legacy TX ELF mismatch')
    result = one('TX RESULT')
    require(result['rc']==0 and result['frames']==900*repeats and result['misses']==0,'incomplete schedule')
    require('RX TXOFF TXOK off\nRX TXDEMO 0 TXOK demo=0\nRX TXHEAT?' in text and
            rows('RX TXHEAT?')[-1]['on']=='0','shutdown')
    before, after = rows('RX TXN?')
    delta = {k:int(after[k])-int(before[k]) for k in ('valid','tries','err','acks')}
    t = one('TX TLM')
    p = one('TX PROFILE')
    gain = one('TX BUILD')['rxgain']
    require(0<=t['valid']<=delta['tries']<=t['captures']==60*repeats, 'reply counts')
    guarded = ' guard=1 bytes=76800' in text
    inputs = verify_inputs(text,uid) if guarded else None
    tags = []
    ages, packets = [], []
    for line in text.splitlines():
        if line.startswith('TX AGE '):
            _,_,start,data = line.split()
            require(int(start)==len(ages)+1,'age offset')
            ages.extend(struct.unpack('>16H',bytes.fromhex(data)))
        if re.match(r'^RX TRACE \d+ ',line):
            _,_,offset,tag,*words = line.split()
            require(int(offset)==len(packets) and tag=='TXS','trace offset')
            for w in words:
                raw = bytes.fromhex(w)
                if guarded:
                    require(len(raw)==20 and raw[18]<=3 and raw[19]<16,'decode tag')
                    tags.append(tuple(raw[-2:]))
                    raw = raw[:-2]
                packets.append(struct.unpack('>IIBB8s',raw))
    require(len(packets)==one('RX TRACE STOP')['records']==delta['valid'],'trace count')
    require(len(ages)==total_slots and all(bool(v)==bool((i+1)%16) for i,v in enumerate(ages)), 'age slots')
    startup = one('TX STARTUP')['extra'] if rows('TX STARTUP') else 0
    require(startup in (0,1,2,3), 'startup flag')
    sync_slots = set(range(1,total_slots+1,320))
    if startup in (2,3):
        # Mode 2 is the archived first trial. Mode 3 leaves RC before replies.
        sync_slots.update(n for n in band_slots() if startup==2 or n%16!=14)
    elif startup==1:
        sync_slots.update(range(5,320,32))
    info = rows('RX TRACE INFO')
    applied_ms = effective = recal_us = None
    if info or startup or 'HOST startup' in text:
        require(len(info)==2 and len(rows('TX STARTUP'))==1, 'incomplete startup trace')
        mode = ('normal','early','band','band')[startup]
        require([l for l in text.splitlines() if l.startswith('HOST startup ')]==
                ['HOST startup '+mode], 'startup schedule mismatch')
        info = {k:int(v) for k,v in info[-1].items()}
        effective, applied_ms = first_update(packets,info,sync_slots,slot_map)
        recal_us = (info['end']-info['recal'])&MASK
        require(recal_us < 960*4000,'invalid recalibration duration')
    slots, jitter, latency, decode = [], [], [], []
    post_latency, update_spacing = [], []
    previous_done = None
    recal_slots = []
    recal_span = None
    sync = None
    ordinary, before_reply, warm, age_rc = [], [], [], []
    unmapped = 0
    for stamp,done,nonce,hop,data in packets:
        n = slot_map.get((nonce,hop))
        if n is None:
            require(quarantine and not slots, f'{path}: wrong acquisition hop for nonce {nonce}, hop {hop}')
            unmapped += 1
            continue
        verify_payload(data,n,late,sync_slots,uid)
        if inputs is not None:
            require(data==inputs[n],f'RX differs from TX input at {n}')
        if repeats>1 and effective:
            # Beyond half a slot a timestamp no longer uniquely identifies
            # this slot. Anchor to sync so a shifted suffix cannot pass.
            require(abs(relative_us(stamp,info['sync'])-(n-effective)*4000)<2000,
                    'timestamp contradicts sync and scheduled slot')
        if recal_us and recal_span is None:
            # Time relative to this packet's nominal launch. Include partially
            # covered slots, even where nothing was decoded. End is exclusive.
            offset = relative_us(info['recal'],stamp)+SFD_US
            recal_span = (n+int(offset//4000), n+ceil((offset+recal_us)/4000)-1)
        if sync is None and data[0]&3 == 2:
            sync = n
        if slots:
            require(n>slots[-1], 'nonmonotonic trace')
            dt = (stamp-prev)&MASK
            if repeats>1:
                require(abs(dt-(n-slots[-1])*4000)<2000,'SFD spacing contradicts slots')
            jitter.append(abs(dt-(n-slots[-1])*4000))
        prev = stamp
        slots.append(n)
        if data[0]&3 == 0:
            interval = (done-stamp)&MASK
            decode.append(interval)
            age_rc.append(ages[n-1])
            latency.append(ages[n-1]+SFD_US+interval)
            # Classify by observable slot position. No internal decoder-mode flag.
            active = effective or sync
            matched = active is not None and n > active
            if matched:
                post_latency.append(latency[-1])
                if previous_done is not None:
                    spacing = (done-previous_done)&MASK
                    require(0 < spacing < total_slots*4000,'nonmonotonic RC completion')
                    update_spacing.append(spacing)
                previous_done = done
            if recal_us and overlaps(stamp,done,info['recal'],info['end']):
                recal_slots.append(n)
            if matched and n%16 == 15:
                before_reply.append(latency[-1])
            elif len(slots)<=40:
                warm.append(latency[-1])
            elif matched:
                ordinary.append(latency[-1])
    if unmapped:
        require(slots,'no anchor for quarantined records')
        for stamp,_,nonce,hop,data in packets[:unmapped]:
            inferred = slots[0]-round(((packets[unmapped][0]-stamp)&MASK)/4000)
            require(inferred in slot_map.values() and inferred%256==nonce,'acquisition nonce')
            verify_payload(data,inferred,late,sync_slots,uid)
            print(f'{path}: excluded inferred slot {inferred}, RX hop {hop}, expected {inferred//4}')
    got = set(slots)
    if effective and effective not in got:
        require(slots and effective<slots[0], 'sync missing inside tracked interval')
    if effective and effective in got:
        require(packets[unmapped+slots.index(effective)][0]==info['sync'], 'wrong sync timestamp')
    active = effective or sync
    after_sync = {n for n in slot_map.values() if active and n>active and n not in sync_slots}
    states = rows('RX TRACE STATE')
    if late:
        require(len(states)==2+3*repeats,'missing channel trace')
        updates = int(states[-1]['updates'])-int(states[0]['updates'])
        if info:
            require(bool(updates)==bool(info['first']),'missing first update')
            if updates:
                require(bool(got & after_sync) and
                        info['first']==unmapped+slots.index(min(got & after_sync))+1,
                        'first update disagrees with RC trace')
        require(updates == len(got & after_sync), 'channel count differs from post-sync RC')
    opportunities = sorted(n for n in slot_map.values() if slots and n>=slots[0])
    longest = max((len(list(group)) for missing,group in groupby(n not in got for n in opportunities)
                   if missing),default=0)
    try:
        with redirect_stdout(StringIO()):
            check(path,'fixture')
        verdict = 'pass'
    except ValueError as exc:
        verdict = str(exc).split(': ',1)[-1]
    windows = sum(n>active for n in range(16,total_slots+1,16)) if active else 0
    # Include the sync supplying lock even when only its timestamp was kept.
    received_sync = got & sync_slots
    if effective:
        received_sync.add(effective)
    before_plan = sum(n%16==14 and n>=active for n in received_sync) if active else 0
    return dict(tags=tags,missing_rc=sorted(after_sync-got),sequence_rc=[len(got & after_sync & set(range(i+1,i+961)))
                             for i in range(0,total_slots,960)],windows=windows,before_plan=before_plan,gain=gain,extra=startup,applied_ms=applied_ms,recal_us=recal_us,
                matched_sync_ms=(effective-1)*4 if effective else None,
                recal_slots=recal_slots, recal_span=recal_span, update_spacing=update_spacing,
                unmapped=unmapped,peak=t['peak'],sync_ms=(sync-1)*4 if sync else None,first=(slots[0]-1)*4 if slots else None,rx=len(slots),
                post=len(opportunities),rc_after=len(got & after_sync),rc_slots=len(after_sync),gap=longest,reply=t['valid'],tries=delta['tries'],
                errors=delta['err'],stats=t['stats'],battery=t['crsf'],acks=delta['acks'],
                cpu0=100*(1-p['idle0']/p['us']),cpu1=100*(1-p['idle1']/p['us']),
                heap=p['heap'],low=p['minheap'],stack=p['stack'],txC=p['temp10']/10,
                rxC=int(rows('RX TXHEAT?')[-1]['temp']),lead=one('TX CYCLES')['min_lead']/240,
                fill=result['worst_cycles']/240,filter=t['filter_cycles']/240,
                check=verdict,jitter=jitter,latency=latency,decode=decode,age_rc=age_rc,
                post_latency=post_latency,ordinary=ordinary,before_reply=before_reply,warm=warm)


def report(paths,manifest=None,quarantine=False):
    print("CRC-selected locked RX packets only. Post and gap exclude acquisition.")
    print("First and sync in ms from scheduled start. Latency estimates and SFD residuals in us.")
    if not manifest: print("No image manifest supplied. Identity unchecked.")
    elif legacy_manifest(manifest): print("Legacy TX prefix only. RX identity unavailable.")
    groups = defaultdict(list)
    for path in paths:
        r = analyze(path,manifest,quarantine)
        print(path.name,*(f'{k}={v:.2f}' if isinstance(v,float) else f'{k}={v}'
                          for k,v in r.items() if not isinstance(v,list)))
        groups[r['gain'],r['extra']].append(r)
    for (gain,extra),runs in sorted(groups.items()):
        print('gain',gain,'extra',extra,'runs',len(runs),'structure_ok',sum(r['check']=='pass' for r in runs))
        for key in ('rx','unmapped','post','rc_after','rc_slots','tries','reply','errors','stats','battery','acks'):
            print(key,sum(r[key] for r in runs),end=' ')
        print()
        for key in ('first','sync_ms','applied_ms','recal_us','peak','gap','cpu0','cpu1','heap','low','stack','txC','rxC','lead','fill','filter','jitter','latency','decode','age_rc','post_latency','update_spacing','ordinary','before_reply','warm'):
            values = [r[key] for r in runs if r[key] is not None]
            if values and isinstance(values[0],list):
                values = [v for a in values for v in a]
            if values:
                values.sort()
                if len(values)<20:  # fewer than one observation in the upper 5%
                    print(key, 'sorted', [round(v,2) for v in values])
                else:
                    print(key,len(values),'min/median/p95/max',
                          *(round(v,2) for v in (values[0],median(values),
                                                values[ceil(.95*len(values))-1],values[-1])))


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('logs',nargs='+',type=Path)
    parser.add_argument('--manifest',type=Path)
    parser.add_argument('--quarantine',action='store_true',
                        help='report and exclude invalid leading hop metadata after nonce and CRC checks')
    args = parser.parse_args()
    report(args.logs,args.manifest,args.quarantine)
