"""Audit matched crossover experiments and classify RC losses."""
from pathlib import Path
import sys
from analyze import require
from soak_report import audit, fields


def crossover(root, prefix, modes):
    manifest = None
    groups = {}
    for i, setting in enumerate(modes):
        path = root/f'{prefix}{i}.log'
        image = path.with_suffix('.sha256').read_bytes()
        manifest = manifest or image
        require(image==manifest, 'different builds within series')
        host = fields(path.read_text().splitlines()[0])
        require(host==dict(cycles='2',uid='12345679',test='normal'),'unequal trial')
        run = audit(path)
        capture = run['capture']
        require((capture['mode'],capture.get('nap'))==setting and
                capture.get('saved',0)==0 and run['recovery']['recover']==1 and
                run['recovery']['end']==7680,'incorrect crossover setting')
        groups.setdefault(setting,[]).append(run)
    for setting, group in groups.items():
        misses = [r['total']-r['rc'] for r in group]
        print(prefix,setting,'RC misses',misses,sum(misses),'/',sum(r['total'] for r in group),
              'telemetry',sum(r['tlm'] for r in group),'/',sum(r['windows'] for r in group))
    return groups


def main(root):
    adaptive, whole = ('adaptive',None), ('whole',None)
    crossover(root,'policy',[adaptive,whole,whole,adaptive])
    timer, active = ('whole',1), ('whole',0)
    crossover(root,'nap',[timer,active,active,timer])
    image = (root/'nap0.sha256').read_bytes()
    for name in ('miss-adapt','miss-whole','whole-long','whole-repeat'):
        path = root/f'{name}.log'
        snapshot = name.startswith('miss-')
        cycles = 2 if snapshot else 16
        host = fields(path.read_text().splitlines()[0])
        require(host==dict(cycles=str(cycles),uid='12345679',test='normal') and
                path.with_suffix('.sha256').read_bytes()==image,'different run or firmware')
        r = audit(path)
        capture = r['capture']
        require(capture['mode']==('adaptive' if name=='miss-adapt' else 'whole') and
                capture.get('nap')==(None if snapshot else 1) and
                bool(capture['saved'])==snapshot and r['recovery']['recover']==1 and
                r['recovery']['end']==cycles*3840,'incorrect diagnostic setting')
        print(path.stem,'RC',r['rc'],'/',r['total'],'telemetry',r['tlm'],'/',r['windows'],
              'both >=99.9%',r['target'],capture)
        if not snapshot:
            lines = path.read_text().splitlines()
            drops = [fields(line) for line in lines if line.startswith('RX TRACE DROP ')]
            failures = [int(d['slot']) for d in drops if d['stage']=='3']
            print('whole capture failures (slot, phase at 250 Hz)',[(n,n%250) for n in failures])
            short = [int(d['slot']) for d in drops if d['stage']=='5']
            grid = ''.join(l.split()[3] for l in lines if l.startswith('TX GRID '))
            print('short decode misses immediately before a reply',sum(n%16==15 for n in short),
                  '/',len(short),'missed telemetry slots',
                  [16*n for n,v in enumerate(grid,1) if v in '0a'])


if __name__=='__main__':
    main(Path(sys.argv[1]))
