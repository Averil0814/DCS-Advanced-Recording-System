# Copyright (c) 2026 Averil0814
# CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
r"""Build the "head only for our own argument" shadow of the FA-18C cockpit EDM (GunCam gopro_head).

The engine writes cockpit arg 540 = 1.0 (pilot hidden) / 0.1 (after RShift+P) every frame, so the Lua gauge remap cannot change it. The head parts (Dummy_helmet = JHMCS / helmet, pilot_F18_visor_glass,
pilot_F18_head, pilot_F18_mask, pilot_F18_visor_belt) are therefore re-keyed in a copy of the file: their arg-540 visibility range (-1.01, 0.1) becomes arg HEAD_ARG, range (0.5, 1.5), so the
head shows only while a writer (the GunCam DLL, per viewport) sets HEAD_ARG to 1.0. Same size; only the arg-number int and the two range doubles of those 5 entries change; the 909 ranges on the same
nodes, the body / SHADOW ranges (0.1, 0.99) and everything else stay. Nothing under the DCS install is written.

HEAD_ARG = 545: an argument number that nothing in the stock cockpit model or its scripts uses.

  python -I probe\make_head_shadow.py [source.EDM [out.EDM]]
Default out: build\gopro_head\<source file name> (not committed; install.ps1 -GoPro copies it to Saved Games\DCS\Scripts\GunCam\shape\).
"""
import os, re, struct, sys

if len(sys.argv) < 2:
    sys.exit("usage: make_head_shadow.py <the FA-18C Cockpit_F-18C.EDM of your own DCS install> [out.EDM]")
SRC = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "..", "build", "gopro_head", os.path.basename(SRC))
ARG, OLD_HI = 540, 0.1
HEAD_ARG, NEW_LO, NEW_HI = 545, 0.5, 1.5   # module constant: the argument the head nodes now depend on
N_HEAD = 5   # Dummy_helmet, pilot_F18_visor_glass, pilot_F18_head, pilot_F18_mask, pilot_F18_visor_belt

data = bytearray(open(SRC, "rb").read())
# an ArgVisibilityNode entry: arg int, range count 1, lo double, hi double. Entries whose arg is 540 and whose upper bound is 0.1 are the head nodes (the lo bound differs per node).
pat = re.compile(re.escape(struct.pack("<II", ARG, 1)) + rb"(.{8})" + re.escape(struct.pack("<d", OLD_HI)), re.S)
offs = [m.start() for m in pat.finditer(bytes(data))]
assert len(offs) == N_HEAD, "expected %d head entries (arg %d, range up to %s) in this EDM, found %d: not the FA-18C cockpit file of this DCS version?" % (N_HEAD, ARG, OLD_HI, len(offs))
for o in offs:
    data[o:o + 4] = struct.pack("<I", HEAD_ARG)   # arg number; the range count (o + 4) stays 1
    data[o + 8:o + 24] = struct.pack("<dd", NEW_LO, NEW_HI)
os.makedirs(os.path.dirname(os.path.abspath(OUT)), exist_ok=True)
open(OUT, "wb").write(bytes(data))

# ---- self-check ----
src, out = open(SRC, "rb").read(), open(OUT, "rb").read()
assert len(out) == len(src), "size changed"
diff = [i for i in range(len(src)) if src[i] != out[i]]
allowed = {i for o in offs for i in list(range(o, o + 4)) + list(range(o + 8, o + 24))}
assert set(diff) <= allowed, "bytes outside the patched arg ints / range doubles changed"
print("size %d == %d" % (len(out), len(src)))
print("differing bytes: %d (of %d allowed: %d entries x (int + 2 doubles))" % (len(diff), len(allowed), len(offs)))
print("head arg: %d" % HEAD_ARG)
print("OK " + os.path.abspath(OUT))
