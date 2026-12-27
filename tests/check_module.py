"""Offline checks for the dedicated handset build."""
import ast
from pathlib import Path
import hashlib
import sys
import unittest
from unittest.mock import Mock

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
from module_check import confirm_abort, verify
from module_uid import suffix


class Module(unittest.TestCase):
    def test_abort(self):
        tx=Mock(timeout=1)
        for marker in (b'LOCKED\n',b'DONE\n'):
            tx.readline.side_effect=[b'STOP rc=-140\n',marker]
            confirm_abort(tx,Mock())
        tx.readline.side_effect=[b'STOP rc=-140\n',b'']
        with self.assertRaisesRegex(RuntimeError,'TX stop unconfirmed'):
            confirm_abort(tx,Mock())

    def test_pico(self):
        from pico_crsf import frame
        # Feed both generated channel endpoints to the actual desktop parser.
        import subprocess
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'crsf'
            subprocess.run(['cc','-Imain','main/link.c','-x','c','-','-o',exe],check=True,
                cwd=root,text=True,input="""
#include "link.h"
#include <stdio.h>
int main(void) {
    parser_t p={0};
    rc_t rc;
    for (int c; (c=getchar())!=EOF; )
        if (crsf_push(&p,c,&rc))
            for (int i=0;i<16;++i) printf("%u ",rc.ch[i]);
}
""")
            data=frame(172)+frame(172)[:-1]+bytes([frame(172)[-1]^1])+frame(1811)
            actual=subprocess.check_output([exe],input=data)
            expected=[[x,992,172,992,172]+[992]*11 for x in (172,1811)]
            self.assertEqual(list(map(int,actual.split())),expected[0]+expected[1])

    def test_uid(self):
        self.assertEqual(suffix('1,2,18,52,86,121'),'12345679')
        self.assertEqual(suffix('1,2,3,4'),'01020304')
        with self.assertRaises(ValueError):
            suffix('')

    def test_configurator(self):
        path=root/'upstream/ExpressLRS/src/python/binary_configurator.py'
        if not path.exists():
            self.skipTest('fetch --references to compare UID generation')
        fn,=[n for n in ast.parse(path.read_text()).body if isinstance(n,ast.FunctionDef)
             and n.name=='generateUID']
        ns={'hashlib':hashlib}
        exec(compile(ast.Module([fn],type_ignores=[]),str(path),'exec'),ns)
        for text in ['test phrase','  Grin FS-i6 ', 'pilotó', '12,34,56,78',
                     '1,2,3,4,5','1,2,3,4,5,6','1,2,3,256']:
            self.assertEqual(suffix(text),ns['generateUID'](text)[-4:].hex())

    def test_receipts(self):
        directory=root/'docs/evidence/module'
        for name in ['dry','rf']:
            data=(directory/(name+'.log')).read_text()
            verify(data.splitlines())
            for old,new in [('misses=0','misses=1'),('rc=-61','rc=0'),
                            ('TX DONE','TX LOCKED'),('restarted=0','restarted=1')]:
                with self.assertRaises(ValueError):
                    verify(data.replace(old,new,1).splitlines())
        result=verify(data.splitlines())
        self.assertEqual((result['rc'],result['scheduled'],result['replies'],result['windows']),
                         (3500,3508,231,234))
        self.assertFalse(result['target'])
        rows=[l for l in data.splitlines() if not l.startswith('RX TRACE ') or
              not l.split()[2].isdigit()]
        trace=[l for l in data.splitlines() if l.startswith('RX TRACE ') and l.split()[2].isdigit()]
        last=trace[-1].split()[4:]
        updates=sum((bytes.fromhex(w)[10]&3)==0 for w in last)
        reduced='\n'.join(rows+[f"RX TRACE 0 TXS {' '.join(last)}"])
        reduced=reduced.replace('records=3511',f'records={len(last)}').replace('updates=3500',f'updates={updates}')
        with self.assertRaisesRegex(ValueError,'missing receiver witness'):
            verify(reduced.splitlines())
        for old,new in [('TX MAP 0 ','TX MAP 4 '),('TX DIGEST ','TX DIGEST 0'),
                        ('blocked=0','blocked=1'),('RX TRACE 0 ','RX TRACE 4 '),
                        ('slot2908=','slot2908=1')]:
            with self.assertRaises(ValueError):
                verify(data.replace(old,new,1).splitlines())


if __name__=='__main__':
    unittest.main()
