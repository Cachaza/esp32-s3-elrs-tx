"""Offline cross-check of a paired soak log and firmware manifest."""
from collections import Counter
from pathlib import Path
import re
import struct
import sys

from analyze import expected_input, require, SFD_US


def fields(line):
    return dict(word.split('=', 1) for word in line.split() if '=' in word)


def digest(h, data):
    for b in data:
        h = ((h ^ b) * 16777619) & 0xffffffff
    return h


def bitmap(word):
    require(re.fullmatch('[a-f0-9]{64}', word), 'expected a 256-bit mask')
    return int.from_bytes(bytes.fromhex(word), 'little')


def audit(path):
    text = path.read_text()
    lines = text.splitlines()

    def rows(prefix):
        return [fields(line) for line in lines if line.startswith(prefix+' ')]

    def one(prefix):
        row, = rows(prefix)
        return row

    host = one('HOST cycles=' + fields(lines[0])['cycles'])
    cycles, uid, test = int(host['cycles']), int(host['uid'], 16), host['test']
    require(1 <= cycles <= 16 and test in ('normal', 'probe', 'silence'), 'invalid experiment')
    silence = test == 'silence'
    slots = cycles * 3840
    sent = 1920 if silence else slots
    manifest = {Path(file).name: h for h, file in
                (l.split() for l in path.with_suffix('.sha256').read_text().splitlines())}
    for cmd, name in [('TX BUILD','s3link'), ('RX TRACE BUILD','esp_sdr')]:
        require(one(cmd)['elf'] == manifest[name+'.elf'], 'firmware mismatch')
    require(one('TX CYCLE') == dict(uid=f'{uid:08x}', slots=str(slots)) and
            one('RX TRACE FIXTURE') == dict(uid=f'{uid:08x}', slots='61440', guard='2', bytes='1228800'),
            'fixture mismatch')
    require(not re.search('watchdog|panic|Guru Meditation|rst:|ESP-ROM', text, re.I), 'reset')
    for cmd in ('TXOUT?', 'TXSER?'):
        require(f'RX {cmd} TXERR outputs disabled' in lines, 'output enabled')
    require(text.count('RX TXOFF TXOK off\nRX TXDEMO 0 TXOK demo=0\nRX TXHEAT?') == 2 and
            rows('RX TXHEAT?')[-1]['on'] == '0', 'shutdown')
    prep = one('RX TRACE SEEK')
    require(prep['age']=='-1' and 0<int(prep['primed'])<=60 and int(prep['at'])<6000000,
            'not fresh')
    result, watch, tlm = one('TX RESULT'), one('TX WATCH'), one('TX TLM')
    require(result['tx']=='1' and int(result['rc'])==(-116 if silence else 0)
            and int(result['frames'])==sent*15//16 and int(result['fills'])==sent*15//16*9
            and result['misses']=='0' and int(result['worst_cycles'])<int(result['budget'])
            and int(one('TX TURN')['min_spare_cycles'])>0, 'schedule failure')
    monitors = rows('RX TRACE MON')
    require(len(monitors)==sent//960 and int(watch['renewals'])==(0 if silence else len(monitors)),
            'lease')
    updates = 0
    for m in monitors:
        require(m['on']=='1' and m['lost']==m['trips']==m['blocked']=='0' and
                int(m['updates'])>updates, 'monitor')
        updates = int(m['updates'])
    tx_temp = max(int(watch['max10']), int(one('TX PROFILE')['temp10']))/10
    rx_temp = max(int(m['temp']) for m in monitors + rows('RX TXHEAT?'))
    require(max(tx_temp,rx_temp)<60, 'thermal stop')
    before, after = rows('RX TXN?')
    tries = int(after['tries'])-int(before['tries'])
    replies = one('RX TRACE REPLIES')
    require(replies['cal']==replies['blocked']=='0' and int(replies['n'])==tries, 'reply accounting')
    codes = rows('RX TRACE CODES')
    require(len(codes)==(tries+59)//60, 'reply chunks')
    for k, c in enumerate(codes):
        require(int(c['chunk'])==k and re.fullmatch('[FQ][0-9abc]'*min(60,tries-60*k), c['codes']),
                'reply codes')
    errors = sum(status!='0' for c in codes for status in c['codes'][1::2])
    require(errors==int(after['err'])-int(before['err']) and
            0<int(tlm['stats'])<=int(tlm['valid'])<=tries<=int(tlm['captures'])==sent//16
            and int(tlm['crsf'])>0 and tlm['last']=='c80a08005400000000004dee', 'telemetry')
    start, stop = rows('RX TRACE STATE')
    require(start['updates']==start['trips']=='0' and start['lost']==stop['lost']==stop['trips']=='1'
            and 501<=int(stop['cutoff_ms'])<=510, 'failsafe')
    event = one('RX TRACE EVENT')
    require(int(event['event'])==(2908 if test=='probe' else 0) and
            int(event['probe'])==int(test=='probe'), 'incident or missing probe')
    proofs = [l.split() for l in lines if l.startswith('TX PROOF ')]
    pages = rows('RX TRACE PAGE')
    require(len(pages)==slots//256 and len(proofs)==(0 if silence else len(pages)), 'missing pages')
    got, rc, lost = [], [], []
    max_error = 0
    for k, p in enumerate(pages):
        require(int(p['page'])==k, 'page order')
        mask = bitmap(p['mask'])
        max_error = max(max_error, int(p['error']))
        require(0<=int(p['error'])<2000, 'ambiguous slot timing')
        tx = rx = 2166136261
        if not silence:
            _, _, index, check, bits = proofs[k]
            require(int(index)==k, 'TX page order')
            acks = bitmap(bits)
        for i in range(256):
            n = k*256+i+1
            received = (mask>>i)&1
            ack = 0 if silence else (acks>>i)&1
            if n>sent or n%16==0:
                require(not received and not ack, 'out of schedule')
                continue
            require(not (ack and n%320==1), 'ACK in sync')
            data = expected_input(n, uid, ack)
            tx = digest(tx, data)
            if received:
                got.append(n)
                rx = digest(rx, bytes([n%256,n//4%240])+data)
            if n%320!=1:
                (rc if received else lost).append(n)
            if n==2908 and test=='probe':
                probe = data
        if not silence:
            require(check==f'{tx:08x}' and p['digest']==f'{rx:08x}', f'payload page {k}')
    require(len(got)==int(one('RX TRACE STOP')['records'])==int(after['valid'])-int(before['valid'])
            and len(rc)==int(stop['updates']), 'receiver counts')
    if silence:
        return dict(stop_slots=sent, cutoff_ms=stop['cutoff_ms'], renewals=0)
    if test=='probe':
        check_probe(lines, event, got, probe)
    info = one('RX TRACE INFO')
    require(info['recal']==info['end']=='0' and got[int(info['first'])-1]==rc[0], 'first update')
    return dict(rc=len(rc), total=len(rc)+len(lost), losses=sorted(Counter(n%16 for n in lost).items()),
                tlm=int(tlm['valid']), windows=sent//16, tries=tries, errors=errors,
                max_gap_ms=4*max(b-a for a,b in zip(rc,rc[1:])), max_error_us=max_error,
                full=sum(int(p['full']) for p in pages), alt=sum(int(p['alt']) for p in pages),
                sync_to_rc_ms=round(((int(info['applied'])-int(info['sync']))&0xffffffff)/1000,3),
                cutoff_ms=int(stop['cutoff_ms']), tx_c=tx_temp, rx_c=rx_temp)


def check_probe(lines, event, got, expected):
    index = int(event['index'])
    require(got[index]==2908, 'probe slot')
    records = {}
    iq = bytearray()
    for line in lines:
        if re.match(r'^RX TRACE \d+ ',line):
            _, _, i, tag, *words = line.split()
            for k, word in enumerate(words):
                records[int(i)+k] = struct.unpack('>IIBB8sBB', bytes.fromhex(word))
        if line.startswith('RX TRACE IQ '):
            row = fields(line)
            require(int(row['iq'])*4==len(iq), 'IQ offset')
            iq.extend(bytes.fromhex(row['data']))
    require(0<len(iq)==4*int(event['iq'])<=32768 and any(iq), 'IQ data')
    require(records[index][2:5]==(2908%256,2908//4%240,expected), 'probe payload')


if __name__=='__main__':
    for name in sys.argv[1:]:
        print(name, audit(Path(name)))
