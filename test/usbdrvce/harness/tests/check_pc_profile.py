"""Accuracy check for CEmu's pc-profile, using profcal/ (a fixed loop in RAM).

usage: check_pc_profile.py CEMU_HEADLESS BASE_STATE.ce WORKDIR

BASE_STATE is a state image with the libraries loaded, such as the base.ce a
run_usb_tests.py work directory holds. Checks that profiling all of memory
accounts for every non-halted cycle that stats reports, that each loop
instruction's counter is an exact multiple of the iteration count, and that
profiling does not change the run.
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(HERE, '..', '..'))
from cemu_usb_peer import Headless  # noqa: E402
import run_usb_tests  # noqa: E402

CEMU, IMAGE, WORKDIR = sys.argv[1:4]
PROG = os.path.join(HERE, '..', '..', 'profcal', 'bin', 'UPROFCAL.8xp')
OUT = os.path.join(WORKDIR, 'pc-profile.bin')

def stats(h):
    kv = dict(x.split('=') for x in h.cmd('stats').split()[2:])
    return int(kv['cycles']), int(kv['halted'])

def session(profile):
    h = Headless(CEMU, image=IMAGE, seed=1)
    h.send(PROG); h.run(300)
    if profile:
        h.cmd('pc-profile on 000000 1000000')
    c0, h0 = stats(h)
    run_usb_tests.launch(h, 'UPROFCAL')
    for _ in range(100):
        if 'done' in h.debug_lines():
            break
        h.run(20)
    h.run(100)
    c1, h1 = stats(h)
    lines = h.debug_lines()
    shash = h.screen_hash()
    if profile:
        h.cmd(f'pc-profile save {OUT}')
    h.close()
    return lines, (c0, h0, c1, h1), shash

lines, (c0, h0, c1, h1), hash_on = session(True)
lo, hi = (int(x, 16) for x in re.search(r'range (\w+) (\w+)', ' '.join(lines)).groups())
prof = open(OUT, 'rb').read()
total = sum(struct.unpack(f'<{len(prof)//4}I', prof))
busy = (c1 - h1) - (c0 - h0)
print(f'busy cycles {busy}, profiled {total}, unattributed {busy - total}')
ok_sum = 0 <= busy - total < 200

loop = struct.unpack(f'<{hi-lo}I', prof[4*lo:4*hi])
body = {lo + i: v for i, v in enumerate(loop) if v}
print('loop buckets:', {f'{a:06X}': v for a, v in body.items()})
# ld de,nn (4 bytes) then dec de / ld a,d / or a,e executed exactly 10000 times
inner = [body.get(lo + 4, 0), body.get(lo + 5, 0), body.get(lo + 6, 0)]
ok_loop = all(v and v % 10000 == 0 for v in inner)
print('per-iteration cycles (dec de, ld a,d, or a,e):', [v // 10000 for v in inner])

lines2, (c0b, h0b, c1b, h1b), hash_off = session(False)
ok_same = (c1, h1, hash_on, lines) == (c1b, h1b, hash_off, lines2) and (c0, h0) == (c0b, h0b)
print(f'with profile: cycles={c1} halted={h1} hash={hash_on}')
print(f'without:      cycles={c1b} halted={h1b} hash={hash_off}')
for name, ok in [('sum matches stats', ok_sum), ('loop buckets exact', ok_loop), ('no perturbation', ok_same)]:
    print(('PASS ' if ok else 'FAIL ') + name)
sys.exit(0 if ok_sum and ok_loop and ok_same else 1)
