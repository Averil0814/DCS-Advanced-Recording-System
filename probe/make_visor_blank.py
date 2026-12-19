# Copyright (c) 2026 Averil0814
# CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
"""Build the "blank visor" shadow EDM for the GunCam gopro_visor option (ini gopro_visor = 1).

Copies the stock FA-18C first-person visor sprite and moves the visibility ranges of Visor_1_sprt / Visor_2_sprt
from arg 9 in (-1, 0.5) / (0.5, 0.75) to (5, 6): arg 9 never leaves -1..1.01, so neither node is ever drawn.
Same file size, only the four range doubles change. Nothing under the DCS install is written.

  python -I probe\\make_visor_blank.py <source.edm> [out.edm]
Default out: build\\gopro_visor\\pilot_F18_visor_sprt.edm (not committed; install.ps1 copies it to Saved Games\\DCS\\Scripts\\GunCam\\shape\\).
"""
import os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
if len(sys.argv) < 2:
    sys.exit("usage: make_visor_blank.py <the FA-18C pilot_F18_visor_sprt.edm of your own DCS install> [out.edm]")
SRC = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "..", "build", "gopro_visor", "pilot_F18_visor_sprt.edm")
NEW = (5.0, 6.0)

data = bytearray(open(SRC, "rb").read())
offs = []
for old in ((-1.0, 0.5), (0.5, 0.75)):   # ArgVisibilityNode body: node count 1, arg 9, range count 1, then the two doubles
    pat = struct.pack("<IIIdd", 1, 9, 1, *old)
    assert data.count(pat) == 1, "range bytes not found exactly once: %r (not the FA-18C visor file of this DCS version?)" % (old,)
    o = bytes(data).find(pat) + 12
    data[o:o + 16] = struct.pack("<dd", *NEW)
    offs.append(o)

os.makedirs(os.path.dirname(os.path.abspath(OUT)), exist_ok=True)
open(OUT, "wb").write(bytes(data))

# ---- self-check ----
src = open(SRC, "rb").read()
out = open(OUT, "rb").read()
assert len(out) == len(src), "size changed"
diff = [i for i in range(len(src)) if src[i] != out[i]]
allowed = {i for o in offs for i in range(o, o + 16)}
assert set(diff) <= allowed, "bytes outside the range floats changed"
print("size %d == %d" % (len(out), len(src)))
print("differing bytes: %d (of %d allowed range-float bytes)" % (len(diff), len(allowed)))
print("OK " + os.path.abspath(OUT))
