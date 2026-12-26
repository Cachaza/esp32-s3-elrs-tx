"""Inspect filtered SF6 IQ, independent of the embedded fine decoder. Needs numpy."""
import argparse
from pathlib import Path
import re
import numpy as np

from analyze import packet_crc, require
from soak_report import audit, fields, transmitted

# SX128x implicit SF6, eight bytes, CR 4/8, long interleave.
WHITEN = np.array([255,254,252,248,240,225,194,133], dtype=np.uint8)
HAM = np.array([0,209,114,163,180,101,198,23,232,57,154,75,92,141,46,255], dtype=np.uint8)
CHIPS = 64
N = 2*CHIPS  # channel data at two samples/chip


def encode(data):
    clear = np.frombuffer(data, 'u1') ^ WHITEN
    nibbles = (clear[:,None] >> np.array([0,4]) & 15).ravel()
    bits = np.unpackbits(HAM[nibbles,None], axis=1, bitorder='little').T.ravel()
    groups = np.r_[bits,bits[1:5]].reshape(-1,6)
    gray = groups @ (1 << np.arange(6))
    for shift in (1,2,4):
        gray ^= gray >> shift
    return (gray+1)%CHIPS


def hard_decision(bins):
    gray = (bins-1)%CHIPS
    bits = ((gray ^ (gray>>1))[:,None] >> np.arange(6)) & 1
    words = np.packbits(bits.ravel()[:128].reshape(8,16).T,bitorder='little',axis=1)
    distances = np.unpackbits((words ^ HAM)[:,:,None],axis=2).sum(axis=2)
    nibbles = distances.argmin(axis=1)
    data = bytes(((nibbles[::2]+16*nibbles[1::2]) ^ WHITEN).astype('u1'))
    return data, int(distances.min(axis=1).sum())


def extract(path):
    lines = path.read_text().splitlines()
    event, = [fields(l) for l in lines if l.startswith('RX TRACE EVENT ')]
    raw = bytearray()
    for line in lines:
        if line.startswith('RX TRACE IQ '):
            row = fields(line)
            require(int(row['iq'])*4==len(raw), 'IQ offset')
            raw.extend(bytes.fromhex(row['data']))
    require(len(raw)==4*int(event['iq']) and len(raw)>=24*N*4, 'need two references and 22 symbols')
    iq = np.frombuffer(raw, '>i2')
    q = iq[::2]+1j*iq[1::2]
    uid = int(fields(lines[0])['uid'],16)
    # The receiver has already mirrored even-UID samples before the decoder.
    return q, int(event['event']), uid


def decode(q, compare=None):
    # Exhaust every whole-sample alignment containing all 24 chirps.
    # Choose the smallest Hamming distance, breaking ties on the energy
    # of the two known reference chirps. No CRC or expected bytes in search.
    t = np.arange(N)/N
    up = np.exp(1j*np.pi*CHIPS*(t*t-t))
    refs = np.stack([np.roll(up,-2*i) for i in range(CHIPS)])
    response = abs(np.lib.stride_tricks.sliding_window_view(q,N) @ refs.conj().T)
    best = None
    for start in range(len(q)-24*N+1):
        block = response[start:start+24*N:N]
        bins = block[2:].argmax(axis=1)
        data, errors = hard_decision(bins)
        key = errors, -float(block[:2,0].sum())
        if compare:
            scores = []
            for word in compare:
                tones = encode(word)
                scores.append((round(block[2:][np.arange(22),tones].sum()),int(sum(tones!=bins))))
            print(start, *scores)
        if best is None or key < best[0]:
            best = key, start, data, bins
    return best


def main(path, scan=False):
    q, slot, uid = extract(path)
    lines = path.read_text().splitlines()
    event, = [fields(l) for l in lines if l.startswith('RX TRACE EVENT ')]
    probe = fields(lines[0])['test']=='probe' and event['probe']=='1'
    index = int(event['index'])
    words = {}
    for line in lines:
        if re.match(r'^RX TRACE \d+ ',line):
            for i, word in enumerate(line.split()[4:],int(line.split()[2])):
                words[i] = bytes.fromhex(word)[10:18]
    recorded = words[index]
    expected = transmitted(lines)[slot]
    print('TX',expected.hex(),'RX',recorded.hex())
    historical = bytes.fromhex('dce80d0de2bbe2cf')
    compare = None
    if scan or not probe:
        compare = [expected, recorded]
        if probe:
            compare.append(historical)
        print('sample offset, then (sum of correlation magnitudes, tone mismatches) per word')
        print('words',*(d.hex() for d in compare))
    (errors, _), start, data, bins = decode(q,compare)
    valid = packet_crc(data,slot,slot%320==1,uid) == (data[0]>>2)*256+data[7]
    print(f'{len(q)} samples, offset {start}, bit corrections {errors}, bytes {data.hex()}, CRC {valid}')
    require(valid and expected==recorded==data, 'diagnostic mismatch')
    if probe:
        audit(path)
        require(slot==2908 and errors==0 and np.array_equal(bins,encode(data)), 'probe replay')
    if probe and data.hex()=='54000004c0bf6bcd':
        # Historical bytes, not historical IQ. Compare the entire packet
        # as well as the first ten tones, without fitting a common shift.
        delta = (encode(historical)-bins+32)%64-32
        print('historical wrong word minus clean reference, bins:', *map(int,delta))
        for n in (10,22):
            print(f'{sum(abs(delta[:n]+1)<=2)}/{n} within two bins of -1')


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log',type=Path)
    parser.add_argument('--scan', action='store_true')
    args = parser.parse_args()
    main(args.log,args.scan)
