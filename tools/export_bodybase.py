# -*- coding: utf-8 -*-
"""Export each character's body skin color texture (bodybase), its layout and skin parameters.

  python tools\\export_bodybase.py

Costumes are shared between characters, so the skin color texture inside a
costume is only a default (the kas / mis tone). The game swaps in the
character's own one: chrall row -> type 23 'bodybase' file (a TTDM holding one
texture) + the type 24 file right after it (the texture data, one DDS). Checked
on the misaki and tamaki captures: the body skin draw samples exactly that texture.

The texture has the UV layout of the costume prefix the character wears
(KAS_ and MAR_ share one, HON_ has its own), taken here from char_costumes.csv.

The skin shader's parameter row (gSkinMaterialParameterList) and SSS blur width
come from the character's ChrMisc file (chrall type 8): row[0] = SkinSss[0],
row[1] = Skin[4], row[4..7] = Skin[0..3], blur width = SkinSss[1].

out\\models\\bodybase\\<code>.png
out\\catalog\\bodybase.csv    row, code, layout, png, skin (5 floats), skin_sss (2 floats),
                          eye (ChrEyeMoveParameters, the look limit FUN_142616990 reads),
                          flush (SkinFlushParameters color A, FUN_141f53030 at t = 0)
"""
import collections
import csv
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from bcdec import decode_dds, write_png  # noqa: E402
from export_gltf import read_inflated  # noqa: E402
from tmc import Block, cstr  # noqa: E402

OUT_DIR = os.path.join(layout.MODELS, "bodybase")
LAYOUTS = {"KAS": "KAS", "MAR": "KAS", "HON": "HON"}  # costume prefix -> skin UV layout


def wearer_layouts():
    """character row -> skin layout of the costumes it wears (most common prefix)."""
    counts = collections.defaultdict(collections.Counter)
    for r in csv.DictReader(open(os.path.join(layout.CATALOG, "char_costumes.csv"), encoding="utf-8-sig")):
        prefix = r["tmc_name"].split("_")[0]
        if r["kind"] == "cos" and prefix in LAYOUTS:
            counts[r["char"]][LAYOUTS[prefix]] += 1
    return {row: c.most_common(1)[0][0] for row, c in counts.items()}


def chr_misc(blob):
    """ChrMisc parameter blocks: name -> floats. A KTGL root with one data entry per block and
    a nested block holding their names (at entry + 0x11)."""
    root = Block(blob, 0)
    names = [cstr(blob, o + 0x11, 40) for o in Block(blob, root.nested).entries()]
    starts = root.entries()
    out = {}
    for name, start, end in zip(names, starts, starts[1:] + [len(blob)]):
        out[name] = struct.unpack_from("<%df" % ((end - start) // 4), blob, start)
    return out


def floats(values):
    return " ".join("%.9g" % v for v in values)  # float32 exact


def main():
    index = {r["hash"]: r for r in csv.DictReader(open(layout.INDEX, encoding="utf-8"))}
    chars = {r["row"]: r["code"] for r in
             csv.DictReader(open(os.path.join(layout.CATALOG, "characters.csv"), encoding="utf-8-sig"))}
    layouts = wearer_layouts()
    os.makedirs(OUT_DIR, exist_ok=True)
    rows = []
    for r in csv.reader(open(os.path.join(layout.OUT, "chr_data", "chrall.csv"), encoding="utf-8-sig")):
        if r[0] != "chrall" or not chars.get(r[2]):
            continue
        row, code = r[2], chars[r[2]]
        keys = [v.split("/")[-1] if ":" in v else "" for v in r[4:]]
        texture = None
        for i, h in enumerate(keys[:-1]):
            if h in index and index[h]["magic"] == "bodybase" and keys[i + 1] in index:
                texture = index[keys[i + 1]]
                break
        if texture is None or row not in layouts:
            print(row, code, "no bodybase" if texture is None else "no costumes")
            continue
        blob = read_inflated(texture)
        at = blob.find(b"DDS ")
        rgba, _fmt = decode_dds(blob[at:])
        png = os.path.join(OUT_DIR, code + ".png")
        write_png(png, rgba)
        misc = next((index[h] for h in keys if h in index and index[h]["magic"] == "ChrMisc"), None)
        params = chr_misc(read_inflated(misc)) if misc else {}
        skin, sss = params.get("SkinParameters", ()), params.get("SkinSssParameters", ())
        eye = params.get("ChrEyeMoveParameters", ())
        flush = params.get("SkinFlushParameters", ())
        rows.append([row, code, layouts[row], layout.rel(png), floats(skin[:5]), floats(sss[:2]),
                     floats(eye), floats(flush[:4])])
        print(row, code, layouts[row], rgba.shape[1], rgba.shape[0], "eye", len(eye))
    with open(os.path.join(layout.CATALOG, "bodybase.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(["row", "code", "layout", "png", "skin", "skin_sss", "eye", "flush"])
        w.writerows(rows)
    print("wrote bodybase.csv", len(rows))


if __name__ == "__main__":
    main()
