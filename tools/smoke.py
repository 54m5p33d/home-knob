"""Smoke test after every flash: checks that what worked before still works.
usage: smoke.py [PORT] [--update-refs]
Checks: background tasks running, no crash, Wi-Fi, weather, Home Assistant (if set up), a Spotify cover (if music plays),
memory and network connections within limits, the settings page and its API, and every screen rendering
(not blank, and close to its reference picture in tools/smoke-ref/, made on the first run or with --update-refs).
Exit code 0 when everything passed, 1 when anything failed. Warnings do not fail the run."""
import json, os, re, struct, sys, time, urllib.request
import serial
from serial.tools import list_ports

here = os.path.dirname(os.path.abspath(__file__))
REF, OUT = os.path.join(here, 'smoke-ref'), os.path.join(here, '..', 'results', 'smoke')
update = '--update-refs' in sys.argv
args = [a for a in sys.argv[1:] if not a.startswith('--')]
fails, warns, oks = [], [], []
def ok(m): oks.append(m); print('  ok    ', m)
def warn(m): warns.append(m); print('  WARN  ', m)
def fail(m): fails.append(m); print('  FAIL  ', m)

def find_port(wait=60):
    end = time.time() + wait
    while time.time() < end:
        for p in list_ports.comports():
            if p.vid == 0x303A and p.pid != 0x1001: return p.device
        time.sleep(1)
    return None

port = args[0] if args else find_port()
if not port: print('knob not found on USB (computer-control mode)'); sys.exit(1)
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.timeout = .05; s.dtr = False; s.rts = False; s.open()
buf = b''
def send(c): s.write((c + '\n').encode())
def read_until(pattern, t):
    global buf
    end = time.time() + t
    while time.time() < end:
        buf += s.read(65536)
        m = re.search(pattern, buf)
        if m: buf = buf[m.end():]; return m
    return None

print(f'smoke test on {port}')
send('solo 240')   # the real knob and screen are ignored while testing

# ---- 1. the knob's own report; give Wi-Fi, weather, Home Assistant and covers time after a restart
rep = {}
for attempt in range(25):
    send('selftest'); m = read_until(rb'SELFTEST ([^\r\n]*)', 4)
    if m:
        rep = dict(kv.split('=', 1) for kv in m.group(1).decode().split() if '=' in kv)
        ready = rep.get('wifi') == '1' and rep.get('weather') == '1' and (rep.get('ha_set') != '1' or (rep.get('ha') == '1' and rep.get('ha_live') == '1')) and (rep.get('playing') != '1' or rep.get('cover') == '1')
        if ready: break
    time.sleep(3)
if not rep: fail('no selftest answer from the knob'); print('\nFAILED'); sys.exit(1)
print(f"  firmware {rep.get('version')}")
(ok if rep.get('missing_tasks') == 'none' else fail)(f"background tasks running (missing: {rep.get('missing_tasks')})")
(fail if rep.get('reset') in ('Crash', 'Watchdog') else ok)(f"last start: {rep.get('reset')}")
(ok if rep.get('wifi') == '1' else fail)('Wi-Fi online')
(ok if rep.get('weather') == '1' else fail)('weather loaded')
if rep.get('ha_set') == '1': (ok if rep.get('ha') == '1' else fail)('Home Assistant connected'); (ok if rep.get('ha_live') == '1' else fail)('Home Assistant live updates arriving')
else: warn('Home Assistant not set up: skipped')
if rep.get('spotify_linked') == '1' and rep.get('playing') == '1': (ok if rep.get('cover') == '1' else fail)('Spotify cover loaded')
else: warn('Spotify not playing: cover check skipped')
fi, mi = int(rep.get('int_free', 0)), int(rep.get('int_min', 0))
(ok if fi >= 20000 else fail)(f'internal memory free {fi // 1024} KB (needs 20)')
(ok if mi >= 8000 else warn)(f'internal memory lowest {mi // 1024} KB')
used, mx = map(int, rep.get('sockets', '0/1').split('/'))
(ok if used <= mx - 3 else fail)(f'network connections {used} of {mx}')
(ok if rep.get('late') == '0' else warn)(f"display frames late: {rep.get('late')}")
(ok if int(rep.get('i2c_err', 0)) < 50 else warn)(f"touch and knob bus errors: {rep.get('i2c_err')}")

# ---- 2. the settings page and its API
send('web open'); m = read_until(rb'HELPER web (http://[^#\s]+)#code=(\d{6})', 6)
if not m: fail('settings page did not open')
else:
    base, code = m.group(1).decode(), m.group(2).decode()
    def get(path, auth=True):
        r = urllib.request.Request(base.rstrip('/') + path, headers={'X-Code': code} if auth else {})
        with urllib.request.urlopen(r, timeout=10) as f: return f.status, f.read()
    for path, check in (('/', lambda b: b'Desk knob' in b), ('/api/state', lambda b: 'dev' in json.loads(b)), ('/api/ha', lambda b: 'status' in json.loads(b)), ('/api/spotify', lambda b: 'linked' in json.loads(b))):
        try: st, body = get(path, path != '/'); (ok if st == 200 and check(body) else fail)(f'settings page {path} answers')
        except Exception as e: fail(f'settings page {path}: {e}')
    try: get('/api/state', False); fail('settings page answered without the code')
    except urllib.error.HTTPError as e: (ok if e.code == 403 else fail)('settings page refuses requests without the code')
    except Exception as e: fail(f'settings page code check: {e}')
    send('web close')

# ---- 3. every screen renders
def shot():
    global buf
    send('shot')
    if not read_until(rb'SHOT\r?\n', 4): return None
    end = time.time() + 8
    while len(buf) < 460800 and time.time() < end: buf += s.read(65536)
    if len(buf) < 460800: return None
    d, buf = buf[:460800], buf[460800:]; return d
def score(d):   # fraction of lit pixels inside the circle, and a 30x30 thumbnail for comparisons
    px = struct.unpack('<230400H', d); lit = 0; thumb = []
    for y in range(0, 480, 16):
        for x in range(0, 480, 16):
            v = px[y * 480 + x]; thumb.append(((v >> 11) * 8 + (v >> 5 & 63) * 4 + (v & 31) * 8) // 3)
    for i in range(0, 230400, 37):
        if px[i] & 0xE79C: lit += 1
    return lit / (230400 / 37), thumb
screens = [('home', 8), ('clock-digital', 20), ('clock-round', 21), ('music', 0), ('weather', 5), ('smart', 6), ('computer', 7), ('dial', 1), ('timer', 2), ('call', 3), ('settings', 4)]
os.makedirs(OUT, exist_ok=True); os.makedirs(REF, exist_ok=True)
for name, n in screens:
    send(f'open {n}'); time.sleep(1.2); d = shot()
    if not d: fail(f'screen {name}: no screenshot'); continue
    open(os.path.join(OUT, name + '.raw'), 'wb').write(d)
    lit, thumb = score(d)
    if lit < 0.01: fail(f'screen {name} is blank'); continue
    if name in ('music', 'home', 'clock-digital', 'clock-round'): ok(f'screen {name} renders'); continue   # content changes all the time: only checked for not being blank
    ref = os.path.join(REF, name + '.json')
    if update or not os.path.exists(ref): json.dump(thumb, open(ref, 'w')); ok(f'screen {name} renders (reference saved)'); continue
    old = json.load(open(ref)); diff = sum(abs(a - b) for a, b in zip(thumb, old)) / len(thumb)
    (ok if diff < 40 else warn)(f'screen {name} renders' + ('' if diff < 40 else f', looks quite different from its reference (difference {diff:.0f})'))
send('open 20'); send('solo 0'); s.close()

print(f"\n{len(oks)} passed, {len(warns)} warnings, {len(fails)} failed")
if fails: print('FAILED:\n  - ' + '\n  - '.join(fails)); sys.exit(1)
print('PASSED')
