"""Reject damaged loss records, confounded pairs and unsafe retries."""
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest
from unittest.mock import Mock

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from rc_report import crossover
from soak import request
from soak_report import audit

logs = root/'docs/evidence/rc'


class Loss(unittest.TestCase):
    def mutate(self,name,pattern,replacement,reason):
        source = logs/f'{name}.log'
        text = source.read_text()
        changed = re.sub(pattern,replacement,text,count=1,flags=re.M)
        self.assertNotEqual(text,changed)
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp)/source.name
            target.write_text(changed)
            shutil.copyfile(source.with_suffix('.sha256'),target.with_suffix('.sha256'))
            with self.assertRaisesRegex(ValueError,reason):
                audit(target)

    def test_bad_evidence(self):
        for args in [
            ('policy1','TXREST 7 100 0','TXREST 7 100 1','ineffective capture setting'),
            ('nap1','slept_ms=0','slept_ms=3','nap commands'),
            ('nap0','capture=whole','capture=adaptive','capture policy'),
            ('nap0',r'^(RX TXNAP .*\n)(RX TRACE START .*\n)',r'\2\1','bracket the recording'),
            ('nap0','^RX TRACE DROP 2 .*\\n','','missing drop rows'),
            ('nap0','slot=17 stage=5','slot=17 stage=7','drop slot or stage'),
            ('nap0','whole=217 half=20','whole=217 half=19','capture page totals'),
            ('nap0','loss=1 ','','missing diagnostic tag'),
            ('miss-whole','saved=7','saved=6','loss IQ count'),
            ('miss-whole','TRACE SAMPLES 0 24 ','TRACE SAMPLES 0 48 ','miss IQ offset'),
            ('miss-whole','slot=17 n=1653','slot=18 n=1653','wrong or missing failed decode'),
            ('miss-whole',r'^(RX TRACE SAMPLES 0 24 .*\n)','','miss IQ offset'),
            ('miss-whole','slot=17 stage=5','slot=17 stage=0','capture page totals'),
        ]:
            with self.subTest(pattern=args[1]):
                self.mutate(*args)

    def test_wrong_order(self):
        with self.assertRaisesRegex(ValueError,'incorrect crossover setting'):
            crossover(logs,'policy',[('whole',None)]*4)

    def test_only_readbacks_retry(self):
        for cmd in ('TRACE PAGE 0','TRACE DROP 2','TRACE MISS 0','TRACE SAMPLES 1 24'):
            port = Mock()
            port.readline.side_effect = [b'',b'TXS response']
            self.assertEqual(request(port,cmd,Mock()),'TXS response')
            self.assertEqual(port.write.call_count,2)
            port.reset_input_buffer.assert_called_once()
        for cmd in ('TXON','TXOFF','TRACE START','TRACE LOSSIQ','TXNAP 0','TXREST 7 100 0'):
            port = Mock()
            port.readline.return_value = b''
            self.assertEqual(request(port,cmd,Mock()),'')
            port.write.assert_called_once_with((cmd+'\n').encode())


if __name__=='__main__':
    unittest.main()
