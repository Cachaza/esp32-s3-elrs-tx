"""Simulate terminal interruption and serial faults without opening a device."""
from contextlib import redirect_stderr
from io import StringIO
from pathlib import Path
from shutil import copyfile
from types import SimpleNamespace
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

scripts=Path(__file__).resolve().parents[1]/'scripts'
sys.path.insert(0,str(scripts))
from bench4 import finish, dump_trace, validate


class Cleanup(unittest.TestCase):
    def test_abort(self):
        for result in (b'',b'RESULT tx=1 rc=-140 frames=225',b'RESULT tx=1 rc=0 frames=3600',
                       b'RESULT tx=1 rc=0 frames=20'):
            events=[]
            tx=Mock(timeout=.2)
            tx.write.side_effect=lambda data: events.append(data)
            tx.readline.side_effect=lambda: events.append('read') or result
            with patch('bench4.time.monotonic',side_effect=[0,1,7]):
                def cleanup():
                    finish(Mock(),events.append,True,lambda:events.append('dump'),abort=(tx,Mock()))
                if not result or result.endswith(b'=20'):
                    with self.assertRaisesRegex(RuntimeError,'TX stop unconfirmed'):
                        cleanup()
                else:
                    cleanup()
            self.assertEqual(events,[b'!','TXOFF','TXDEMO 0','TXHEAT?','read','dump'])

    def test_abort_at_soak_sample_deadline(self):
        tx=Mock(timeout=.001)  # shortest read in the soak monitor
        # Model a USB delivery gap of 8 ms after the first 16 bytes.
        result=b'RESULT tx=1 rc=-140 frames=225\n'
        tx.readline.side_effect=lambda: result if tx.timeout>=.008 else result[:16]
        log=Mock()
        finish(Mock(),Mock(),True,None,abort=(tx,log))
        tx.write.assert_called_once_with(b'!')
        log.assert_called_once_with('TX',result.decode().strip())

    def test_bad_shutdown(self):
        for bad_summary in (False,True):
            calls=[]
            def ask(cmd):
                calls.append(cmd)
                return validate(cmd,{'TXOFF':'TXOK off','TXDEMO 0':'TXOK demo=0',
                    'TXHEAT?':'corrupt','TRACE STOP':'TXS records=1',
                    'TRACE 0':'TXS '+'a'*36,'TRACE STATE':'TXS updates=1 age_ms=550 lost=1 trips=1 cutoff_ms=504',
                    'TRACE REPLIES':'corrupt' if bad_summary else 'TXS cal=0 n=0 codes='}[cmd])
            rx=Mock()
            args=SimpleNamespace(startup=None,maintenance=True)
            with self.assertRaisesRegex(RuntimeError,'Shutdown unconfirmed'), \
                    patch('bench4.time.sleep'), redirect_stderr(StringIO()):
                finish(rx,ask,True,lambda:dump_trace(rx,ask,args))
            self.assertEqual(calls,['TXOFF','TXDEMO 0','TXHEAT?','TRACE STOP','TRACE 0','TRACE STATE','TRACE REPLIES'])

    def test_restore(self):
        for fault in ('shutdown','dump','restore',None):
            rx=Mock()
            events=[]
            def action(what):
                events.append(what)
                if what==fault:
                    raise RuntimeError(what)
            def ask(cmd):
                self.assertEqual(cmd,'TXACQ 8 1')
                rx.reset_input_buffer.assert_called_once_with()
                action('restore')
            with patch('bench4.shutdown',side_effect=lambda *_:action('shutdown')):
                def cleanup():
                    finish(rx,ask,True,lambda:action('dump'),restore=True)
                if fault:
                    with self.assertRaisesRegex(RuntimeError,fault):
                        cleanup()
                else:
                    cleanup()
            self.assertEqual(events,['shutdown','dump','restore'])

    @unittest.skipIf(sys.platform=='win32','POSIX foreground process group')
    def test_interrupt(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            copyfile(scripts/'series.py',root/'series.py')
            # Give the child its own process group with the parent runner.
            # The real post-burst timeout observation alone takes 510 ms.
            (root/'bench4.py').write_text("""
import os, signal, time
from pathlib import Path
try:
    os.killpg(os.getpgrp(), signal.SIGINT)
finally:
    time.sleep(.510)
    Path('finished').write_text('drained')
""")
            p=subprocess.run([sys.executable,'series.py','--tx','fake','--rx','fake',
                '--shielded-no-actuators','--stop-c','60','--gains','32','32','--out','raw'],
                cwd=root,start_new_session=True,capture_output=True,text=True)
            self.assertNotEqual(p.returncode,0)
            self.assertIn('Series interrupted',p.stderr)
            self.assertTrue((root/'finished').exists())


if __name__=='__main__':
    unittest.main()
