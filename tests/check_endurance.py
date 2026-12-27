"""Corrupt individual records without relying on the archive checksum."""
from pathlib import Path
import re
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from endurance_report import audit
from analyze import CYCLE, verify_payload


class Endurance(unittest.TestCase):
    def test_exact_period(self):
        self.assertEqual(sorted(CYCLE.values()),[i for i in range(1,3841) if i%16])
        self.assertEqual(CYCLE[(3841%256,3841//4%240)],1)

    def test_instrumented(self):
        original = root/'docs/evidence/endurance/guard/1/12345679-reset.log'
        text = original.read_text()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/original.name
            path.with_suffix('.sha256').write_bytes(original.with_suffix('.sha256').read_bytes())
            proof = re.search(r'^TX INPUT 1 (\w+)',text,re.M)[1]
            record = re.search(r'^RX TRACE 4 TXS (\w+)',text,re.M)[1]
            for old,new,reason in (
                    (proof,proof[:4]+format(int(proof[4],16)^1,'x')+proof[5:],'TX input mismatch'),
                    ('TX INPUT 1 ','TX INPUT 2 ','input offset'),
                    ('blocked=0','blocked=1','fixture guard rejected'),
                    (record,record[:-4]+'ff00','decode tag')):
                with self.subTest(field=old):
                    self.assertIn(old,text)
                    path.write_text(text.replace(old,new,1))
                    with self.assertRaisesRegex(ValueError,reason):
                        audit(path)

    def test_guardrails(self):
        original = root/'docs/evidence/endurance/12345679.log'
        text = original.read_text()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/original.name
            manifest = path.with_suffix('.sha256')
            good = original.with_suffix('.sha256').read_text()
            manifest.write_text(good)
            path.write_text(text)
            self.assertEqual(audit(path)['rc_slots'], 3588)
            # Locate two real packets beyond the first 960 slots.
            a,b = re.search(r'^RX TRACE 1800 TXS (\w+) (\w+)',text,re.M).groups()
            for shift in (4000, 1000000):
                def shift_packet(m):
                    return ''.join(f'{(int(m[0][i:i+8],16)+shift)%2**32:08x}' for i in (0,8))+m[0][16:]
                prefix, suffix = text.split('RX TRACE 1800 TXS ')
                path.write_text(prefix+'RX TRACE 1800 TXS '+re.sub(r'\b[0-9a-f]{36}\b',shift_packet,suffix))
                with self.assertRaisesRegex(ValueError,'timestamp contradicts'):
                    audit(path)
            for old,new in (('TX CYCLE uid=12345679','TX CYCLE uid=12345678'),
                            ('RX TRACE CODES 2','RX TRACE CODES 1'),
                            ('TXS chunk=3 codes=Q0','TXS chunk=3 codes='),
                            ('RX TXSER? TXERR outputs disabled',''),
                            ('RX TRACE SEARCH','RX TRACE UNKNOWN'),
                            ('RX ACTIVE TXS heat temp=53','RX ACTIVE TXS heat temp=60'),
                            ('RX TRACE REPLIES TXS cal=0','RX TRACE REPLIES TXS cal=1'),
                            ('TX AGE 3825','TX AGE 3841'),
                            (a+' '+b,b+' '+a),
                            (b, a[:8]+b[8:]),
                            (a, a[:-1]+format(int(a[-1],16)^1,'x'))):
                with self.subTest(field=old):
                    self.assertIn(old,text)
                    path.write_text(text.replace(old,new,1))
                    with self.assertRaises((ValueError,RuntimeError)):
                        audit(path)
            path.write_text(text)
            manifest.write_text((original.parent/'12345678.sha256').read_text())
            with self.assertRaisesRegex(ValueError,'ELF mismatch'):
                audit(path)
            raw = bytes.fromhex(a)
            slot = CYCLE[raw[8],raw[9]]
            verify_payload(raw[10:],slot,True,set(range(1,3841,320)),0x12345679)
            with self.assertRaisesRegex(ValueError,'CRC mismatch'):
                verify_payload(raw[10:],slot,True,set(range(1,3841,320)),0x12345678)


if __name__=='__main__':
    unittest.main()
