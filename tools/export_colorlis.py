# -*- coding: utf-8 -*-
"""Write out/catalog/color_sets.json for costumes whose ColorLis has two or more palettes.

Each palette is 12 float4s. On KAS_OWN_za_63_a the capture's gMaterialAddColor is entry
(material index + 3): lace (0.8, 0.6, 0.6), enamel cups (0.05, 0.05, 0.05), fabric (0, 0, 0),
silver (0.4, 0, -0.3). Entries that are exactly (1, 1, 1, 0) are multiply slots, not adds.
"""
import csv
import json
import os
import struct
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import read_inflated  # noqa: E402


def u32(blob, off):
    return struct.unpack_from("<I", blob, off)[0]


def names_of(blob):
    out = []
    start = 0
    key = b"ITEM_"
    while True:
        at = blob.find(key, start)
        if at < 0:
            break
        end = blob.find(b"\x00", at)
        out.append(blob[at:end].decode("ascii", "replace"))
        start = end + 1
    return out


def entries(blob, off, end):
    out = []
    o = off
    while o + 16 <= end and len(out) < 12:
        f = struct.unpack_from("<4f", blob, o)
        if any(v != v for v in f):
            break
        out.append([round(v, 5) for v in f])
        o += 16
    return out


def adds(rows):
    """material index -> add rgb, skipping the (1,1,1,0) multiply slots."""
    found = []
    for i, row in enumerate(rows):
        mat = i - 3
        if mat < 0:
            continue
        if row[:4] == [1.0, 1.0, 1.0, 0.0] or row[:3] == [1.0, 1.0, 1.0]:
            continue
        found.append([mat] + row[:3])
    return found


def main():
    index = {r["hash"]: r for r in csv.DictReader(open(layout.INDEX, encoding="utf-8"))}
    glb_of = {}
    for r in csv.DictReader(open(os.path.join(layout.CATALOG, "models.csv"), encoding="utf-8-sig")):
        glb_of[r["tmc_hash"]] = r["glb"]
    color_of = Counter()
    pair = {}
    for r in csv.DictReader(open(os.path.join(layout.OUT, "chr_data", "cos.csv"), encoding="utf-8")):
        tmc = r["w1"].rpartition("/")[2]
        col = r["w4"]
        if not tmc or not col.startswith("84:"):
            continue
        col = col.rpartition("/")[2]
        pair.setdefault(tmc, Counter())[col] += 1
    out = {}
    for tmc, counts in pair.items():
        glb = glb_of.get(tmc)
        if not glb:
            continue
        col = counts.most_common(1)[0][0]
        row = index.get(col)
        if row is None or row.get("magic") != "ColorLis":
            continue
        blob = read_inflated(row)
        count = u32(blob, 0x14)
        if count < 2 or count > 4:
            continue
        offs = [u32(blob, 0x30 + 4 * i) for i in range(count)]
        if any(o <= 0 or o >= len(blob) for o in offs):
            continue
        labels = names_of(blob)
        sets = []
        for i, off in enumerate(offs):
            end = offs[i + 1] if i + 1 < len(offs) else len(blob)
            rows = entries(blob, off, end)
            add = adds(rows)
            if not add:
                continue
            name = labels[i] if i < len(labels) else "配色%d" % (i + 1)
            sets.append({"name": name, "add": add})
        if len(sets) >= 2:
            out[glb] = sets
    dest = os.path.join(layout.CATALOG, "color_sets.json")
    with open(dest, "w", encoding="utf-8") as fh:
        json.dump(out, fh, ensure_ascii=False, separators=(",", ":"))
    print("costumes", len(out), "bytes", os.path.getsize(dest))
    za = out.get("models/costume/OWN/KAS_OWN_za_63_a.glb")
    if za:
        for s in za:
            print(s["name"], s["add"])


if __name__ == "__main__":
    main()
