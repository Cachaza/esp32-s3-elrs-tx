"""Run the actual sync probe on synthetic IQ and check generator guards."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from rx_acquire import DETECT

fw=root/'upstream/esp32-s3-elrs-receiver/firmware'


class Search(unittest.TestCase):
    def test_build_modes(self):
        for flag in ('--guard-only','','--seek'):
            with tempfile.TemporaryDirectory() as tmp:
                target=Path(tmp)/'main'
                shutil.copytree(fw/'main',target)
                subprocess.run([sys.executable,str(root/'scripts/rx_trace.py')]+([flag] if flag else []),
                               cwd=tmp,check=True)
                rx=target/'targets/esp32'
                cmd=(rx/'clean_cmd.h').read_text()
                loop=(rx/'elrs_cmd.h').read_text()
                self.assertIn('TXERR outputs disabled',cmd)
                self.assertEqual('TRACE SEEK' in cmd,flag=='--seek')
                self.assertEqual('rx_seek_step' in loop,flag=='--seek')
                if flag=='--seek':
                    self.assertIn('if (!rp->slow && type!=2) got=false;',loop)
                    self.assertNotIn('mem = (int16_t *)SLOW_MEM;', (target/'elrs/elrs_slow.h').read_text())

    def test_probe(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp)/'probe_detect.h').write_text(DETECT)
            exe=Path(tmp)/'seek'
            subprocess.run(['cc','-std=gnu11','-O2','-Wall','-Wextra','-Wno-unused-function',
                            '-I'+tmp,'-I'+str(fw/'main/elrs'),'-Imain','tests/seek.c',
                            'main/link.c','main/wave.c','-lm','-o',exe],cwd=root,check=True)
            subprocess.run([exe],check=True)


if __name__=='__main__':
    unittest.main()
