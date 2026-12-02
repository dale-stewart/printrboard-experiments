#!/usr/bin/env python3
"""Assign KiCad stock 3D models to footprints imported from Eagle.

Eagle footprints carry no 3D models, and their origin/orientation conventions
differ from KiCad's library. For each package we take a stock KiCad footprint
believed to be the same part, find the rotation (0/90/180/270) and shift that
lands its pads on ours, and give its 3D model that same transform. A poor pad
fit means the stock footprint is the wrong package, so it is reported instead
of guessed.

Usage:
  fit_3d_models.py BOARD.kicad_pcb STOCK_FP_DIR MAP.json [--apply] [--lib DIR.pretty]

MAP.json: {"EaglePackage": ["StockFootprint", ...candidates], ...}
  or {"EaglePackage": {"cands": [...], "pin1": ["our pad", "stock pad"],
                        "model": "override model path (same body frame as cands)"}}
  or {"EaglePackage": {"custom": "${KIPRJMOD}/3d/x.wrl"}}  (placed at the
     footprint origin, unrotated)
Candidates whose 3D model file isn't installed are skipped (--models lists
the installed files, relative to the 3D model directory).
Pad fits alone can't tell a symmetric part from itself turned 180 degrees
(polarity marks, connector latches), so a pin-1 pair is enforced: by default
pad "1" on both sides when both have one, or the explicit "pin1" pair.
"""
import argparse
import json
import math
import os
import re
import sys

PAD_RE = re.compile(r'\(pad "([^"]*)" (\w+) (\w+)\s+\(at ([\-\d.]+) ([\-\d.]+)(?: [\-\d.]+)?\)', re.S)


def pads_of(text, named=False):
    """Footprint-local pad centres (footprint coords, y down)."""
    ps = [(m.group(1), float(m.group(4)), float(m.group(5))) for m in PAD_RE.finditer(text)]
    return ps if named else [(x, y) for _, x, y in ps]


def model_of(text):
    m = re.search(r'\(model "([^"]*)"(.*?)\n\t\)', text, re.S)
    if not m:
        return None
    body = m.group(2)
    def xyz(tag):
        t = re.search(r'\(' + tag + r'\s+\(xyz ([\-\d.e]+) ([\-\d.e]+) ([\-\d.e]+)\)', body)
        return tuple(float(v) for v in t.groups()) if t else None
    return {"path": m.group(1), "offset": xyz("offset") or (0, 0, 0),
            "scale": xyz("scale") or (1, 1, 1), "rotate": xyz("rotate") or (0, 0, 0)}


def rot(p, deg):
    """Visual counter-clockwise rotation in y-down footprint coordinates."""
    a = math.radians(deg)
    x, y = p
    return (x * math.cos(a) + y * math.sin(a), -x * math.sin(a) + y * math.cos(a))


def chamfer(a, b):
    def one(src, dst):
        return sum(min(math.dist(p, q) for q in dst) for p in src) / len(src)
    return max(one(a, b), one(b, a))


def fit(ours, stock, pin1=None):
    """Best (score, angle, tx, ty) mapping stock pads onto ours. pin1 is
    ((x, y) of our pin 1, (x, y) of stock pin 1) and must coincide."""
    best = None
    for ang in (0, 90, 180, 270):
        rs = [rot(p, ang) for p in stock]
        # candidate shifts: centroid alignment, plus every pad-pair anchor
        cands = []
        if len(rs) == len(ours):
            cx = sum(p[0] for p in ours) / len(ours) - sum(p[0] for p in rs) / len(rs)
            cy = sum(p[1] for p in ours) / len(ours) - sum(p[1] for p in rs) / len(rs)
            cands.append((cx, cy))
        for q in ours:
            for p in rs[:6]:
                cands.append((q[0] - p[0], q[1] - p[1]))
        for tx, ty in cands:
            if pin1:
                q1 = rot(pin1[1], ang)
                if math.dist((q1[0] + tx, q1[1] + ty), pin1[0]) > 0.5:
                    continue
            moved = [(p[0] + tx, p[1] + ty) for p in rs]
            s = chamfer(moved, ours)
            if best is None or s < best[0]:
                best = (s, ang, tx, ty)
    return best


def footprints(board):
    for m in re.finditer(r'\n\t\(footprint "([^"]*)"\n.*?\n\t\)', board, re.S):
        yield m


def model_block(model, ang, tx, ty, indent):
    # stock model offset is in 3D coords (y up); convert to footprint coords,
    # apply the fitted rotation and shift, convert back.
    ox, oy, oz = model["offset"]
    fx, fy = rot((ox, -oy), ang)
    fx, fy = fx + tx, fy + ty
    rx, ry, rz = model["rotate"]
    sx, sy, sz = model["scale"]
    # KiCad applies a model's Z rotation clockwise as seen from above (the
    # opposite sense to footprint rotation), so a visual CCW turn of `ang`
    # is a model rotation of -ang.
    rz = (rz - ang) % 360
    i = indent
    return (f'{i}(model "{model["path"]}"\n'
            f'{i}\t(offset\n{i}\t\t(xyz {fx:.4f} {-fy:.4f} {oz:g})\n{i}\t)\n'
            f'{i}\t(scale\n{i}\t\t(xyz {sx:g} {sy:g} {sz:g})\n{i}\t)\n'
            f'{i}\t(rotate\n{i}\t\t(xyz {rx:g} {ry:g} {rz:g})\n{i}\t)\n'
            f'{i})\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("board")
    ap.add_argument("stock_dir")
    ap.add_argument("mapping")
    ap.add_argument("--max-error", type=float, default=0.25, help="mm; worse fits are skipped")
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--lib", help="project .pretty dir to update as well")
    ap.add_argument("--models", help="file listing installed model paths")
    ap.add_argument("--replace", action="store_true", help="replace existing models")
    a = ap.parse_args()

    board = open(a.board, encoding="utf-8").read()
    mapping = json.load(open(a.mapping))

    # one representative footprint body per package
    reps = {}
    for m in footprints(board):
        pkg = m.group(1).split(":")[-1]
        reps.setdefault(pkg, m.group(0))

    installed = set(open(a.models).read().split("\n")) if a.models else None
    def exists(path):
        if installed is None or not path.startswith("${KICAD10_3DMODEL_DIR}/"):
            return True
        return path.split("}/", 1)[1] in installed

    chosen = {}
    for pkg, spec in mapping.items():
        if isinstance(spec, dict) and "custom" in spec:
            if pkg in reps:
                chosen[pkg] = ({"path": spec["custom"], "offset": (0, 0, 0), "scale": (1, 1, 1),
                                "rotate": (0, 0, 0)}, 0, 0.0, 0.0)
                print(f"{pkg:28} OK   custom model {spec['custom']}")
            continue
        cands = spec["cands"] if isinstance(spec, dict) else spec
        if pkg not in reps:
            print(f"{pkg:28} not on board", file=sys.stderr)
            continue
        ours = pads_of(reps[pkg])
        results = []
        for c in cands:
            text = open(os.path.join(a.stock_dir, c + ".kicad_mod"), encoding="utf-8").read()
            model = model_of(text)
            if not model:
                continue
            if isinstance(spec, dict) and "model" in spec:
                model = dict(model, path=spec["model"])
            if not exists(model["path"]):
                continue
            ours_n = {n: (x, y) for n, x, y in pads_of(reps[pkg], True)}
            stock_n = {n: (x, y) for n, x, y in pads_of(text, True)}
            pair = spec.get("pin1") if isinstance(spec, dict) else (["1", "1"] if "1" in ours_n and "1" in stock_n else None)
            pin1 = (ours_n[pair[0]], stock_n[pair[1]]) if pair else None
            r = fit(ours, pads_of(text), pin1)
            if r is None:
                continue
            s, ang, tx, ty = r
            results.append((s, c, ang, tx, ty, model))
        results.sort(key=lambda r: r[0])
        if not results:
            print(f"{pkg:28} no candidate with a model")
            continue
        s, c, ang, tx, ty, model = results[0]
        ok = s <= a.max_error
        print(f"{pkg:28} {'OK  ' if ok else 'SKIP'} err={s:.3f}mm rot={ang:3} shift=({tx:+.3f},{ty:+.3f})  {c}"
              + ("" if len(results) == 1 else f"   [next: {results[1][1]} {results[1][0]:.3f}]"))
        if ok:
            chosen[pkg] = (model, ang, tx, ty)

    if not a.apply:
        return

    out, last, n = [], 0, 0
    for m in footprints(board):
        pkg = m.group(1).split(":")[-1]
        body = m.group(0)
        if pkg in chosen and a.replace:
            body = re.sub(r'\n\t\t\(model "[^"]*"\n.*?\n\t\t\)', "", body, flags=re.S)
        if pkg in chosen and "(model " not in body:
            assert body.endswith("\n\t)")
            body = body[:-2] + model_block(*chosen[pkg], indent="\t\t") + "\t)"
            n += 1
        out.append(board[last:m.start()])
        out.append(body)
        last = m.end()
    out.append(board[last:])
    open(a.board, "w", encoding="utf-8").write("".join(out))
    print(f"board: models added to {n} footprints")

    if a.lib:
        k = 0
        for pkg, args in chosen.items():
            p = os.path.join(a.lib, pkg + ".kicad_mod")
            if not os.path.exists(p):
                continue
            t = open(p, encoding="utf-8").read()
            if a.replace:
                t = re.sub(r'\n\t\(model "[^"]*"\n.*?\n\t\)', "", t, flags=re.S)
            if "(model " in t:
                continue
            t = t.rstrip()
            assert t.endswith(")")
            t = t[:-1].rstrip("\n") + "\n" + model_block(*args, indent="\t") + ")\n"
            open(p, "w", encoding="utf-8").write(t)
            k += 1
        print(f"library: models added to {k} footprints")


if __name__ == "__main__":
    main()
