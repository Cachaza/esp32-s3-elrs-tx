"""Offline replay of 15.36 s fixtures. Never opens serial ports."""
from argparse import ArgumentParser
from collections import Counter
from hashlib import sha256
from pathlib import Path
import re
from statistics import median

from acquisition_report import gap_slots, search_diagnostics
from analyze import CYCLE, analyze, expected_input, hop_channels, packet_crc, require
from check_interrupt import check as check_interrupt
from bench4 import validate
from check_log import fixture_config


def audit(path):
    text = path.read_text()
    repeats, uid = fixture_config(text.splitlines())
    require(repeats == 4 and path.stem in (f'{uid:08x}', f'{uid:08x}-reset', f'{uid:08x}-shift'), 'UID label')
    shifted = path.stem.endswith('-shift')
    queries = re.findall(r'^HOST probe_us=(\d+)$',text,re.M)
    actual = re.findall(r'^HOST actual_us=(\d+)$',text,re.M)
    require(text.count('HOST probe_shift_us=-32000')==int(shifted), 'unexpected probe phase')
    targets = [str(n+k*3840000) for k in range(4) for n in (1898000,2858000,3818000)] if shifted else []
    require(queries==targets and len(actual)==len(targets), 'probe schedule mismatch')
    run_late = [int(a)-int(t) for a,t in zip(actual,targets)]
    run = analyze(path, path.with_suffix('.sha256'))
    require(run['check']=='pass', f"{path}: {run['check']}")
    prep, = re.findall(r'^RX TRACE SEEK (TXS .+)$',text,re.M)
    validate('TRACE SEEK', prep, cycle=True)
    require(not run['unmapped'] and not run['recal_us'], 'unaccounted acquisition or calibration')
    before, after = [dict((k,int(v)) for k,v in re.findall(r'(\w+)=(\d+)',l))
                     for l in text.splitlines() if l.startswith('RX TXACQ? TXS acq ')]
    require(before['phase']==before['locked']==before['stage']==before['valid']==0 and
            after['valid']==run['rx'], 'tracker state')
    run['synclocks'] = after['synclocks']-before['synclocks']
    search_diagnostics(text,run,True)
    require(run['matched_sync_ms'] is not None and run['applied_ms'] is not None,
            'missing matched sync or channel update')
    require(run['windows']>=run['tries'] and sum(run['sequence_rc'])==run['rc_after'],
            'inconsistent opportunities')
    run['codes'] = Counter(re.findall('[FQ][0-9abc]', ''.join(
        re.findall(r'^RX TRACE CODES .+ codes=(.*)$',text,re.M))))
    require(sum(run['codes'].values())==run['tries'],'missing reply codes')
    cutoff, = re.findall(r'^RX TRACE STATE .* lost=1 trips=1 cutoff_ms=(\d+)$',text,re.M)
    run['cutoff'] = int(cutoff)
    spare, = re.findall(r'^TX TURN min_spare_cycles=(-?\d+)$',text,re.M)
    run['spare'] = int(spare)/240
    run['uid'] = uid
    run['host_late_us'] = run_late
    # Slot 1 is a sync. At each subsequent reply the following
    # slot is either another sync or an RC update.
    start = run['matched_sync_ms']//4 + 1
    run['following'] = sum(n%16==1 and n%320!=1 for n in range(start+1,3841))
    run['following_lost'] = sum(n%16==1 for n in run['missing_rc'])
    return run


def report(paths):
    runs = []
    channels = Counter()
    positions = Counter()
    print('UID   search gap (slots)   sync / first update (ms)   RC per sequence   TLM valid/tries   cutoff (ms)')
    for path in paths:
        r = audit(path)
        runs.append(r)
        hops = list(hop_channels(r['uid']))
        channels.update(hops[n//4%240] for n in r['missing_rc'])
        positions.update(n%16 for n in r['missing_rc'])
        print(path.stem, gap_slots(r['uid']), r['matched_sync_ms'], round(r['applied_ms'],3),
              r['sequence_rc'], f"{r['reply']}/{r['tries']}", r['cutoff'])
    print('runs',len(runs),'opening sync',sum(r['matched_sync_ms']==0 for r in runs),
          'stream locks',sum(r['stream_locks'] for r in runs))
    for k in ('rx','rc_after','rc_slots','reply','tries','windows','errors','stats','acks','battery','following','following_lost'):
        print(k,sum(r[k] for r in runs),end=' ')
    print('\nreply codes',sum((r['codes'] for r in runs),Counter()))
    late = [t for r in runs for t in r['host_late_us']]
    if late:
        print('host probe lateness us min/median/max',min(late),median(late),max(late))
    tags = Counter(tag for r in runs for tag in r['tags'])
    if tags:
        print('RX path and candidate',sorted(tags.items()))
    print('RC losses by slot mod 16',sorted(positions.items()))
    print('RC losses by nominal channel',channels.most_common())
    for k in ('applied_ms','gap','update_spacing','post_latency','jitter','spare','lead','cutoff',
              'txC','rxC','cpu0','cpu1','low','stack'):
        vs = [v for r in runs for v in (r[k] if isinstance(r[k],list) else [r[k]])]
        print(k,'min/median/max',*(round(x,3) for x in (min(vs),median(vs),max(vs))))


def verify_rejection(path):
    # This capture must always fail ordinary replay. Check the original bytes
    # without substituting a corrected frame or counting it as a valid run.
    try:
        audit(path)
    except ValueError as exc:
        require(str(exc)=='RC fields at 2908',f'unexpected failure {exc}')
    else:
        raise ValueError('accepted corrupted channel data')
    text = path.read_text()
    uid = 0x12345679
    wrong = []
    rc = 0
    for line in text.splitlines():
        if not re.match(r'^RX TRACE \d+ ',line):
            continue
        for word in line.split()[4:]:
            raw = bytes.fromhex(word)
            slot = CYCLE[raw[8],raw[9]]
            data = raw[10:]
            rc += (data[0]&3)==0
            require(packet_crc(data,slot,slot%320==1,uid)==((data[0]>>2)<<8)+data[7],
                    'unexpected CRC failure')
            if data!=expected_input(slot,uid,(data[6]>>6)&1):
                wrong.append((slot,data.hex()))
    require(wrong==[(2908,'dce80d0de2bbe2cf')], 'changed mismatch')
    updates = [int(n) for n in re.findall(r'^RX TRACE STATE TXS updates=(\d+)',text,re.M)]
    require(rc==updates[-1]-updates[0]==3580,'unexpected rejected run count')
    print('REJECTED as expected',path.name,'CRC-valid channel mismatch',wrong,'RC updates',rc)


def replay(directory):
    paths = sorted(directory.glob('*.log'))
    files = list(directory.rglob('*.log')) + list(directory.rglob('*.sha256'))
    expected = ''.join(f'{sha256(p.read_bytes()).hexdigest()}  {p.relative_to(directory)}\n' for p in sorted(files))
    require(expected and expected==(directory/'SHA256SUMS').read_text(), 'archive inventory or checksum')
    for name in ('cancel','cancel-reset'):
        cancel = directory/(name+'.log')
        paths.remove(cancel)
        text = cancel.read_text()
        frames, = re.findall(r'^RESULT tx=1 rc=-140 frames=(\d+) fills=\d+ misses=0 ',text,re.M)
        require(0<int(frames)<900 and 'PREFLIGHT temp10=' in text,'abort failed')
    reference = {}
    uids = set()
    for group in ('','-reset'):
        subset = [p for p in paths if p.stem[8:]==group]
        observed = {p.stem[:8] for p in subset}
        if not group:
            uids = observed
        require(observed and observed==uids, 'missing campaign or unmatched UID')
        for p in subset:
            identity = {Path(file).name:digest for digest,file in (
                line.split() for line in p.with_suffix('.sha256').read_text().splitlines())}
            require(set(identity)=={'esp_sdr.elf','esp_sdr.bin','s3link.elf','s3link.bin'}
                    and all(re.fullmatch('[a-f0-9]{64}',v) for v in identity.values()),'image inventory')
            rx = (identity['esp_sdr.elf'],identity['esp_sdr.bin'])
            require(reference.setdefault(p.stem[:8],rx)==rx,'changed receiver image')
            cancel = directory/('cancel-reset.log' if group else 'cancel.log')
            require('BUILD elf='+identity['s3link.elf']+' ' in cancel.read_text(),'TX image changed')
        print(group or 'warm')
        report(subset)
    require(len(set(reference.values()))==len(uids),'duplicate RX firmware')
    require(all(p.stem[8:] in ('','-reset') for p in paths),'unknown run')
    rejected = directory/'rejected'/'12345679-shift.log'
    verify_rejection(rejected)
    guard = directory/'guard'
    check_interrupt((guard/'interrupt.log').read_text())
    images = (guard/'interrupt.sha256').read_bytes()
    for group,order in (('reset',(1,4)), ('shift',(2,3))):
        pair = [guard/str(i)/f'12345679-{group}.log' for i in order]
        for p in pair:
            require(p.with_suffix('.sha256').read_bytes()==images, 'changed guarded image')
        print('guarded',group)
        report(pair)

    # Use the first shifted observation for the original UID. Its repeat
    # remains in the timing comparison and does not give it extra weight.
    matrix = sorted((directory/'matrix').glob('*.log'))
    matrix.append(guard/'2'/'12345679-shift.log')
    require(len(matrix)==len(uids) and {p.stem[:8] for p in matrix}==uids, 'incomplete guarded set')
    for p in matrix:
        require(p.stem.endswith('-shift') and 'guard=1' in p.read_text(), 'missing guard or wrong phase')
        require(p.with_suffix('.sha256').read_bytes().splitlines()[:2]==images.splitlines()[:2],
                'changed matrix transmitter')
    print('guarded, first shifted run per UID')
    report(sorted(matrix,key=lambda p:p.stem))


if __name__=='__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('path',type=Path,help='complete archive directory or single log with adjacent .sha256')
    source = parser.parse_args().path
    if source.is_dir():
        replay(source)
    else:
        report([source])
