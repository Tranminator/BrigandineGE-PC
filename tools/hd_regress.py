#!/usr/bin/env python3
"""regress.py OLD_BIN NEW_BIN SCENES OUTDIR [name ...]

Before a change to the renderer or the HD text: builds of before and after, compared on the same scenes,
so a change shows everywhere it lands (not only where it was meant to).

Runs every scene with both binaries (state copies only, a card copy), takes the shots and the HD
text dumps (BRIG_HD_GLYPHDIR / BRIG_HD_LABELDIR), and reports what changed between the two:
per shot the changed pixels and their box (the FPS overlay left out), per HD glyph / label dump
the changed pixels. A crop old|new of each changed shot area is written to OUTDIR/diff_<scene>_<frame>.bmp.

SCENES: one scene per line, '|' separated:
  name | state file | BRIG_INPUT | BRIG_POKE | shot frames (comma list) | extra env (k=v k=v)
Lines starting with # are comments. The state is copied in as slot1..slot10 (F9 loads the
configured slot) and loaded with F9 at frame 300. The memory card used: a copy of
<SCENES dir>/states/card.mcd (or $REGRESS_CARD). The scenes, states and card are game data: keep them
out of git (build/regress/).
"""
import os, sys, struct, subprocess, time, shutil, glob

GAME = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CARD = None
ISO = sorted(glob.glob(GAME + "/iso/Disc 1/*.bin"))

def run(binp, sc, out):
    name, state, inp, poke, frames, extra = sc
    st = os.path.join(out, "st"); os.makedirs(st, exist_ok=True)
    for k in range(1, 11): shutil.copyfile(state, os.path.join(st, f"slot{k}.state"))
    for d in ("shots", "glyph", "label"): os.makedirs(os.path.join(out, d), exist_ok=True)
    card = os.path.join(out, "card.mcd")
    if not os.path.exists(card): shutil.copyfile(CARD, card)
    fr = [int(f) for f in frames.split(",")]
    env = dict(os.environ, BRIG_SKIP_MOVIES="1", BRIG_STATE_DIR=st, BRIG_MEMCARD1=card, BRIG_KEYS="300:F9",
               BRIG_SHOT_DIR=os.path.join(out, "shots"), BRIG_SHOT_FROM=str(min(fr)), BRIG_SHOT_EVERY="2",
               BRIG_SHOT_TO=str(max(fr)), BRIG_HD_GLYPHDIR=os.path.join(out, "glyph"), BRIG_HD_LABELDIR=os.path.join(out, "label"))
    if inp: env["BRIG_INPUT"] = inp
    if poke: env["BRIG_POKE"] = poke
    for kv in extra.split():
        k, v = kv.split("=", 1); env[k] = v
    log = open(os.path.join(out, "log.txt"), "w")
    p = subprocess.Popen([binp] + ISO, env=env, stdout=log, stderr=subprocess.STDOUT)
    last = os.path.join(out, "shots", "shot_%05d.bmp" % max(fr))
    t0 = time.time()
    while not os.path.exists(last) and time.time() - t0 < 400 and p.poll() is None: time.sleep(0.25)
    time.sleep(0.4); p.kill(); p.wait(); log.close()
    for f in os.listdir(os.path.join(out, "shots")):   # keep only the frames asked for
        if int(f[5:10]) not in fr: os.remove(os.path.join(out, "shots", f))

def bmp(p):
    d = open(p, "rb").read(); off = struct.unpack_from("<I", d, 10)[0]; w, h = struct.unpack_from("<ii", d, 18)
    bp = struct.unpack_from("<H", d, 28)[0] // 8; stp = (w * bp + 3) & ~3; fl = h > 0; h = abs(h)
    rows = [d[off + ((h - 1 - y) if fl else y) * stp: off + ((h - 1 - y) if fl else y) * stp + w * bp] for y in range(h)]
    return w, h, bp, rows

def crop_pair(a, b, box, outp, sc=2):
    (w, h, bp, ra), (_, _, _, rb) = a, b
    x0, y0, x1, y1 = box; x0 = max(0, x0 - 8); y0 = max(0, y0 - 8); x1 = min(w - 1, x1 + 8); y1 = min(h - 1, y1 + 8)
    CW = (x1 - x0 + 1) * sc; CH = (y1 - y0 + 1) * sc; TW = CW * 2 + 4
    can = [bytearray(TW * 3) for _ in range(CH)]
    for k, rows in enumerate((ra, rb)):
        ox = k * (CW + 4)
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                c = rows[y][x * bp:x * bp + 3]
                for dy in range(sc):
                    ln = can[(y - y0) * sc + dy]
                    for dx in range(sc): ln[(ox + (x - x0) * sc + dx) * 3:(ox + (x - x0) * sc + dx) * 3 + 3] = c
    stp = (TW * 3 + 3) & ~3
    with open(outp, "wb") as f:
        f.write(b"BM" + struct.pack("<IHHI", 54 + stp * CH, 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, TW, -CH, 1, 24, 0, stp * CH, 0, 0, 0, 0))
        for r in can: f.write(bytes(r) + b"\0" * (stp - TW * 3))

def main():
    global CARD
    oldb, newb, scenes, outd = sys.argv[1:5]; only = sys.argv[5:]
    CARD = os.environ.get("REGRESS_CARD") or os.path.join(os.path.dirname(os.path.abspath(scenes)), "states", "card.mcd")
    os.makedirs(outd, exist_ok=True)
    scs = []
    for ln in open(scenes):
        ln = ln.strip()
        if not ln or ln.startswith("#"): continue
        f = [x.strip() for x in ln.split("|")] + [""] * 6
        if only and f[0] not in only: continue
        scs.append(tuple(f[:6]))
    report = []
    for sc in scs:
        name = sc[0]
        for tag, b in (("old", oldb), ("new", newb)):
            d = os.path.join(outd, name, tag)
            if os.path.isdir(d): shutil.rmtree(d)
            os.makedirs(d); run(b, sc, d)
        od, nd = os.path.join(outd, name, "old"), os.path.join(outd, name, "new")
        for f in sorted(os.listdir(os.path.join(nd, "shots"))):
            po = os.path.join(od, "shots", f)
            if not os.path.exists(po): report.append(f"{name} {f}: missing in old"); continue
            a, b = bmp(po), bmp(os.path.join(nd, "shots", f))
            xs, ys = [], []
            for y in range(a[1]):
                if a[3][y] == b[3][y]: continue
                for x in range(a[0]):
                    if a[3][y][x * a[2]:x * a[2] + 3] != b[3][y][x * a[2]:x * a[2] + 3] and not (y < 115 and x < 250):
                        xs.append(x); ys.append(y)
            if xs:
                box = (min(xs), min(ys), max(xs), max(ys))
                crop_pair(a, b, box, os.path.join(outd, f"diff_{name}_{f[5:10]}.bmp"), 2 if (box[2] - box[0]) < 500 else 1)
                report.append(f"{name} {f}: {len(xs)} px changed, box {box}")
            else:
                report.append(f"{name} {f}: same")
        for kind in ("glyph", "label"):
            on = set(os.listdir(os.path.join(od, kind))); nn = set(os.listdir(os.path.join(nd, kind)))
            for f in sorted(on | nn):
                if f not in on or f not in nn: report.append(f"{name} {kind} {f}: only in {'new' if f in nn else 'old'}"); continue
                A = open(os.path.join(od, kind, f), "rb").read(); B = open(os.path.join(nd, kind, f), "rb").read()
                if A != B:
                    n = sum(1 for i in range(min(len(A), len(B))) if A[i] != B[i])
                    report.append(f"{name} {kind} {f}: {n} px changed" + (" (size differs)" if len(A) != len(B) else ""))
    open(os.path.join(outd, "report.txt"), "w").write("\n".join(report) + "\n")
    print("\n".join(report))

main()
