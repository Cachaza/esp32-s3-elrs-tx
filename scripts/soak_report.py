"""Offline cross-check of a paired soak log and firmware manifest."""
from collections import Counter
from pathlib import Path
import re
import struct
import sys

from analyze import expected_input, require
from soak_pll import simulate
from rc_loss import diagnose, fields


def digest(h, data):
    for b in data:
        h = ((h ^ b) * 16777619) & 0xffffffff
    return h


def bitmap(word):
    require(re.fullmatch('[a-f0-9]{64}', word), 'expected a 256-bit mask')
    return int.from_bytes(bytes.fromhex(word), 'little')


def transmitted(lines):
    """Validate TX inputs, even when the last page ended mid-burst."""
    uid = int(fields(lines[0])['uid'],16)
    cycle, = [fields(l) for l in lines if l.startswith('TX CYCLE ')]
    result, = [fields(l) for l in lines if l.startswith('TX RESULT ')]
    slots = int(cycle['slots'])
    require(0<slots<=61440 and cycle['uid']==f'{uid:08x}', 'TX header')
    partial = [fields(l) for l in lines if l.startswith('TX PARTIAL ')]
    require(len(partial)==int(result['rc']!='0'), 'missing or unexpected partial evidence')
    last = int(partial[0]['observed']) if partial else slots
    require(0<=last<=slots and (not partial or not last or last%16), 'partial slot')
    # A launch failure may follow packet generation. Never infer airtime.
    require(0<=last-last//16-int(result['frames'])<=int(bool(partial)), 'completed frames')
    proofs = [l.split() for l in lines if l.startswith('TX PROOF ')]
    require(len(proofs)==(last+255)//256, 'missing TX pages')
    packets = {}
    for k, row in enumerate(proofs):
        _, _, index, check, bits = row
        require(int(index)==k, 'TX page order')
        acks = bitmap(bits)
        tx = 2166136261
        for i in range(256):
            n, ack = k*256+i+1, (acks>>i)&1
            if n>last or n%16==0:
                require(not ack, 'out of schedule ACK')
                continue
            require(not (ack and n%320==1), 'ACK in sync')
            packets[n] = expected_input(n, uid, ack)
            tx = digest(tx, packets[n])
        require(check==f'{tx:08x}', f'TX payload page {k}')
    return packets


def audit(path):
    text = path.read_text()
    lines = text.splitlines()

    def rows(prefix):
        return [fields(line) for line in lines if line.startswith(prefix+' ')]

    def one(prefix):
        row, = rows(prefix)
        return row

    require(lines[0].startswith('HOST cycles=') and text.count('HOST cycles=')==1, 'host header')
    host = fields(lines[0])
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
    require(int(one('TX CYCLES')['min_lead'])>0 and
            (silence or int(one('TX FIXTURE')['sent'])==cycles*3072), 'fixture cadence')
    acq_start, acq_end = rows('RX TXACQ?')
    # v1 logged after the TX dumped every page. At 115200 baud the long
    # dump outlasts the pinned receiver's 250-slot silence timeout. Only
    # accept one terminal reset with evidence of a full second off air.
    terminal = (acq_end['locked']=='0' and 'grid' not in one('TX BUILD') and
                int(acq_end['t'])-int(one('RX TRACE INFO')['sync'])>=sent*4000+1000000)
    require(acq_start['locked']==acq_start['valid']=='0' and
            (acq_end['locked']=='1' or terminal) and one('RX TRACE SEARCH')['locked']=='1' and
            int(acq_end['resets'])-int(acq_start['resets'])==int(terminal) and
            int(acq_end['synclocks'])-int(acq_start['synclocks'])==1,
            'lost lock or ambiguous acquisition')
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
            and 0<int(tlm['crsf'])<=int(tlm['valid'])-int(tlm['stats'])
            and int(tlm['valid'])-int(tlm['stats'])<=int(after['data'])-int(before['data'])
            and tlm['last']=='c80a08005400000000004dee', 'telemetry')
    grid = []
    if one('TX BUILD').get('grid')=='1':
        for line in lines:
            if line.startswith('TX GRID '):
                _, _, offset, entries = line.split()
                require(int(offset)==len(grid) and re.fullmatch('[0-9a]{60}',entries), 'grid order')
                grid.extend(entries)
        require(len(grid)==sent//16 and sum(c not in '0a' for c in grid)==int(tlm['valid']),
                'grid accounting')
    start, stop = rows('RX TRACE STATE')
    require(start['updates']==start['trips']=='0' and start['lost']==stop['lost']==stop['trips']=='1'
            and 501<=int(stop['cutoff_ms'])<=510, 'failsafe')
    event = one('RX TRACE EVENT')
    require(int(event['event'])==(2908 if test=='probe' else 0) and
            int(event['probe'])==int(test=='probe'), 'incident or missing probe')
    # The first no-heartbeat control predates partial-page export.
    legacy = silence and 'grid' not in one('TX BUILD')
    packets = None if legacy else transmitted(lines)
    pages = rows('RX TRACE PAGE')
    require(len(pages)==slots//256, 'missing pages')
    got, rc, lost = [], [], []
    max_error = 0
    for k, p in enumerate(pages):
        require(int(p['page'])==k, 'page order')
        mask = bitmap(p['mask'])
        max_error = max(max_error, int(p['error']))
        require(0<=int(p['error'])<2000, 'ambiguous slot timing')
        rx = 2166136261
        for i in range(256):
            n = k*256+i+1
            received = (mask>>i)&1
            if n>sent or n%16==0:
                require(not received, 'out of schedule')
                continue
            data = packets[n] if packets is not None else b''
            if received:
                got.append(n)
                rx = digest(rx, bytes([n%256,n//4%240])+data)
            if n%320!=1:
                (rc if received else lost).append(n)
            if n==2908 and test=='probe':
                probe = data
        if not legacy:
            require(p['digest']==f'{rx:08x}', f'payload page {k}')
    require(len(got)==int(one('RX TRACE STOP')['records'])==int(after['valid'])-int(before['valid'])
            and len(rc)==int(stop['updates']), 'receiver counts')
    if silence:
        return dict(stop_slots=sent, cutoff_ms=stop['cutoff_ms'], renewals=0)
    if test=='probe':
        check_probe(lines, event, got, probe)
    info = one('RX TRACE INFO')
    require(info['recal']==info['end']=='0' and 1<=int(info['first'])<=len(got)
            and got[int(info['first'])-1]==rc[0], 'first update')
    total, valid, windows = len(rc)+len(lost), int(tlm['valid']), sent//16
    full_attempts = [i+1 for i,c in enumerate(''.join(c['codes'] for c in codes)[::2]) if c=='F']
    pll = dict(full_attempts=full_attempts)
    if 'early' in event:
        expected_tx, _, expected_rx = simulate(uid, slots, 2)
        pll.update(early=int(event['early']), predicted=len(expected_rx),
                   early_matches=int(event['early'])==len(expected_rx),
                   all_windows_attempted=tries==windows,
                   tx_full_count_matches=len(full_attempts)==len(expected_tx))
    setting = rows('RX TRACE RECOVER')
    recovery = {}
    if setting or rows('RX TRACE RECOVER?'):
        command, = setting
        summary = one('RX TRACE RECOVER?')
        mode = int(command['recover'])
        recovery = {k:int(v) for k,v in summary.items()}
        if 'end' in recovery:
            require(f'RX TRACE RECOVER {mode} {slots} TXOK recover={mode}' in lines and
                    recovery['end']==slots and
                    0<recovery['posts']<=recovery['planned']-recovery['skipped']<=windows-1 and
                    0<=recovery['demoted']<=recovery['planned'], 'recovery interval')
        else:
            # Early control counted idle captures during serial output.
            # Exclude it from paired results, keep the full packet audit.
            require(mode==0 and 'RX TRACE RECOVER 0 TXOK recover=0' in lines,
                    'unbounded recovery mode')
            recovery['unbounded']=True
        require(mode==recovery['recover'] and mode in (0,1) and
                0<=recovery['whole']+recovery['fallback']<=recovery.get('planned',windows) and
                (recovery['whole']>0 if mode else recovery['whole']==recovery['fallback']==0),
                'recovery mode')
    capture = diagnose(lines,event,pages,lost,rc)
    return dict(integrity='pass', capture=capture, pll=pll, recovery=recovery, rc_pct=round(100*len(rc)/total,4),
                telemetry_pct=round(100*valid/windows,4),
                target=(1000*len(rc)>=999*total and 1000*valid>=999*windows),
                grid=dict(Counter(grid)), rc=len(rc), total=total, losses=sorted(Counter(n%16 for n in lost).items()),
                tlm=valid, windows=windows, tries=tries, errors=errors,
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
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--require-target', action='store_true',
                        help='exit 2 below 99.9 percent on either link')
    parser.add_argument('--tx-only', action='store_true',
                        help='audit TX input pages after an incident or interrupted run')
    parser.add_argument('paths', type=Path, nargs='+')
    args = parser.parse_args()
    missed = False
    for path in args.paths:
        if args.tx_only:
            print(path, len(transmitted(path.read_text().splitlines())), 'generated inputs verified')
        else:
            report = audit(path)
            print(path, report)
            missed |= not report.get('target',False)
    if args.require_target and (missed or args.tx_only):
        sys.exit(2)
