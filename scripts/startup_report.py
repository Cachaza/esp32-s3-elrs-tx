"""Summarize paired normal/early 4.x trials. No hardware access."""
from argparse import ArgumentParser
from pathlib import Path
from statistics import median
from analyze import analyze, require


def compare(paths, manifest, quarantine=False):
    require(paths and len(paths)%4==0, 'expected complete normal/early/early/normal blocks')
    results=[]
    for i,path in enumerate(paths):
        r=analyze(path,manifest,quarantine)
        require(path.name==f'{i:03d}.log' and r['extra']==(i%4 in (1,2))
                and r['recal_us'] is not None, f'incomplete or out-of-order trial {path}')
        results.append(r)
        if r['check']!='pass' or r['applied_ms'] is None:
            print(path.name,'fixture:',r['check'],'first update ms:',round(r['applied_ms'],2) if r['applied_ms'] else None)
        if r['recal_us']:
            print(path.name,'periodic recalibration us',r['recal_us'],
                  'estimated scheduled span',r['recal_span'],'overlapping RC decodes',r['recal_slots'],
                  'max missing uplinks',r['gap'],
                  'max parser-to-decode us',round(max(r['post_latency'],default=0),1))
    require(len({r['gain'] for r in results})==1, 'mixed receive gains')
    # Pair adjacent runs. In every second pair early went first.
    pairs=[sorted(results[i:i+2],key=lambda r:r['extra']) for i in range(0,len(results),2)]
    diffs=[]
    for k,label in enumerate(('normal','early')):
        runs=[pair[k] for pair in pairs]
        acquired=[r for r in runs if r['applied_ms'] is not None]
        print(label,'updates observed',len(acquired),'of',len(runs))
        if acquired:
            for name,values in (
                    ('first tracked slot ms',[r['first'] for r in acquired]),
                    ('first application update ms',[r['applied_ms'] for r in acquired]),
                    ('tracking to update ms',[r['applied_ms']-r['first'] for r in acquired])):
                print(name,'min/median/max',*(round(v,2) for v in (min(values),median(values),max(values))))
        for field in ('rx','unmapped','rc_after','rc_slots','reply','tries','errors','battery'):
            print(field,sum(r[field] for r in runs),end=' ')
        print()
    for normal,early in pairs:
        if None not in (normal['applied_ms'],early['applied_ms']):
            diffs.append(normal['applied_ms']-early['applied_ms'])
    if diffs:
        print('normal minus early ms by complete pair:',[round(v,2) for v in diffs])
        print('median paired difference ms',round(median(diffs),2),
              'early sooner',sum(v>0 for v in diffs),'of',len(diffs),'complete pairs')


if __name__=='__main__':
    parser=ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    parser.add_argument('--manifest',type=Path,required=True)
    parser.add_argument('--quarantine',action='store_true',
                        help='report and exclude invalid leading hops after CRC and nonce checks')
    args=parser.parse_args()
    compare(sorted(args.directory.glob('*.log')),args.manifest,args.quarantine)
