"""Verify one public-UID isolated bench run, including the receiver side."""
from argparse import ArgumentParser
from pathlib import Path
import re


def fixture_config(lines):
    if not any(l.startswith(('RX TRACE FIXTURE ', 'TX CYCLE ')) or
               (l.startswith('TX BUILD ') and 'cycle=' in l) for l in lines):
        return 1, 0x12345679
    rx, = [l for l in lines if l.startswith('RX TRACE FIXTURE ')]
    m = re.fullmatch(r'RX TRACE FIXTURE TXS uid=([0-9a-f]{8}) slots=3840(?: guard=1)? bytes=76800', rx)
    if not m or not int(m[1],16) or [l for l in lines if l.startswith('TX CYCLE ')] != [
            f'TX CYCLE uid={m[1]} slots=3840']:
        raise ValueError('inconsistent fixture UID or length')
    build, = [l for l in lines if l.startswith('TX BUILD ')]
    suffix = ' input=1' if 'guard=1' in rx.split() else ''
    if not build.endswith('rxgain=32 pattern=late cycle=3840'+suffix):
        raise ValueError('missing endurance build')
    return 4, int(m[1],16)


def check(path, mode):
    lines = path.read_text().splitlines()

    def records(prefix):
        return [dict(pair.split('=', 1) for pair in line.split() if '=' in pair)
                for line in lines if line.startswith(prefix)]

    def one(prefix):
        rows = records(prefix)
        if len(rows) != 1:
            raise ValueError(f'{path}: expected one {prefix}, found {len(rows)}')
        return rows[0]

    def require(ok, msg):
        if not ok:
            raise ValueError(f'{path}: {msg}')

    telemetry = mode in ('stats', 'fixture')
    repeats, _ = fixture_config(lines)
    if repeats > 1:
        require(mode=='fixture' and one('TX STARTUP ')['extra']=='0', 'unexpected schedule')
        prep = one('RX TRACE SEEK ')
        require(prep['age']=='-1' and int(prep['primed'])>0, 'expected fresh receiver')
        require(not any(re.search('watchdog|panic|Guru Meditation',l,re.I) for l in lines), 'reset')
        heat = records('RX ACTIVE TXS heat ')
        require(len(heat)==repeats and all(h['on']=='1' for h in heat), 'missing active heat')
        idle = records('RX TXHEAT? ')
        require(len(idle)==2 and all(h['on']=='0' for h in idle) and
                all(int(h['temp'])<60 for h in heat+idle) and
                int(one('TX PREFLIGHT ')['temp10'])<600 and
                int(one('TX PROFILE ')['temp10'])<600, 'thermal guard')
        for cmd in ('TXOUT?', 'TXSER?'):
            require(lines.count(f'RX {cmd} TXERR outputs disabled')==1, 'RX pin guard missing')
    count = 900*repeats if telemetry else 960  # one 240-hop sequence, 4 slots/hop, TLM every 16
    result = one('TX RESULT ')
    expected = dict(tx=1, rc=0, frames=count, fills=9*count, misses=0)
    require(all(result.get(k) == str(v) for k, v in expected.items()), f'expected {expected}, got {result}')
    require(0 < int(result['worst_cycles']) < int(result['budget']), 'fill budget exceeded')
    cycles = one('TX CYCLES ')
    print(f'{path.name}: {count} uplinks, minimum lead {int(cycles["min_lead"])/240:.1f} us')
    if mode == 'v3':
        packets = [line.split() for line in lines if line.startswith('H ')]
        require(packets and any(line.startswith('HOPEND ') for line in lines), 'incomplete 3.x capture')
        print(f'{len(packets)} logged, {len(set(p[3] for p in packets))} hop indices, '
              f'{sum(int(p[5]) != 0 for p in packets)} corrected')
        return
    before, after = records('RX TXN? ')
    def delta(key):
        return int(after[key]) - int(before[key])
    require(0 < delta('valid') <= count, 'missing or inconsistent receiver count')
    shutdown = [line for line in lines if not line.startswith('RX TRACE ')]
    if shutdown[-1]=='RX TXACQ 8 1 TXOK acq':
        shutdown.pop()  # Volatile phase limit restored after the trace dump.
    expected_off = ['RX TXOFF TXOK off'] + (['RX TXDEMO 0 TXOK demo=0'] if mode=='fixture' else [])
    require(shutdown[-1].startswith('RX TXHEAT? TXS heat ') and 'on=0' in shutdown[-1].split()
            and shutdown[-1-len(expected_off):-1]==expected_off, 'RX reply shutdown unconfirmed')
    print(f'{delta("valid")}/{count} valid at RX, including acquisition interval')
    if not telemetry:
        return
    tlm = one('TX TLM ')
    require(int(tlm['captures']) == 60*repeats and 0 < int(tlm['valid']) <= delta('tries') <= 60*repeats,
            f'inconsistent telemetry: {tlm}, {delta("tries")} attempts')
    print(f'{tlm["valid"]}/{delta("tries")} replies decoded, {tlm["stats"]} stats, '
          f'{tlm.get("crsf", "unmeasured")} complete CRSF messages, {delta("err")} receiver TX errors')
    if mode == 'fixture':
        if repeats>1 or records('RX TRACE PREP ') or records('RX TRACE PRIME ') or records('RX TRACE REPLIES '):
            summary = one('RX TRACE REPLIES ')
            if repeats>1:
                if one('RX TRACE FIXTURE ').get('guard')=='1':
                    require(summary.get('blocked')=='0','fixture guard rejected an unsafe channel packet')
                parts = [l for l in lines if l.startswith('RX TRACE CODES ')]
                require(len(parts)==int(summary['chunks'])==repeats,'missing reply chunks')
                codes = ''
                for i,line in enumerate(parts):
                    size = max(0,min(60,int(summary['n'])-i*60))
                    prefix = f'RX TRACE CODES {i} TXS chunk={i} codes='
                    require(line.startswith(prefix) and len(line)==len(prefix)+2*size,'reply chunk order or size')
                    codes += line[len(prefix):]
            else:
                codes = summary['codes']
            require(int(summary['cal'])==0,'calibration inside trace window')
            require(len(codes)==2*int(summary['n'])==2*delta('tries')
                    and all(c in 'FQ' for c in codes[::2])
                    and all(c in '0123456789abc' for c in codes[1::2])
                    and sum(c!='0' for c in codes[1::2])==delta('err'),'reply counters disagree')
        require(one('TX FIXTURE ').get('sent') == str(768*repeats), 'incomplete 200 Hz CRSF')
        require(int(tlm.get('crsf', 0)) > 0 and tlm.get('last') == 'c80a08005400000000004dee',
                'missing exact demo battery frame')
        samples = [line.split() for line in lines if line.startswith('RX TXSERCH? TXS channels us ')]
        if records('RX TXOUT? ') or records('RX TXSER? '):
            for cmd in ('TXOUT?', 'TXSER?'):
                require(lines.count(f'RX {cmd} TXERR outputs disabled')==1, 'RX pin guard missing')
        states = records('RX TRACE STATE ')
        if states or records('RX TRACE BUILD '):
            require(len(states)==2+3*repeats, 'expected RX state before, during and after run')
            start, *samples_state, end = states
            previous = start
            for state in samples_state:
                require(int(state['updates'])>int(previous['updates']) and state['lost']=='0'
                        and int(state['age_ms'])<=16,'stale channel sample')
                previous = state
            require(start['lost']=='1' and end['lost']=='1' and
                    int(end['trips'])==int(start['trips'])+1 and
                    500 < int(end['cutoff_ms']) <= 510,'RX software timeout missing or late')
        rest = ([1244,988,1756,1000,1047,1174,1301,1428,1555,1682,1810] if records('TX BUILD ')
                else [1500,988,1500,1000]+[1508]*7)
        require([[int(x) for x in s[5:17]] for s in samples]==[[x]+rest for x in (988,2012,988)*repeats]
                and all('armed=0' in s for s in samples), 'expected all twelve channels and disarmed')
        require(int(tlm['stats']) <= int(tlm['valid']) and
                0 < int(tlm['crsf']) <= int(tlm['valid']) and delta('tries') <= delta('valid'),
                'inconsistent reply or CRSF counts')
        print('Fixture structure verified. No performance threshold applied.')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('v3','v4','stats','fixture'))
    parser.add_argument('log', type=Path)
    args = parser.parse_args()
    check(args.log, args.mode)
