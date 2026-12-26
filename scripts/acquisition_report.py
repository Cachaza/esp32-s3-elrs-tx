"""Audit matched pairs of prepared 4.x acquisition runs without opening ports."""
from argparse import ArgumentParser
from collections import Counter
from pathlib import Path
from statistics import median
import hashlib
import re
from analyze import analyze, require, searchable_hops, band_slots
from maintenance_report import diagnostics

# 1.28 s until slot 321 plus 20 ms for a channel update. The earlier
# successful first updates clustered around 1,288 ms (docs/startup.md).
TARGET_MS = 1300


def gap_slots(uid):
    hops=list(searchable_hops(uid))
    # Distance between hop starts, not a count of attempted captures.
    return 4*max(b-a for a,b in zip(hops,hops[1:]+[240]))


def geometry():
    # Exhaust the final UID byte for the same public prefix. This is
    # a schedule sensitivity check, not a probability model for the RX.
    uids=range(0x12345600,0x12345700)
    gaps=[gap_slots(uid) for uid in uids]
    extras=[sum(n%16!=14 for n in band_slots(uid)) for uid in uids]
    print('max searchable hop spacing in slots for 12345679',gap_slots(0x12345679))
    print('256 suffixes, min/median/max spacing',min(gaps),median(gaps),max(gaps),
          'above 80',sum(v>80 for v in gaps),'extra syncs',min(extras),median(extras),max(extras))


def search_diagnostics(text,run,expected):
    rows=re.findall(r'^RX TRACE SEARCH (.+)$',text,re.M)
    if not expected:
        require(not rows,'unexpected search counters')
        return
    require(len(rows)==1,'missing or duplicate search counters')
    match=re.fullmatch(r'TXS probes=(\d+) triggers=(\d+) locked=([01])',rows[0])
    require(match,'malformed search counters')
    probes,triggers,locked=map(int,match.groups())
    require(probes>0 and locked<=triggers<=probes,'inconsistent search counters')
    if locked:
        require(run['synclocks']>0,'stream lock without a full sync')
    run.update(probes=probes,triggers=triggers,stream_locks=locked)


def compare(directory, manifest, experiment='band'):
    paths=sorted(directory.glob('*.log'))
    require(paths and len(paths)%4==0,'expected complete ABBA blocks')
    results=[]
    for i,path in enumerate(paths):
        text=path.read_text()
        # Only this archived control has four provably mislabelled leading
        # records. Keep strict rejection for all other captures.
        anomaly=experiment=='revised' and path.name=='004.log' and (
            hashlib.sha256(path.read_bytes()).hexdigest()=='c92a8644119978551a43469ba236f4ecddf05dcfa44c8012b1088e7983ccae85')
        r=analyze(path,manifest,quarantine=anomaly)
        if anomaly:
            require(r['unmapped']==4,'unexpected quarantined count')
        arm=i%4 in (1,2)
        extra={'band':2,'phase':0,'combined':3,'revised':3,'reset':0,'priority':0,'seek':0,'seek-reset':0}[experiment] if arm else 0
        require(path.name==f'{i:03d}.log' and r['extra']==extra
                and r['recal_us'] is not None, f'unexpected schedule or order {path}')
        phase=[l for l in text.splitlines() if l.startswith('RX TXACQ ')]
        if experiment!='band':
            long_limit=experiment in ('combined','priority') or (experiment in ('phase','reset') and arm)
            request='RX TXACQ '+('80' if long_limit else '8')+' 1 TXOK acq'
            require(phase==[request,'RX TXACQ 8 1 TXOK acq'] and
                    text.index(request)<text.index('RX TRACE START ') and
                    text.rstrip().endswith(phase[-1]),f'phase selection or restoration {path}')
        else:
            require(not phase,f'unexpected phase selection {path}')
        if phase:
            before,after=[dict((k,int(v)) for k,v in re.findall(r'(\w+)=(\d+)',l))
                          for l in text.splitlines() if l.startswith('RX TXACQ? TXS acq ')]
            require(before['phase']==before['locked']==before['stage']==0 and
                    after['valid']-before['valid']==r['rx']+r['unmapped'],f'tracker state {path}')
            for field in ('sfd','resets','synclocks','inphase','payload'):
                r[field]=after[field]-before[field]
                require(r[field]>=0,f'counter reset {path}')
        # The fixture checker may have returned early on a failed start.
        # Independently verify the pin guards and a continuously lost state.
        for command in ('TXSER?', 'TXOUT?'):
            require(text.splitlines().count(f'RX {command} TXERR outputs disabled')==1,
                    'missing output guard')
        if r['applied_ms'] is None:
            states=re.findall(r'^RX TRACE STATE TXS updates=(\d+) age_ms=\d+ lost=(\d+) trips=(\d+)',text,re.M)
            require(len(states)==5 and len(set(states))==1 and states[0][1]=='1' and
                    r['tries']==0,'activity without a control update')
        d=diagnostics(text,r)
        require(d['priority']==(experiment=='priority' and arm),'unexpected probe mode')
        expect_seek=experiment in ('seek','seek-reset') and arm
        require(d['seek']==expect_seek,'unexpected search mode')
        require('HOST wait_us ' not in text,'delayed start in paired comparison')
        search_diagnostics(text,r,expect_seek)
        if experiment=='priority':
            order,=re.findall(r'^RX TRACE ORDER (TXS .+)$',text,re.M)
            require(re.fullmatch(rf'TXS priority={int(arm)} reordered=\d+',order),'probe order')
            r['reordered']=int(order.split('reordered=')[1])
            require(arm or not r['reordered'],'reordered control')
        if experiment in ('reset','seek-reset'):
            timing_ok=d['age']==-1 and d['primed']>0
        else:
            timing_ok=not results or (d['age']>=0 and d['at']>results[-1]['at'])
        require(d['prime'] and r['gain']==32 and timing_ok,
                f'wrong preparation, gain or RX reset {path}')
        results.append(dict(**r,**d,arm=arm))
        print(path.name,experiment if arm else 'normal','tracking',r['first'],'sync',r['matched_sync_ms'],
              'applied',round(r['applied_ms'],2) if r['applied_ms'] is not None else 'none',
              'prep cal',d['did'],'window cal',d['cal'],r['check'])
    for arm in (False,True):
        group=[r for r in results if r['arm']==arm]
        applied=[r['applied_ms'] for r in group if r['applied_ms'] is not None]
        print(experiment if arm else 'normal',len(group),'runs',len(applied),'with updates',
              sum(t<=350 for t in applied),'by 350 ms',
              sum(t<=TARGET_MS for t in applied),'by',TARGET_MS,'ms',
              sum(r['check']=='pass' for r in group),'fixture passes')
        print('matched sync ms',dict(Counter(r['matched_sync_ms'] for r in group)))
        for key in ('first','applied_ms','post_latency','jitter','gap'):
            values=[v for r in group for v in (r[key] if isinstance(r[key],list) else [r[key]]) if v is not None]
            if values:
                values.sort()
                p95=values[(95*len(values)-1)//100]  # nearest rank
                print(key,'observed min/median/p95/max',*(round(v,2) for v in
                      (values[0],median(values),p95,values[-1])))
        keys=['rx','rc_after','rc_slots','reply','tries','windows','before_plan','errors','battery','cal']
        if 'probes' in group[0]: keys.extend(('probes','triggers','stream_locks'))
        if 'reordered' in group[0]: keys.append('reordered')
        if 'sfd' in group[0]:
            keys.extend(('sfd','resets','synclocks','inphase','payload'))
        print(' '.join(f'{k}={sum(r[k] for r in group)}' for k in keys))
    diffs=[]
    for i in range(0,len(results),2):
        a,b=sorted(results[i:i+2],key=lambda r:r['arm'])
        if None not in (a['applied_ms'],b['applied_ms']):
            diffs.append(a['applied_ms']-b['applied_ms'])
    print('normal minus experiment ms, complete pairs only:',[round(v,2) for v in diffs])
    return results


if __name__=='__main__':
    parser=ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    parser.add_argument('--manifest',type=Path,required=True)
    parser.add_argument('--experiment',choices=('band','phase','combined','revised','reset','priority','seek','seek-reset'),default='band')
    args=parser.parse_args()
    geometry()
    compare(args.directory,args.manifest,args.experiment)
