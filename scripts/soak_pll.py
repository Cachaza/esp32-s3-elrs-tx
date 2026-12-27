"""Model S3 tuning counter expirations from the nominal ELRS hop sequence."""
from collections import Counter
from pathlib import Path
import sys

from analyze import hop_channels, require


def simulate(uid, slots, reserve):
    """Assume one RX tune per hop, a primed cache and no PLL refusals.

    Slot 1 starts on the sync frequency. At a telemetry boundary, tune
    the TX first, then the RX for the rest of the hop. The last telemetry
    window has no subsequent RX in the measured interval.
    """
    hops = list(hop_channels(uid))
    uses = Counter()
    send, listen, early = [], [], []
    for slot in range(0, slots+1, 4):
        channel = hops[(slot//4)%len(hops)]
        if slot and slot%16==0:
            tx = 2400+channel
            uses[tx] += 1
            if uses[tx] == 256:
                send.append(slot)
                uses[tx] = 0
        if slot==slots:
            break
        rx = 2396+channel
        uses[rx] += 1
        if uses[rx]>=256-reserve:
            if uses[rx]<256:
                early.append(slot)
            listen.append(slot)
            uses[rx] = 0
    return send, listen, early


def compare(path):
    from soak_report import fields, bitmap
    lines = path.read_text().splitlines()
    host = fields(lines[0])
    uid, slots = int(host['uid'],16), int(host['cycles'])*3840
    event, = [fields(l) for l in lines if l.startswith('RX TRACE EVENT ')]
    reserve = 2 if 'early' in event else 0
    send, listen, early = simulate(uid, slots, reserve)
    codes = ''.join(fields(l)['codes'] for l in lines if l.startswith('RX TRACE CODES '))
    # Codes name attempts, not skipped windows. Only map to absolute
    # positions if every window was attempted.
    require(len(codes)<=slots//8 and len(codes)%2==0,'bad reply codes')
    complete = len(codes)==slots//8
    full = [16*(i+1) for i in range(len(codes)//2) if codes[2*i]=='F']
    masks = [bitmap(fields(l)['mask']) for l in lines if l.startswith('RX TRACE PAGE ')]
    def missing(n):
        return not (masks[(n-1)//256] >> ((n-1)%256)) & 1
    # The first RC opportunity on the tuned hop can follow a sync or reply.
    starts = [s + (1 if s%16==0 else 0) for s in listen]
    starts = [n+1 if n%320==1 else n for n in starts]
    print(path.name, 'TX full retunes predicted/observed',len(send),len(full),
          'different slots',sorted(set(send)^set(full)) if complete else 'unmapped',
          'unattempted windows',slots//16-len(codes)//2,
          'early RX predicted/observed',len(early),event.get('early','-'),
          'RC missed on first opportunity after predicted RX refresh',
          sum(map(missing,starts)), '/',len(starts))
    return send, full


if __name__=='__main__':
    for name in sys.argv[1:]:
        compare(Path(name))
