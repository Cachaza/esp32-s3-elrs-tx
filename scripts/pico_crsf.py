"""MicroPython on a Pico. Run manually on a disconnected module-dry bench only."""
# UART0 GP0 -> GPIO17, common ground. Never connect to a handset or reply build.
# 400 kbaud inverted input, 5 ms Grin cadence. No receiver or RF required.
def frame(ch1):
    channels = [ch1, 992, 172, 992, 172] + [992]*11
    bits = sum(c << (11*i) for i,c in enumerate(channels))
    body = b'\x16' + bits.to_bytes(22,'little')
    crc = 0
    for b in body:
        crc ^= b
        for _ in range(8):
            crc = ((crc<<1) ^ (0xd5 if crc&128 else 0)) & 255
    return b'\xee\x18'+body+bytes([crc])


def run():
    from machine import UART, Pin
    import time
    low, high = frame(172), frame(1811)
    bad = low[:-1]+bytes([low[-1]^1])
    uart = UART(0, baudrate=400000, tx=Pin(0), rx=Pin(1), invert=UART.INV_TX)
    try:
        # 16 s crosses the 15.36 s joint period. A 100 ms gap outlasts
        # stale cutoff and serial reporting. Resume, then inject CRC errors.
        due = time.ticks_us()
        for count, pattern in ((3200,(low,high)), (20,None), (256,(high,low)), (20,(bad,))):
            for i in range(count):
                wait = time.ticks_diff(due,time.ticks_us())
                if wait > 0:
                    time.sleep_us(wait)
                if time.ticks_diff(time.ticks_us(),due) >= 5000:
                    raise RuntimeError('missed CRSF period')
                if pattern and uart.write(pattern[(i//128)%len(pattern)]) != 26:
                    raise RuntimeError('short UART write')
                due = time.ticks_add(due,5000)
        uart.flush()
    finally:
        uart.deinit()
        Pin(0,Pin.IN)


if __name__ == '__main__':
    run()
