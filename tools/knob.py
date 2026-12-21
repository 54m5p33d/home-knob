"""Test tool: send commands to the knob over USB and save screenshots as PNG.
usage: knob.py PORT OUTDIR [--reset] step [step ...]
steps: any knob command ("turn 3", "click", "hold", "tap 240 368", "drag x0 y0 x1 y1 ms"), "wait 0.5", "now" (sets time), "png NAME" """
import serial, struct, sys, time, zlib
port, out, steps = sys.argv[1], sys.argv[2], sys.argv[3:]
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.timeout = .05; s.dtr = False; s.rts = False; s.open()
if steps and steps[0] == '--reset': steps = steps[1:]; s.rts = True; time.sleep(.2); s.rts = False
buf = b''
def pump(t, stop=None):
    global buf
    end = time.time() + t
    while time.time() < end:
        try: buf += s.read(65536)
        except serial.SerialException: time.sleep(.2); s.close(); s.open()
        if stop and stop in buf: return True
        if not stop and b'\n' in buf:
            *lines, buf = buf.split(b'\n')
            for l in lines:
                if l.strip(): print('  ', l.decode('latin1').strip()[:230])
    return False
def png(path, d):
    rows = []
    for y in range(480):
        r = bytearray(b'\0')
        for x, v in enumerate(struct.unpack_from('<480H', d, y * 960)):
            if (x - 239.5) ** 2 + (y - 239.5) ** 2 > 57600: r += b'\xff\xff\xff'
            else: r += bytes(((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))
        rows.append(bytes(r))
    ch = lambda t, b: struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', 480, 480, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(b''.join(rows), 6)) + ch(b'IEND', b''))
for st in steps:
    print('>', st)
    if st.startswith('wait'): pump(float(st.split()[1])); continue
    if st == 'now': st = f'time {int(time.time())} CET-1CEST,M3.5.0,M10.5.0/3'
    if st.startswith('png'):
        pump(.1); s.write(b'shot\n')
        if not pump(3, b'SHOT\r\n') and b'SHOT\n' not in buf: print('   no picture'); continue
        k = b'SHOT\r\n' if b'SHOT\r\n' in buf else b'SHOT\n'; data = buf.split(k, 1)[1]; t = time.time()
        while len(data) < 460800 and time.time() - t < 8: data += s.read(65536)
        if len(data) < 460800: print('   short picture', len(data)); buf = b''; continue
        buf = data[460800:]; png(f'{out}/{st.split()[1]}.png', data[:460800]); continue
    s.write((st + '\n').encode()); pump(.15)
pump(.3)
