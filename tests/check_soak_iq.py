"""Optional NumPy replay of filtered IQ, including a corrupted capture."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest
import numpy as np

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from soak_iq import main, N, CHIPS, encode
from replay_misses import best_fit, replay


class IQ(unittest.TestCase):
    def test_alignment_scores_are_separate(self):
        # Last possible alignment is correct. The first is stronger but
        # one tone is wrong. The oracle must report both facts.
        word = bytes.fromhex('54000004c0bf6bcd')
        bins = encode(word)[:11]
        response = np.zeros((10*N+2, CHIPS))
        idx = N*np.arange(11)
        response[idx,bins] = 2
        response[0,(bins[0]+1)%CHIPS] = 3
        response[idx+1,bins] = 1
        self.assertEqual(best_fit(response,11,word),
                         dict(reference=-2*N,score=22,min_errors=0,symbols=11))
        self.assertEqual(best_fit(response[:-1],11,word)['min_errors'],1)

    def test_independent_probe(self):
        for name in ('probe','grid-probe','mirror-probe','final-probe'):
            with self.subTest(name=name), redirect_stdout(io.StringIO()):
                main(root/f'docs/evidence/soak/{name}.log')

    def test_failed_decodes(self):
        for name,correct,none in [('miss-whole',3,4),('miss-adapt',2,6)]:
            with self.subTest(name=name), redirect_stdout(io.StringIO()):
                result = replay(root/f'docs/evidence/rc/{name}.log')
                self.assertEqual(result,dict(correct=correct,wrong=0,ambiguous=0,none=none))

    def test_renamed_corruption(self):
        source = root/'docs/evidence/soak/probe.log'
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp)/'renamed.log'
            text = re.sub(r'data=([a-f0-9]+)$',lambda m:'data='+'01'*(len(m[1])//2),
                          source.read_text(),flags=re.M)
            self.assertNotEqual(text,source.read_text())
            target.write_text(text)
            shutil.copyfile(source.with_suffix('.sha256'),target.with_suffix('.sha256'))
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError,'diagnostic mismatch'):
                main(target)


if __name__=='__main__':
    unittest.main()
