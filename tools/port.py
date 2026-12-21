"""Find the knob: prints the programming port (jtag) or the computer-control serial port (cdc)."""
import sys
from serial.tools import list_ports
want = sys.argv[1] if len(sys.argv) > 1 else 'any'
for p in list_ports.comports():
    kind = 'jtag' if p.pid == 0x1001 and p.vid == 0x303A else 'cdc' if p.vid == 0x303A else None
    if kind and want in (kind, 'any'): print(p.device, kind); break
