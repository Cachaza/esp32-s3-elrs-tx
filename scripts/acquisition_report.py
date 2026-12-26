"""Audit matched pairs of prepared 4.x acquisition runs without opening ports."""
from argparse import ArgumentParser
from collections import Counter
from pathlib import Path
from statistics import median
from analyze import analyze, require
from maintenance_report import diagnostics

# 1.28 s until slot 321 plus 20 ms for a channel update. The earlier
# successful first updates clustered around 1,288 ms (docs/startup.md).
TARGET_MS = 1300


def compare(directory, manifest, experiment='band'):
    paths=sorted(directory.glob('*.log'))
    require(paths and len(paths)%4==0,'expected complete ABBA blocks')
    results=[]
    for i,path in enumerate(paths):
        text=path.read_text()
        r=analyze(path,manifest)
        arm=i%4 in (1,2)
        require(path.name==f'{i:03d}.log' and r['extra']==(2 if arm and experiment=='band' else 0)
                and r['recal_us'] is not None, f'unexpected schedule or order {path}')
        phase=[l for l in text.splitlines() if l.startswith('RX TXACQ ')]
        if experiment=='phase':
            request='RX TXACQ '+('80' if arm else '8')+' 1 TXOK acq'
            require(phase==[request,'RX TXACQ 8 1 TXOK acq'] and
                    text.index(request)<text.index('RX TRACE START ') and
                    text.rstrip().endswith(phase[-1]),f'phase selection or restoration {path}')
        else:
            require(not phase,f'unexpected phase selection {path}')
        d=diagnostics(text,r)
        require(d['prime'] and r['gain']==32 and (not results or d['at']>results[-1]['at']),
                f'wrong preparation, gain or RX reset {path}')
        results.append(dict(**r,**d,arm=arm))
        print(path.name,experiment if arm else 'normal','tracking',r['first'],'sync',r['matched_sync_ms'],
              'applied',round(r['applied_ms'],2) if r['applied_ms'] is not None else 'none',
              'prep cal',d['did'],'window cal',d['cal'],r['check'])
    for arm in (False,True):
        group=[r for r in results if r['arm']==arm]
        applied=[r['applied_ms'] for r in group if r['applied_ms'] is not None]
        print(experiment if arm else 'normal',len(group),'runs',len(applied),'with updates',
              sum(t<=TARGET_MS for t in applied),'by',TARGET_MS,'ms',
              sum(r['check']=='pass' for r in group),'fixture passes')
        print('matched sync ms',dict(Counter(r['matched_sync_ms'] for r in group)))
        for key in ('first','applied_ms','post_latency','gap'):
            values=[v for r in group for v in (r[key] if isinstance(r[key],list) else [r[key]]) if v is not None]
            if values:
                print(key,'observed min/median/max',*(round(v,2) for v in (min(values),median(values),max(values))))
        print(' '.join(f'{k}={sum(r[k] for r in group)}'
                       for k in ('rx','rc_after','rc_slots','reply','tries','errors','battery','cal')))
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
    parser.add_argument('--experiment',choices=('band','phase'),default='band')
    args=parser.parse_args()
    compare(args.directory,args.manifest,args.experiment)
