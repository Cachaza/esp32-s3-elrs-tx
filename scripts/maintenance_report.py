"""Replay separated calibration trials and fresh RX resets, offline."""
from argparse import ArgumentParser
from collections import Counter
from pathlib import Path
import re
from statistics import median
from analyze import analyze, require
from bench4 import validate


def diagnostics(text, run):
    prep, = re.findall(r'^RX TRACE (PREP|PRIME|PRIORITY|SEEK) (TXS .+)$',text,re.M)
    mode, reply = prep
    # The first probes preceded stale-table reporting and optional priming.
    if ' primed=' not in reply:
        require(mode=='PREP','missing prime count')
        reply += ' primed=0'
    if ' stale=' not in reply:
        reply += ' stale=0'
    validate('TRACE '+mode,reply)
    fields = {k:int(v) for k,v in re.findall(r'(\w+)=(-?\d+)',reply)}
    summary, = re.findall(r'^RX TRACE REPLIES (TXS .+)$',text,re.M)
    validate('TRACE REPLIES',summary)
    codes = re.findall('[FQ][0-9abc]',summary.split('codes=')[1])
    require(len(codes)==run['tries'] and sum(c[1]!='0' for c in codes)==run['errors'],
            'reply status counters')
    cal = int(summary.split()[1].split('=')[1])
    require(not run['recal_us'] or cal,'missing recorded calibration')
    return dict(**fields,prime=mode!='PREP',priority=mode=='PRIORITY',seek=mode=='SEEK',codes=Counter(codes),cal=cal)


def report(directory, manifest, cold=False):
    runs=[]
    previous=None
    for i,path in enumerate(sorted(directory.glob('*.log'))):
        r=analyze(path,manifest)
        require(path.name==f'{i:03d}.log' and r['extra']==0 and r['recal_us'] is not None,
                f'missing or out-of-order normal trial {path}')
        text=path.read_text()
        d=diagnostics(text,r)
        spare=re.findall(r'^TX TURN min_spare_cycles=(-?\d+)$',text,re.M)
        if spare:
            ticks,=spare
            r['spare']=int(ticks)/240
        if cold:
            require(d['prime']==(i%4 in (1,2)) and d['age']==-1 and
                    (d['primed']>0)==d['prime'],f'wrong reset or prime state {path}')
        elif previous:
            require(d['at']>previous['at'] and d['age']>=0 and d['prime']==previous['prime'],
                    f'reset or mode change {path}')
            # Include any extra DC calls in the non-recorded interval.
            idle=d['count']-previous['count']-previous['cal']-d['did']
            require(idle>=0,'calibration count decreased')
            if idle: print(path.name,'other idle calibrations',idle)
            if previous['did'] or (previous['age']>=0 and not previous['recal_us']):
                anchor = (previous['at']+previous['took'] if previous['did']
                          else previous['at']-previous['age'])
                require(d['at']-d['age']==anchor,'periodic deadline shifted')
        previous=dict(**d,recal_us=r['recal_us'])
        runs.append(dict(**r,**d))
        if cold or d['did'] or d['primed'] or d['cal'] or r['check']!='pass':
            print(path.name,'age',d['age'],'did',d['did'],'primed',d['primed'],'prep us',d['took'],
                  'cal',d['cal'],dict(d['codes']),r['check'])
    require(runs and (not cold or len(runs)%4==0),'incomplete trial set')
    require(len({r['gain'] for r in runs})==1,'mixed gains')
    for prime in (False,True):
        group=[r for r in runs if r['prime']==prime]
        if not group: continue
        print('primed' if prime else 'unprimed',len(group),'runs',
              sum(r['check']=='pass' for r in group),'fixture passes',
              dict(sum((r['codes'] for r in group),Counter())))
        for field in ('rx','reply','tries','errors','rc_after','rc_slots','battery','did','cal'):
            print(field,sum(r[field] for r in group),end=' ')
        print()
        print('matched sync ms',dict(Counter(r['matched_sync_ms'] for r in group)))
        extra=('spare',) if any('spare' in r for r in group) else ()
        for field in ('took','filter','lead','gap','first','applied_ms','post_latency','update_spacing')+extra:
            values=[v for r in group for v in (r[field] if isinstance(r[field],list) else [r[field]])
                    if v is not None]
            if values:
                print(field,'min/median/max',*(round(v,2) for v in (min(values),median(values),max(values))))
    return runs


if __name__=='__main__':
    parser=ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    parser.add_argument('--manifest',type=Path,required=True)
    parser.add_argument('--cold',action='store_true',help='check reset and balanced prime order')
    args=parser.parse_args()
    report(args.directory,args.manifest,args.cold)
