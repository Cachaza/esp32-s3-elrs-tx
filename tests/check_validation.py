"""Regression cases for evidence and cleanup. No serial ports opened."""
from pathlib import Path
import hashlib
import tempfile
from contextlib import redirect_stdout
from io import StringIO
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
from analyze import analyze, first_update, overlaps
from bench4 import shutdown, validate
from check_log import check
from maintenance_report import report

logs = Path(__file__).resolve().parents[1]/'docs/evidence'


class Validation(unittest.TestCase):
    def test_idle_service(self):
        def prep(age, did, stale=0, primed=0):
            return f'TXS at=310000000 age={age} did={did} took=10 count=2 primed={primed} stale={stale}'
        for reply in (prep(-1,0),prep(293999999,0),prep(294000000,1),prep(10,1,1)):
            validate('TRACE PREP',reply)
        validate('TRACE PRIME',prep(-1,0,primed=47))
        for reply in (prep(294000000,0),prep(10,1),prep(10,0,1),prep(-1,0,primed=47),'TXERR busy'):
            with self.assertRaises(RuntimeError):
                validate('TRACE PREP',reply)
        for bad in ('n=61 codes='+'Q0'*61,'n=2 codes=F4','n=1 codes=Qd'):
            with self.assertRaises(RuntimeError):
                validate('TRACE REPLIES','TXS cal=0 '+bad)

    def test_reply_diagnostics(self):
        path=logs/'maintenance/control/000.log'
        original=path.read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            for bad in (original.replace(' cal=0 ',' cal=3 '),original.replace('F4','Q0',1),
                        original.replace('n=40 codes=','n=39 codes=')):
                self.assertNotEqual(bad,original)
                p.write_text(bad)
                with self.assertRaises(ValueError), redirect_stdout(StringIO()):
                    check(p,'fixture')

    def test_archive(self):
        for base in (logs/'validation',logs/'startup',logs/'maintenance',logs/'acquisition'):
            self.check_archive(base)

    def test_maintenance(self):
        base=logs/'maintenance'
        with redirect_stdout(StringIO()):
            runs=report(base/'runs',base/'runs.sha256')
            cold=report(base/'cold',base/'cold.sha256',cold=True)
            simd=report(base/'simd',base/'simd.sha256')
            resets=report(base/'tx-reset',base/'simd.sha256')
        self.assertEqual(len(runs),29)
        self.assertEqual([i for i,r in enumerate(runs) if r['did']],[27])
        self.assertEqual(runs[27]['took'],20339)
        self.assertEqual(sum(r['cal'] for r in runs),0)
        self.assertEqual(sum(r['check']=='pass' for r in runs),18)
        self.assertEqual((runs[19]['rx'],runs[19]['applied_ms'],runs[19]['tries']),(199,None,0))
        for prime,decoded,errors in [(False,140,16),(True,159,0)]:
            group=[r for r in cold if r['prime']==prime]
            self.assertEqual(tuple(sum(r[k] for r in group) for k in ('reply','tries','errors')),
                             (decoded,160,errors))
        self.assertEqual(len(simd),8)
        self.assertEqual(len(resets),4)
        self.assertTrue(all(0<r['filter']<=400 and r['spare']>0 for r in simd+resets))
        self.assertEqual(sum(r['codes']['Q7'] for r in resets),1)
        probe=(base/'mixcheck.log').read_text()
        self.assertIn('MIXOK cases=2056 outputs=65792 pie=1',probe)
        self.assertIn('elf='+(base/'simd.sha256').read_text().splitlines()[1].split()[0],probe)

    def check_archive(self,base):
        # Check the measured set, including failed runs, before reporting totals.
        recorded={name:digest for digest,name in
                  (line.split() for line in (base/'SHA256SUMS').read_text().splitlines())}
        observed={p.relative_to(base).as_posix():hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in base.rglob('*.log')}
        self.assertEqual(observed,recorded)

    def test_recalibration(self):
        for delta in (0,2**32-12):
            def check_span(a,b):
                return overlaps(*[(v+delta)%(2**32) for v in (10,20,a,b)])
            for a,b in [(5,11),(19,30),(1,25),(11,19)]:
                self.assertTrue(check_span(a,b))
            self.assertFalse(check_span(2,10))
            self.assertFalse(check_span(20,25))
        r=analyze(logs/'startup/pairs/027.log',logs/'startup/firmware.sha256')
        self.assertEqual((r['recal_us'],r['recal_slots'],r['recal_span']), (18103,[335],(336,341)))

    def test_first_update(self):
        # Trace begins at RC slot 6. The sync at 5 first gave lock and
        # therefore has no record. Both receiver timestamps cross 32-bit wrap.
        packets=[(2000,5000,6,1,bytes(8))]
        info=dict(first=1,applied=5001,sync=2**32-2000)
        sync,ms=first_update(packets,info,{1,5,321,641})
        self.assertEqual(sync,5)
        self.assertAlmostEqual(ms,24.26131,places=4)
        self.assertEqual(first_update([],dict(first=0,applied=0,sync=0),{1}), (None,None))
        for bad in [dict(first=2),dict(applied=4999),dict(sync=2000)]:
            with self.assertRaises(ValueError):
                first_update(packets,{**info,**bad},{1,5})

    def test_startup(self):
        base=logs/'startup'
        manifest=base/'firmware.sha256'
        for index,extra in [(0,0),(1,1)]:
            r=analyze(base/f'pairs/{index:03d}.log',manifest)
            self.assertEqual(r['extra'],extra)
            self.assertGreater(r['applied_ms'],r['sync_ms'])
            self.assertEqual(len(r['post_latency']),r['rc_after'])
        late=analyze(base/'pairs/014.log',manifest)
        self.assertEqual(late['check'],'stale channel sample')
        self.assertGreater(late['applied_ms'],2560)
        locked=analyze(base/'pairs/021.log',manifest)
        self.assertIsNone(locked['sync_ms'])
        self.assertEqual(locked['matched_sync_ms'],2560)
        self.assertEqual(locked['rc_after'],294)
        original=(base/'pairs/001.log').read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            for bad in [original.replace('startup early','startup normal'),
                        original.replace('startup early','startup normal').replace('extra=1','extra=0'),
                        original.replace('first=31 ','first=32 '),
                        original.replace('sync=27375850','sync=27375851')]:
                self.assertNotEqual(bad,original)
                p.write_text(bad)
                with self.assertRaises(ValueError):
                    analyze(p,manifest)

    def test_bad_reply(self):
        for command,reply in [('TXOFF','TXOK on'),('TXDEMO 0','TXOK off'),('TXHEAT?','TXS heat on=1')]:
            with self.assertRaises(RuntimeError):
                validate(command,reply)

    def test_cleanup(self):
        class Fake:
            def reset_input_buffer(self):
                pass
        calls = []
        def delayed(cmd):
            calls.append(cmd)
            return validate(cmd,'TXOK on')
        with self.assertRaisesRegex(RuntimeError,'reset both'):
            shutdown(Fake(),delayed,True)
        self.assertEqual(calls,['TXOFF','TXDEMO 0','TXHEAT?'])

    def test_fixture(self):
        original=(logs/'fixture4.log').read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            for bad in [original.replace('988 1500 1000 1508','988 2012 1000 1508'),
                        original.replace('1000 1508 1508','1000 1508 988'),
                        original.replace('TXOFF TXOK off','TXOFF TXOK on'),
                        original.replace('valid=5801','valid=4975').replace('valid=40 ','valid=1 ')]:
                self.assertNotEqual(bad,original)
                p.write_text(bad)
                with self.assertRaises(ValueError), redirect_stdout(StringIO()):
                    check(p,'fixture')

    def test_acquisition(self):
        path = logs/'validation/repeat/037.log'
        with self.assertRaisesRegex(ValueError,'wrong acquisition hop'):
            analyze(path)
        with redirect_stdout(StringIO()):
            data = analyze(path,quarantine=True)
        self.assertEqual((data['unmapped'],data['rx']),(5,552))

    def test_identity(self):
        original=(logs/'validation/gains/000.log').read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            p.write_text(original.replace('cac9d6583','000000000'))
            with self.assertRaisesRegex(ValueError,'ELF mismatch'):
                analyze(p,logs/'validation/binaries.sha256')

    def test_current_fixture(self):
        path = logs/'validation/final.log'
        manifest = logs/'validation/instrumented.sha256'
        self.assertEqual(analyze(path,manifest)['check'],'pass')
        original=path.read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            for bad in [original.replace('updates=71 ','updates=0 '),
                        original.replace('age_ms=8 ','age_ms=17 '),
                        original.replace('cutoff_ms=502','cutoff_ms=0'),
                        original.replace('trips=1','trips=0')]:
                self.assertNotEqual(bad,original)
                p.write_text(bad)
                with self.assertRaises(ValueError), redirect_stdout(StringIO()):
                    check(p,'fixture')
            p.write_text(original.replace('elf=9adca','elf=00000'))
            with self.assertRaisesRegex(ValueError,'ELF mismatch'):
                analyze(p,manifest)

    def test_pin_guard(self):
        original=(logs/'validation/guard/000.log').read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'changes.log'
            for command in ('TXOUT?', 'TXSER?'):
                p.write_text(original.replace(command+' TXERR outputs disabled',command+' TXOK'))
                with self.assertRaisesRegex(ValueError,'pin guard'), redirect_stdout(StringIO()):
                    check(p,'fixture')

    def test_trace(self):
        good=logs/'validation/gains/000.log'
        self.assertEqual(analyze(good)['rx'],838)
        original=good.read_text()
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'truncated.log'
            for bad in [original[:original.rfind('RX TRACE ')],
                        original.replace('000004c0bf','000004c0be'),
                        original.replace('TX AGE 1 ','TX AGE 2 ')]:
                p.write_text(bad)
                with self.assertRaises(ValueError):
                    analyze(p)


if __name__ == '__main__':
    unittest.main()
