#!/usr/bin/env python3
"""Move EAGLE drawing items from one layer number to another.

kicad-cli's Eagle importer cannot ask how to map non-standard user layers, so
items on them land on an "UNDEFINED" KiCad layer and the board will not load.
The Printrboard uses two such layers for top-side silkscreen artwork:

  121 "_tsilk"  - extra silkscreen text and graphics
  122 "122bmp"  - the logo bitmap (thousands of 1-pixel rectangles)

Usage:
  eagle_remap_layers.py IN.brd OUT.brd --map 121=21 --map 122=21

Only the layer="N" attribute of drawing items changes; the layer table is
left alone. Text edits keep the file otherwise byte-identical.
"""
import argparse
import re
import sys


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--map", action="append", default=[], metavar="FROM=TO")
    a = ap.parse_args()

    mapping = {}
    for m in a.map:
        src, _, dst = m.partition("=")
        if not (src.isdigit() and dst.isdigit()):
            sys.exit(f"bad --map {m!r}; expected FROM=TO layer numbers")
        mapping[src] = dst

    text = open(a.src, encoding="utf-8").read()
    counts = dict.fromkeys(mapping, 0)

    # Drawing items carry layer="N"; the <layer number="N" .../> table entries
    # use number=, so they are not touched by this pattern.
    def sub(m):
        n = m.group(2)
        if n in mapping:
            counts[n] += 1
            return f'{m.group(1)}layer="{mapping[n]}"'
        return m.group(0)

    text = re.sub(r'(<(?:wire|rectangle|polygon|text|circle|hole|frame)\b[^>]*?\s)layer="(\d+)"', sub, text)
    open(a.dst, "w", encoding="utf-8").write(text)
    for n, c in counts.items():
        print(f"layer {n} -> {mapping[n]}: {c} items", file=sys.stderr)


if __name__ == "__main__":
    main()
