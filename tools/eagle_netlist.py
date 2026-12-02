#!/usr/bin/env python3
"""Dump connectivity from an EAGLE 6+ XML schematic.

Usage:
  eagle_netlist.py SCHEMATIC.sch                 # every net: NET  PART.PIN ...
  eagle_netlist.py SCHEMATIC.sch --part U6       # pin -> net table for one part
  eagle_netlist.py SCHEMATIC.sch --net X_STEP    # members of nets matching a regex

Used to derive the firmware pin map in firmware/include/board.h from the
real Rev F5 schematic rather than from third-party pin files.
"""
import argparse
import re
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict


def load(path):
    root = ET.parse(path).getroot()
    nets = defaultdict(set)  # net name -> {(part, pin)}
    for net in root.iter("net"):
        name = net.get("name")
        for pr in net.iter("pinref"):
            nets[name].add((pr.get("part"), pr.get("pin")))
    return nets


def natural(s):
    return [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", s)]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("schematic")
    ap.add_argument("--part", help="show pin->net table for this part")
    ap.add_argument("--net", help="regex; show only matching nets")
    a = ap.parse_args()
    nets = load(a.schematic)

    if a.part:
        rows = sorted(((pin, net) for net, m in nets.items()
                       for part, pin in m if part == a.part), key=lambda r: natural(r[0]))
        if not rows:
            sys.exit(f"part {a.part} not found")
        for pin, net in rows:
            print(f"{pin:<12} {net}")
        return

    pat = re.compile(a.net, re.I) if a.net else None
    for name in sorted(nets, key=natural):
        if pat and not pat.search(name):
            continue
        members = " ".join(f"{p}.{n}" for p, n in sorted(nets[name], key=lambda m: natural(m[0] + "." + m[1])))
        print(f"{name:<16} {members}")


if __name__ == "__main__":
    main()
