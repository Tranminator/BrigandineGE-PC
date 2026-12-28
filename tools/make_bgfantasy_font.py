#!/usr/bin/env python3
"""Build the BG Fantasy font (assets/fonts/BGFantasy-Regular.ttf, -Bold.ttf) from its two specimen sheets.

    python3 tools/make_bgfantasy_font.py REGULAR.png BOLD.png [OUTDIR]

The sheets are drawn pictures (white letters, a dark outline, a transparent background), laid out in fixed
rows: A-M, N-Z, a-m, n-z, "0123456789&.,!?'-+=:;" and "()"%/*...<>" (see ROWS). Only the white fill is
used: HD text draws its own outline and shadow. Each glyph is cut out by its connected parts, traced
with potrace at 3x and put on its row's baseline. A row's scale comes from its stems against the capital
rows' (the sheet draws the figures and signs smaller), so every glyph shares one stroke weight and one
cap height. The bold sheet is a little light: its fill is grown to BOLD_STEM times the regular stem, then
pressed back to the regular's height (a bold sits on the baseline and stands as tall as the regular); the
regular's tails are made as short as the bold's (HD text sizes the letters by the bold).

Needs numpy, scipy, Pillow, fontTools and the potrace program.
"""
import os, re, subprocess, sys, tempfile
import numpy as np
from PIL import Image
from scipy import ndimage
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.areaPen import AreaPen
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.recordingPen import RecordingPen
from fontTools.svgLib.path import parse_path

UPM, CAP = 1000, 700          # units per em, cap height
UP = 3                        # trace at 3x the sheet
SB = 0.56                     # side bearing of a flat side (H, I), in regular stems; less as the side opens (T, L, A)
SB_OPEN = 0.6                 # how much of a side's mean depth comes off it
BOLD_STEM = 1.45              # bold stem / regular stem (the regular sheet's)
REG_STEM = 0.88               # regular stem / the regular sheet's: HD text squeezes the letters to the game's cells
                              # and keeps their stems, and rounds the weight up; drawn at the sheet's weight they
                              # came out 13% bolder than the sheet (stem / cap 0.181 in "Knight" for its 0.160)
XH_ASC = 0.72                 # x-height / ascender height ('d'): HD text sizes letters by their ascenders, so a
                              # small x-height draws all lowercase small (the sheets: 0.65; Inter 0.72)
XH_WIDE = 0.4                 # lowercase made this much of the x-height's gain wider (keeps them round)
ROWS = [  # (top, bottom, x limit, characters, scale from)  scale: 'cap' = the capital rows', 'stem' = by its stems
    (560, 780, 1728, "ABCDEFGHIJKLM", "cap"),
    (800, 1020, 1728, "NOPQRSTUVWXYZ", "cap"),
    (1100, 1345, 1728, "abcdefghijklm", "cap"),
    (1360, 1570, 1728, "nopqrstuvwxyz", "cap"),
    (1785, 1935, 1728, "0123456789&.,!?\u2019-+=:;", "stem"),
    (1940, 2135, 1400, "()\u201d%/*\u2026<>", "row4"),   # the same size as the row above (the sparkle lies past x 1400)
]
ON_BASE = set("ABCDEFGHIKLMNOPRSTUVWXYZabcdefhiklmnorstuvwxz0123456789%")


def fill_mask(path):
    A = np.asarray(Image.open(path).convert("RGBA")).astype(float)
    lum = A[..., :3].min(-1)
    return (A[..., 3] / 255) * np.clip((lum - 100) / 100, 0, 1)   # 0..1, white fill


def stem_of(m):
    """median length of the horizontal runs of ink (the vertical stems dominate)"""
    runs = []
    for r in m[::2]:
        d = np.diff(np.r_[0, r.astype(np.int8), 0]); s = np.nonzero(d == 1)[0]; e = np.nonzero(d == -1)[0]
        runs += [x for x in (e - s) if x > 3]
    return float(np.median(runs))


def cut_row(f, top, bot, xlim, chars):
    m = f[top:bot, :xlim] > 0.5
    lb, n = ndimage.label(m, structure=np.ones((3, 3)))
    objs = ndimage.find_objects(lb); sizes = ndimage.sum(m, lb, range(1, n + 1))
    parts = [(o[1].start, o[1].stop, i + 1) for i, (o, s) in enumerate(zip(objs, sizes)) if s > 30]
    parts.sort()
    groups = []                                       # parts overlapping in x: one glyph (i, j, %, ;, !, ?)
    for x0, x1, i in parts:
        if groups and x0 < groups[-1][1] - 1: groups[-1][1] = max(groups[-1][1], x1); groups[-1][2].append(i)
        else: groups.append([x0, x1, [i]])
    while len(groups) > len(chars):                   # marks side by side (the two of ", the three dots of ...)
        k = min(range(len(groups) - 1), key=lambda j: groups[j + 1][0] - groups[j][1])
        groups[k] = [groups[k][0], groups[k + 1][1], groups[k][2] + groups[k + 1][2]]; del groups[k + 1]
    if len(groups) != len(chars):
        sys.exit(f"row {chars!r}: {len(groups)} glyphs found")
    out = []
    for (x0, x1, ids), ch in zip(groups, chars):
        g = np.isin(lb, ids)
        ys = np.nonzero(g.any(1))[0]
        out.append(dict(ch=ch, x0=x0, x1=x1, y0=top + ys[0], y1=top + ys[-1] + 1, ids=ids, lb=lb, top=top))
    return out, m


def trace(gray, grow_px, tmp):
    """gray 0..1 (a glyph's crop) -> potrace's path data and the bitmap height (UP x)"""
    im = Image.fromarray((gray * 255).astype(np.uint8)).resize((gray.shape[1] * UP, gray.shape[0] * UP), Image.BICUBIC)
    b = np.asarray(im) > 127
    if grow_px:
        r = abs(grow_px) * UP; yy, xx = np.mgrid[-int(r) - 1:int(r) + 2, -int(r) - 1:int(r) + 2]
        disk = (xx * xx + yy * yy) <= r * r
        b = ndimage.binary_dilation(b, structure=disk) if grow_px > 0 else ndimage.binary_erosion(b, structure=disk)
    pbm = os.path.join(tmp, "g.pbm"); svg = os.path.join(tmp, "g.svg")
    Image.fromarray(~b).convert("1").save(pbm)    # (PBM: 1 = black = ink; PIL's "1" saves 0 as black)
    subprocess.run(["potrace", "-s", "-u", "10", "-t", "4", "-a", "1.0", "-O", "0.4", "-o", svg, pbm], check=True)
    s = open(svg).read()
    return b, re.findall(r'<path d="([^"]+)"', s), re.search(r'translate\(([-\d.]+),([-\d.]+)\) scale\(([-\d.]+),([-\d.]+)\)', s)


def build(sheet, bold, ref_stem_units=None):
    f = fill_mask(sheet)
    rows = [cut_row(f, *r[:4]) for r in ROWS]
    # scales: px -> units
    caps = [g for gs, _ in rows[:2] for g in gs]
    H = next(g for g in caps if g["ch"] == "H")
    base_caps = {}
    for k, (gs, m) in enumerate(rows):
        bs = [g["y1"] for g in gs if g["ch"] in ON_BASE]
        base_caps[k] = float(np.median(bs)) if bs else None
    cap_px = base_caps[0] - H["y0"]
    stem_cap = stem_of(np.vstack([rows[0][1], rows[1][1]]))
    scales = {}
    for k, r in enumerate(ROWS):
        if r[4] == "cap": scales[k] = CAP / cap_px
        elif r[4] == "stem": scales[k] = CAP / cap_px * stem_cap / stem_of(rows[k][1])
        else: scales[k] = scales[k - 1]
    stem_units = stem_cap * CAP / cap_px
    grow = 0.0   # (sheet px each side; < 0: thinned)
    if bold and ref_stem_units:
        grow = max(0.0, (BOLD_STEM * ref_stem_units - stem_units) / 2 / (CAP / cap_px))
    elif not bold:
        grow = (REG_STEM - 1) * stem_units / 2 / (CAP / cap_px)
    stem_units += 2 * grow * CAP / cap_px
    # the growth pressed back in height: flat bottoms on the baseline, capitals CAP tall (grown, the bold
    # stood 0.045 em taller than the regular and 0.02 below the line; HD text measures letters by the bold,
    # so the regular labels came out a pixel short: "ATTACK", "Hex", "SKILL" on the status screen)
    gu = grow * CAP / cap_px; ky = CAP / (CAP + 2 * gu)
    print(f"{os.path.basename(sheet)}: cap {cap_px:.1f} px, stem {stem_cap:.1f} px = {stem_units:.0f} units, "
          f"grow {grow:.2f} px, row scales " + " ".join(f"{scales[k] * cap_px / CAP:.3f}" for k in scales))
    glyphs = {}
    with tempfile.TemporaryDirectory() as tmp:
        for k, (gs, m) in enumerate(rows):
            sc, base = scales[k], base_caps[k]
            for g in gs:
                pad = int(max(grow, 0)) + 3
                y0, y1, x0, x1 = g["y0"] - pad, g["y1"] + pad, g["x0"] - pad, g["x1"] + pad
                sel = np.isin(g["lb"][y0 - g["top"]:y1 - g["top"], x0:x1], g["ids"])
                sel = ndimage.binary_dilation(sel, iterations=2)          # (keep the antialiased edge)
                gray = np.where(sel, f[y0:y1, x0:x1], 0)
                b, paths, tr = trace(gray, grow, tmp)
                tx, ty, sx, sy = map(float, tr.groups())
                rec = RecordingPen()
                # potrace's svg units -> sheet px (its own translate/scale, at UP x) -> font units, y up from
                # the row's baseline (x from the sheet's left: shifted to the side bearing in make_font)
                tp = TransformPen(rec, (sx / UP * sc, 0, 0, -sy / UP * sc * ky, (x0 + tx / UP) * sc, ((base - y0 - ty / UP) * sc + grow * sc) * ky))   # (grown grow px: grow * sc units)
                for p in paths: parse_path(p, tp)
                bp = BoundsPen(None); rec.replay(bp)
                xmin, ymin, xmax, ymax = bp.bounds
                # how open each side is: the mean depth of the ink from the box's edge over the letter's band
                # (x-height for lowercase, cap height for capitals and figures, the glyph's own height else)
                ch = g["ch"]
                top = 475 if ch.islower() and ch not in "bdfhklt" else CAP if ch.isalnum() else ymax
                bot = 0 if ch.isalnum() else ymin
                fy = ((base - (y0 + (np.arange(b.shape[0]) + 0.5) / UP)) * sc + grow * sc) * ky
                fx = (x0 + (np.arange(b.shape[1]) + 0.5) / UP) * sc
                clip = 1.2 * (ref_stem_units or stem_units)
                dl, dr = [], []
                for r in np.nonzero((fy >= bot) & (fy <= top))[0]:
                    ink = np.nonzero(b[r])[0]
                    dl.append(min(clip, fx[ink[0]] - xmin) if len(ink) else clip)
                    dr.append(min(clip, xmax - fx[ink[-1]]) if len(ink) else clip)
                glyphs[ch] = (rec, xmin, xmax, ymin, ymax, float(np.mean(dl)) if dl else 0, float(np.mean(dr)) if dr else 0)
    return glyphs, stem_units


def raise_xheight(glyphs):
    """lowercase: the x-height band raised to XH_ASC of the ascenders, ascenders' tops and descenders kept
    (y maps piecewise linearly: 0..knee scaled, knee..ascender squeezed; contours wholly above the knee,
    the dots of i and j, are moved, not squeezed); a little wider too"""
    xh = glyphs["x"][4]; asc = float(np.median([glyphs[c][4] for c in "bdhkl"]))
    s = XH_ASC * asc / xh
    if s <= 1: return
    knee = xh * 1.03                                  # (round letters' overshoot scales with them)
    r = (asc - knee * s) / (asc - knee)
    fy = lambda y: y if y < 0 else y * s if y <= knee else knee * s + (y - knee) * r
    sx = 1 + XH_WIDE * (s - 1)
    print(f"  x-height {xh:.0f} -> {xh * s:.0f} (ascenders {asc:.0f}), lowercase {sx:.3f}x wider")
    for ch in "abcdefghijklmnopqrstuvwxyz":
        rec, xmin, xmax, ymin, ymax, dl, dr = glyphs[ch]
        xc = (xmin + xmax) / 2
        contours, cur = [], []
        for op, args in rec.value:
            cur.append((op, args))
            if op in ("closePath", "endPath"): contours.append(cur); cur = []
        out = RecordingPen()
        for c in contours:
            ys = [pt[1] for _, a in c for pt in a]
            if min(ys) > knee:
                cy = (min(ys) + max(ys)) / 2; d = fy(cy) - cy
                m = lambda pt: ((pt[0] - xc) * sx + xc, pt[1] + d)
            else:
                m = lambda pt: ((pt[0] - xc) * sx + xc, fy(pt[1]))
            for op, a in c: getattr(out, op)(*[m(pt) for pt in a])
        bp = BoundsPen(None); out.replay(bp)
        glyphs[ch] = (out, *bp.bounds[0::2], *bp.bounds[1::2], dl * sx, dr * sx)


def match_descenders(glyphs, ref):
    """below the baseline, the regular made as deep as the bold (y < 0 scaled): HD text sizes the letters
    by the bold, whose tails the press back to the regular's cap height shortened ('y' 0.206 em for the
    regular's 0.231), so the regular's tails and their shadow came out past the cell's last row (cut flat
    under "Fluffy", "Poop" on the ORDER panel)"""
    d, dr = min(glyphs[c][3] for c in "gjpqy"), min(ref[c][3] for c in "gjpqy")
    s = dr / d
    print(f"  descenders {d:.0f} -> {dr:.0f} (x{s:.3f} below the baseline)")
    for ch, (rec, xmin, xmax, ymin, ymax, dl, dr_) in list(glyphs.items()):
        if ymin >= 0: continue
        out = RecordingPen()
        for op, a in rec.value: getattr(out, op)(*[(pt[0], pt[1] * s if pt[1] < 0 else pt[1]) for pt in a])
        bp = BoundsPen(None); out.replay(bp)
        glyphs[ch] = (out, *bp.bounds[0::2], *bp.bounds[1::2], dl, dr_)


def make_font(glyphs, stem, style, out):
    names = {".notdef": ".notdef", " ": "space"}
    order = [".notdef", "space"]; cmap = {0x20: "space"}; tt = {}; adv = {}
    p = TTGlyphPen(None); tt[".notdef"] = p.glyph(); adv[".notdef"] = (500, 0)
    tt["space"] = TTGlyphPen(None).glyph(); adv["space"] = (int(UPM * 0.24), 0)
    extra = {"\u2019": [0x27, 0x2018], "\u201d": [0x22, 0x201C], "-": [0x2010, 0x2013, 0x2212], "\u2026": []}
    for ch, (rec, xmin, xmax, ymin, ymax, dl, dr) in glyphs.items():
        name = f"uni{ord(ch):04X}"; order.append(name)
        cmap[ord(ch)] = name
        for u in extra.get(ch, []): cmap[u] = name
        sl = max(0.12 * stem, SB * stem - SB_OPEN * dl); sr = max(0.12 * stem, SB * stem - SB_OPEN * dr)
        shift = sl - xmin
        ap = AreaPen(); rec.replay(ap)
        pen = TTGlyphPen(None)
        q = Cu2QuPen(pen, max_err=1.0, reverse_direction=ap.value > 0)   # TrueType: outer contours clockwise
        rec.replay(TransformPen(q, (1, 0, 0, 1, shift, 0)))
        tt[name] = pen.glyph()
        adv[name] = (int(round(xmax - xmin + sl + sr)), int(round(sl)))
    letters = [glyphs[c] for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz" if c in glyphs]
    asc = int(round(max(g[4] for g in letters))); desc = int(round(min(g[3] for g in glyphs.values())))
    desc_l = int(round(min(glyphs[c][3] for c in "gjpqy")))
    fb = FontBuilder(UPM, isTTF=True)
    fb.setupGlyphOrder(order); fb.setupCharacterMap(cmap); fb.setupGlyf(tt); fb.setupHorizontalMetrics(adv)
    fb.setupHorizontalHeader(ascent=asc, descent=desc_l)
    fam = "BG Fantasy"
    fb.setupNameTable({"familyName": fam, "styleName": style, "uniqueFontIdentifier": f"{fam} {style}",
                       "fullName": f"{fam} {style}", "psName": f"BGFantasy-{style}", "version": "Version 1.000",
                       "copyright": "Copyright 2026 The BG Fantasy Project Authors",
                       "licenseDescription": "This Font Software is licensed under the SIL Open Font License, Version 1.1.",
                       "licenseInfoURL": "https://openfontlicense.org"})
    bold = style == "Bold"
    fb.setupOS2(sTypoAscender=asc, sTypoDescender=desc_l, sTypoLineGap=0, usWinAscent=asc, usWinDescent=-min(desc, desc_l),
                sCapHeight=CAP, sxHeight=int(round(glyphs["x"][4])), usWeightClass=700 if bold else 400,
                fsSelection=0x20 if bold else 0x40, achVendID="NONE")
    fb.setupPost(); fb.setupHead(macStyle=1 if bold else 0)
    fb.save(out)
    print(f"  {out}: {len(order)} glyphs, ascent {asc}, descent {desc_l}, x-height {glyphs['x'][4]:.0f}")


def main():
    if len(sys.argv) < 3: sys.exit(__doc__)
    outdir = sys.argv[3] if len(sys.argv) > 3 else os.path.join(os.path.dirname(__file__), "..", "assets", "fonts")
    reg, stem_r = build(sys.argv[1], False)
    stem_r /= REG_STEM   # (the sheet's: the bold's weight and both fonts' side bearings go by it)
    raise_xheight(reg)
    bol, stem_b = build(sys.argv[2], True, stem_r)
    raise_xheight(bol)
    match_descenders(reg, bol)
    make_font(reg, stem_r, "Regular", os.path.join(outdir, "BGFantasy-Regular.ttf"))
    make_font(bol, stem_r * 1.1, "Bold", os.path.join(outdir, "BGFantasy-Bold.ttf"))   # (bold: a little more air)


if __name__ == "__main__":
    main()
