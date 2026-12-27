"""Optional NumPy replay of filtered IQ, including a corrupted capture."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from soak_iq import main


class IQ(unittest.TestCase):
    def test_independent_probe(self):
        for name in ('probe','grid-probe','mirror-probe','final-probe'):
            with self.subTest(name=name), redirect_stdout(io.StringIO()):
                main(root/f'docs/evidence/soak/{name}.log')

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
