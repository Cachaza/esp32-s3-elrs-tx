"""Regression checks for docs/incident.md. Needs NumPy and the pinned receiver source."""
from pathlib import Path
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'scripts'))
import incident
from incident import SENT, SLOT, UID, WRONG
from analyze import CYCLE, expected_input


class Archive(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.run_ = incident.records(incident.REJECTED)

    def test_not_another_generated_packet(self):
        # Every slot, both ACK states. Also covers stale, repeated and reordered packets.
        words = {}
        for slot in CYCLE.values():
            for ack in (0,) if slot%320==1 else (0,1):
                words.setdefault(expected_input(slot,UID,ack),[]).append((slot,ack))
        self.assertNotIn(WRONG,words)
        self.assertEqual([n for n in range(256) if incident.crc_ok(WRONG,n)],[SLOT%256])
        # Neighbors in the same reply period carry ACK=1.
        for slot in (2906,2907,2909,2910):
            self.assertEqual(self.run_[slot][3],expected_input(slot,UID,1))
        # The word scheduled for this slot is the unique best tone match.
        best = max(words,key=lambda w: incident.tone_shift(WRONG,w)[1])
        self.assertEqual(best,SENT)
        self.assertEqual(incident.tone_shift(WRONG,SENT),(-1,9))
        self.assertTrue(all(incident.tone_shift(WRONG,w)[1]<9 for w in words if w!=SENT))

    def test_latency_excludes_an_ordinary_first_look(self):
        self.assertEqual(self.run_[SLOT][1],2923)
        # A miss forces whole captures for the next second. None follow, so
        # nothing had been missed and the bad slot was a short capture.
        after = [self.run_[s][1] for s in range(SLOT+1,SLOT+250) if s in self.run_ and 2<=s%16<=14]
        self.assertGreater(len(after),190)
        self.assertLess(max(after),2850)
        rows = list(incident.isolated(map(incident.records,incident.tagged_logs())))
        slow = {p: [t for (q,_),t in rows if q==p and t>=2700] for p in (0,1,2,3)}
        count = {p: sum(q==p for (q,_),_ in rows) for p in slow}
        self.assertGreater(count[1],13000)
        self.assertEqual({p:len(v) for p,v in slow.items()},{0:0,1:2,2:0,3:count[3]})
        self.assertEqual(count[3],6)


class Decoder(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (incident.DECODER/'elrs_fine.h').exists():
            raise unittest.SkipTest('pinned receiver source missing')
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = incident.build(Path(cls.tmp.name)/'fine')

    def test_archived_verdicts(self):
        seen = 0
        for name,slot,uid,sent,live,recording in incident.archived():
            with self.subTest(name=name,slot=slot):
                rows, = incident.replay(self.binary,[recording])
                hit = incident.accepted(rows,slot,uid)
                self.assertEqual(hit,(1,0,sent) if live else None)
                seen += 1
        self.assertEqual(seen,16)

    def test_interference_can_pass_crc(self):
        total,wrong = incident.simulate(self.binary,'burst',60000)
        self.assertGreater(total['correct'],1000)
        self.assertTrue(any(incident.unsafe(word) for _,_,word in wrong))
        for _,_,word in wrong:
            self.assertTrue(incident.crc_ok(word) and word!=SENT)
        # Rare, and on the order of one pass per 16,384 distinct words tried.
        self.assertLess(total['wrong'],3*total['words']/16384)


if __name__=='__main__':
    unittest.main()
