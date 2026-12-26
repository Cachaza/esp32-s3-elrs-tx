"""Mutation checks against actual, unedited board captures. No serial access."""
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from soak_report import audit
from soak_pll import simulate


class Replay(unittest.TestCase):
    def mutate(self, name, pattern, replacement, error):
        source = root/'docs/evidence/soak'/f'{name}.log'
        text = source.read_text()
        changed, count = re.subn(pattern,replacement,text,count=1,flags=re.M)
        self.assertEqual(count,1)
        self.assertNotEqual(text,changed)
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp)/source.name
            target.write_text(changed)
            shutil.copyfile(source.with_suffix('.sha256'),target.with_suffix('.sha256'))
            with self.assertRaisesRegex(ValueError,error):
                audit(target)

    def test_delivery(self):
        for pattern, replacement, error in [
            ('digest=[a-f0-9]+','digest=00000000','payload page'),
            ('mask=f','mask=7','payload page'),
            ('TX PROOF 0 [0-9a-f]+','TX PROOF 0 deadbeef','payload page'),
            ('TX PROOF 1 ','TX PROOF 2 ','TX page order'),
            ('^RX TRACE PAGE 1 .*\n','','missing pages'),
            ('event=2908','event=2909','incident'),
            ('TXS iq=24 ','TXS iq=48 ','IQ offset'),
            ('^RX TRACE MON .*\n','','lease'),
            ('synclocks=1','synclocks=2','lost lock'),
            ('blocked=0','blocked=1','monitor'),
            ('temp=53','temp=60','thermal stop'),
            ('trips=1','trips=0','failsafe'),
            ('TXOFF TXOK off','TXOFF TXERR','shutdown'),
            ('frames=3600','frames=3599','schedule'),
            ('sent=3072','sent=3000','fixture cadence'),
            ('captures=240','captures=239','telemetry'),
        ]:
            with self.subTest(pattern=pattern):
                self.mutate('probe',pattern,replacement,error)

    def test_pll(self):
        baseline = audit(root/'docs/evidence/soak/long.log')
        self.assertFalse(baseline['target'])
        self.assertEqual(baseline['pll']['full_attempts'],
                         [n//16 for n in simulate(0x12345679,61440,0)[0]])
        self.assertEqual(len(baseline['pll']['full_attempts']),13)
        self.assertTrue(simulate(0x12345679,61440,1)[0])
        for uid in (0x12345679,0x12345678,0x8172d36e,0x25a91c41,0x12345634,0x123456cb):
            self.assertEqual(simulate(uid,61440,2)[0],[])

    def test_grid(self):
        self.mutate('grid-probe','GRID 0 1','GRID 0 0','grid accounting')
        self.mutate('grid-probe','GRID 60 ','GRID 61 ','grid order')
        self.mutate('grid-probe','valid=238 stats=202','valid=1 stats=1','telemetry')

    def test_host_loss(self):
        self.mutate('lease','rc=-116','rc=0','schedule')
        self.mutate('lease','renewals=0','renewals=1','lease')


if __name__=='__main__':
    unittest.main()
