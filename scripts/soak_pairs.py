"""Reproduce the two paired timing comparisons. No hardware needed."""
from collections import defaultdict
from pathlib import Path
import sys

from analyze import require
from soak_report import audit, fields


def compare(directory, prefix, uid, order):
    results = defaultdict(list)
    manifest = None
    for i, setting in enumerate(order):
        path = directory/f'{prefix}{i}.log'
        current = path.with_suffix('.sha256').read_bytes()
        manifest = manifest or current
        require(current==manifest, 'image changed within paired runs')
        header = fields(path.read_text().splitlines()[0])
        require(header==dict(uid=uid,cycles='1',test='normal'), 'unmatched pair')
        run = audit(path)
        r = run['recovery']
        require(r['recover']==setting and r['end']==3840, 'incorrect recovery order or interval')
        results[setting].append(run)
    for setting in (0,1):
        group = results[setting]
        print(uid, 'recovery',setting,
              'after-reply RC losses',sum(dict(r['losses']).get(1,0) for r in group),
              '/', sum(r['windows']-r['windows']//20 for r in group),
              'all RC losses',sum(r['total']-r['rc'] for r in group),
              '/',sum(r['total'] for r in group),
              'telemetry',sum(r['tlm'] for r in group),'/',sum(r['windows'] for r in group),
              {k:sum(r['recovery'][k] for r in group)
               for k in ('planned','posts','whole','fallback','demoted','skipped')})


if __name__=='__main__':
    directory = Path(sys.argv[1])
    compare(directory,'pair','12345679',(0,1,1,0))
    compare(directory,'even','12345678',(1,0,0,1))
