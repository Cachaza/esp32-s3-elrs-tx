"""Offline regression tests for the isolated S3 acquisition comparisons."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import tempfile
import sys
import unittest

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from analyze import analyze, band_slots, searchable_hops
from acquisition_report import compare, gap_slots

base=root/'docs/evidence/acquisition'


class Acquisition(unittest.TestCase):
    def trials(self, experiment):
        with redirect_stdout(StringIO()):
            return compare(base/experiment,base/(experiment+'.sha256'),experiment)

    def test_schedule(self):
        uid=0x12345679
        self.assertEqual(gap_slots(uid),80)
        slots=list(band_slots(uid))
        self.assertEqual(len(slots),42)
        self.assertEqual([n for n in slots if n%16==14],
                         [30,62,158,366,430,510,606,670,702,862,878,942])
        for uid in range(0x12345600,0x12345700):
            self.assertEqual(len(list(searchable_hops(uid))),45)
            extras={n for n in band_slots(uid) if n%16!=14}
            schedule=extras|{1,321,641}
            last=0
            switches=[0]*7
            for n in range(1,961):
                if n%16==0 or n in schedule: continue
                self.assertLessEqual(n-last,3)
                last=n
                i=(n+(n//8)%2)%8
                if i<7:
                    self.assertLessEqual(n-switches[i],16)
                    switches[i]=n

    def test_initial_schedule(self):
        runs=self.trials('band')
        self.assertEqual(len(runs),12)
        for group,counts in (([r for r in runs if r['arm']],(214,271,54)),
                             ([r for r in runs if not r['arm']],(159,160,0))):
            self.assertEqual(tuple(sum(r[k] for r in group) for k in ('tries','windows','before_plan')),counts)
        # 005 matched a sync that supplied the initial lock. Its first
        # tracked sync alone would overstate acquisition time by 208 ms.
        self.assertEqual((runs[5]['matched_sync_ms'],runs[5]['sync_ms']),(1028,1236))

    def test_retention(self):
        runs=self.trials('phase')
        for arm,early,resets in ((False,8,15),(True,12,0)):
            group=[r for r in runs if r['arm']==arm]
            self.assertEqual(len(group),12)
            self.assertEqual(sum(r['applied_ms']<=1300 for r in group),early)
            self.assertEqual(sum(r['resets'] for r in group),resets)

    def test_reply_planning(self):
        runs=self.trials('combined')
        self.assertEqual(runs[5]['check'],'stale channel sample')
        for arm,counts in ((False,(227,237,240,0)),(True,(279,289,290,0))):
            group=[r for r in runs if r['arm']==arm]
            self.assertEqual(tuple(sum(r[k] for r in group)
                for k in ('reply','tries','windows','before_plan')),counts)

    def test_no_lock_and_wrong_index(self):
        with self.assertRaisesRegex(ValueError,'wrong acquisition hop'):
            analyze(base/'revised/004.log',base/'revised.sha256')
        runs=self.trials('revised')
        self.assertEqual(runs[4]['unmapped'],4)
        lost=runs[10]
        self.assertEqual((lost['rx'],lost['reply'],lost['resets'],lost['applied_ms']),(0,0,4,None))
        self.assertNotEqual(lost['check'],'pass')

    def test_receiver_resets(self):
        runs=self.trials('reset')
        self.assertTrue(all(r['age']==-1 and r['primed']>0 for r in runs))
        self.assertEqual([i for i,r in enumerate(runs) if r['applied_ms']>1300],[10])

    def test_bad_limit(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)
            for i in range(4):
                name=f'{i:03d}.log'
                (directory/name).write_bytes((base/'phase'/name).read_bytes())
            path=directory/'001.log'
            original=path.read_text()
            for bad in (original.replace('TXACQ 80','TXACQ 8'),
                        original.replace('RX TXACQ 8 1 TXOK acq','')):
                self.assertNotEqual(bad,original)
                path.write_text(bad)
                with redirect_stdout(StringIO()),self.assertRaisesRegex(ValueError,'phase selection'):
                    compare(directory,base/'phase.sha256','phase')

    def test_invalid_schedule(self):
        original=(base/'band/002.log').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'modified.log'
            for change in (original.replace('startup band','startup normal'),
                           original.replace('STARTUP extra=2','STARTUP extra=3')):
                self.assertNotEqual(change,original)
                p.write_text(change)
                with self.assertRaises(ValueError):
                    analyze(p,base/'band.sha256')


if __name__=='__main__':
    unittest.main()
