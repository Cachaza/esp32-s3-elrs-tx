"""Cross-check capture settings and optional failed-decode records."""
from collections import Counter
import re

from analyze import require

STAGES = ('unobserved','late','tune','whole_failed','half_failed','short','whole')


def fields(line):
    return dict(word.split('=', 1) for word in line.split() if '=' in word)


def captures(lines):
    """Yield receiver-filtered complex samples in big endian int16 format."""
    current = None
    data = bytearray()
    index = -1
    for line in lines:
        if line.startswith('RX TRACE MISS '):
            if current is not None:
                require(len(data)==4*current['n'],'short miss IQ')
                yield current,bytes(data)
            index += 1
            require(line.startswith(f'RX TRACE MISS {index} TXS '),'miss index')
            current = {k:int(v) for k,v in fields(line).items()}
            require(0<current['n']<=8192 and index<8,'miss IQ size')
            data.clear()
        if line.startswith('RX TRACE SAMPLES '):
            pos = len(data)//4
            require(current is not None and line.startswith(f'RX TRACE SAMPLES {index} {pos} TXS '),
                    'miss IQ offset')
            row = fields(line)
            require(int(row['iq'])==pos and len(row['data'])==8*min(24,current['n']-pos),'miss IQ chunk')
            data.extend(bytes.fromhex(row['data']))
    if current is not None:
        require(len(data)==4*current['n'],'short miss IQ')
        yield current,bytes(data)


def diagnose(lines, event, pages, lost, rc):
    def settings(prefix):
        indices = [i for i,line in enumerate(lines) if line.startswith(prefix)]
        if not indices:
            return []
        start, = [i for i,l in enumerate(lines) if l.startswith('RX TRACE START ')]
        stop, = [i for i,l in enumerate(lines) if l.startswith('RX TRACE STOP ')]
        require(len(indices)==2 and indices[0]<start<stop<indices[1],
                'settings must bracket the recording')
        return [lines[i] for i in indices]

    rest = settings('RX TXREST ')
    headers = [fields(l) for l in lines if l.startswith('HOST capture=')]
    require(len(headers)<=1,'duplicate capture header')
    info = {}
    if rest or headers:
        require(len(rest)==2 and re.match(r'^RX TXREST 7 100 [01] TXOK rest=7 lead=100 ',rest[0])
                and rest[1].startswith('RX TXREST 7 100 1 TXOK rest=7 lead=100 '),'capture commands')
        mode = 'whole' if rest[0].split()[4]=='0' else 'adaptive'
        # First series predates the explicit HOST capture line.
        if headers:
            require(headers[0]['capture']==mode,'capture policy')
        half = int(fields(rest[1])['half'])
        require(fields(rest[0])['half']=='0' and (half==0 if mode=='whole' else half>0),
                'ineffective capture setting')
        info.update(mode=mode, half_counter=half)
    naps = settings('RX TXNAP ')
    if naps:
        require(len(naps)==2 and re.match(r'^RX TXNAP ([01]) TXOK nap=\1 slept_ms=0$',naps[0])
                and naps[1].startswith('RX TXNAP 1 TXOK nap=1 '),'nap commands')
        nap = int(fields(naps[0])['nap'])
        slept = int(fields(naps[1])['slept_ms'])
        require(slept>=0 and bool(slept)==bool(nap),'ineffective nap setting')
        counters, = [fields(l) for l in lines if l.startswith('RX TXB? TXS ')]
        info.update(nap=nap,slept_ms=slept,failures=counters['fails'])
    if 'loss' not in event:
        require(not any('whole' in p or 'half' in p for p in pages),'missing diagnostic tag')
        require(not headers or headers[0]['loss_iq']=='0','loss diagnostics absent')
        return info
    require(event['loss']=='1','loss protocol version')
    drops = [l for l in lines if l.startswith('RX TRACE DROP ')]
    require(len(drops)==len(lost),'missing drop rows')
    stages = {}
    for n,line in zip(lost,drops):
        f = fields(line)
        stage = int(f['stage'])
        require(line.startswith(f'RX TRACE DROP {n} TXS slot={n} ') and 0<=stage<len(STAGES),
                'drop slot or stage')
        stages[n] = STAGES[stage]
    delivered_counts = Counter((n-1)//256 for n in rc)
    for k,page in enumerate(pages):
        short,whole = int(page['half']),int(page['whole'])
        delivered = delivered_counts[k]
        failures = Counter(stage for n,stage in stages.items() if (n-1)//256==k)
        require(short>=failures['short'] and whole>=failures['whole'] and
                short+whole==delivered+failures['short']+failures['whole'],'capture page totals')
    samples = list(captures(lines))
    if headers:
        require(headers[0]['loss_iq'] in ('0','1'),'loss IQ setting')
    enabled = bool(headers and headers[0]['loss_iq']=='1')
    require(lines.count('RX TRACE LOSSIQ TXOK lossiq')==int(enabled)
            and len(samples)==int(event['saved']) and (enabled or not samples),'loss IQ count')
    if enabled:
        expected = [n for n in lost if stages[n] in ('short','whole')][:8]
        require([row['slot'] for row,data in samples]==expected,'wrong or missing failed decode')
    info.update(stages=dict(Counter(stages.values())), saved=len(samples),
                short=sum(int(p['half']) for p in pages),whole=sum(int(p['whole']) for p in pages))
    return info
