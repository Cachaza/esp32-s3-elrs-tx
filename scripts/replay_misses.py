"""Diagnostic only. Search each failed recording without using the TX payload."""
from pathlib import Path
import sys

import numpy as np

from analyze import packet_crc, require
from rc_loss import captures
from soak_iq import N, correlate, systematic_word, hard_decision, encode
from soak_report import audit, fields, transmitted


def candidates(raw, meta, uid):
    # The tracker supplies a carrier offset in thousandths of a bin. Test
    # every offset that contains the complete 11 or 22 data chirps. Neither
    # of the preceding two timing chirps needs to fit inside the recording.
    z = np.frombuffer(raw,'>i2')
    q = z[::2]+1j*z[1::2]
    require(len(q)>=11*N,'recording too short for data-only search')
    q *= np.exp(-2j*np.pi*meta['cfo']*np.arange(len(q))/(1000*N))
    response = correlate(q)
    symbols = 22 if len(q)>=22*N else 11
    matches = {}
    for start in range(len(q)-symbols*N+1):
        bins = response[start:start+symbols*N:N].argmax(axis=1)
        if symbols==22:
            data,_ = hard_decision(bins)
        else:
            data = systematic_word(bins)
            if not np.array_equal(encode(data)[:11],bins):
                continue
        if data[0]&3==0 and packet_crc(data,meta['slot'],False,uid)==(data[0]>>2)*256+data[7]:
            matches.setdefault(data,[]).append(start-2*N)
    return matches,response,symbols


def best_fit(response, symbols, word):
    # Compare specified hypotheses only after the blind timing search.
    # This diagnostic is not a decoder and never credits a missing packet.
    bins = encode(word)[:symbols]
    starts = np.arange(len(response)-(symbols-1)*N)
    offsets = starts[:,None]+N*np.arange(symbols)
    score = response[offsets,bins].sum(axis=1)
    errors = (response.argmax(axis=1)[offsets]!=bins).sum(axis=1)
    return dict(reference=int(score.argmax())-2*N, score=round(float(score.max())),
                min_errors=int(errors.min()), symbols=symbols)


def replay(path):
    audit(path)
    lines = path.read_text().splitlines()
    expected = transmitted(lines)
    uid = int(fields(lines[0])['uid'],16)
    drops = {int(fields(l)['slot']):fields(l) for l in lines if l.startswith('RX TRACE DROP ')}
    counts = dict(correct=0,wrong=0,ambiguous=0,none=0)
    for meta,raw in captures(lines):
        n = meta['slot']
        hits,response,symbols = candidates(raw,meta,uid)
        verdict = ('none' if not hits else 'ambiguous' if len(hits)>1 else
                   'correct' if expected[n] in hits else 'wrong')
        counts[verdict] += 1
        print(path.stem,n,verdict,'predicted',int(drops[n]['tfix'])+meta['dt']/1000,
              'reference offsets',list(hits.values()), 'TX fit',best_fit(response,symbols,expected[n]))
        if n==2908 and uid==0x12345679:
            print('historical wrong word fit',best_fit(response,symbols,bytes.fromhex('dce80d0de2bbe2cf')))
    print(path.stem,counts)
    return counts


if __name__=='__main__':
    for filename in sys.argv[1:]:
        replay(Path(filename))
