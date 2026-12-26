"""Regression cases for evidence and cleanup. No serial ports opened."""
from pathlib import Path
import hashlib
import tempfile
from contextlib import redirect_stdout
from io import StringIO
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
from analyze import analyze
from bench4 import shutdown, validate
from check_log import check

logs = Path(__file__).resolve().parents[1]/'docs/evidence'


class Validation(unittest.TestCase):
    def test_archive(self):
        base=logs/'validation'
        # Check the measured set, including failed runs, before reporting totals.
        recorded={name:digest for digest,name in
                  (line.split() for line in (base/'SHA256SUMS').read_text().splitlines())}
        observed={p.relative_to(base).as_posix():hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in base.rglob('*.log')}
        self.assertEqual(observed,recorded)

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
