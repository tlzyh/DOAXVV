# -*- coding: utf-8 -*-
"""Export each character's body skin color texture (bodybase) and its layout.

  python tools\\export_bodybase.py

Costumes are shared between characters, so the skin color texture inside a
costume is only a default (the kas / mis tone). The game swaps in the
character's own one: chrall row -> type 23 'bodybase' file (a TTDM holding one
texture) + the type 24 file right after it (the texture data, one DDS). Checked
on the misaki capture: the body skin draw samples exactly KAS_MIS_za_16_a's
slot 0 texture, which equals mis's bodybase.

The texture has the UV layout of the costume prefix the character wears
(KAS_ and MAR_ share one, HON_ has its own), taken here from char_costumes.csv.

out\\models\\bodybase\\<code>.png
out\\catalog\\bodybase.csv    row, code, layout, png
"""
import collections
import csv
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from bcdec import decode_dds, write_png  # noqa: E402
from export_gltf import read_inflated  # noqa: E402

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
        rows.append([row, code, layouts[row], layout.rel(png)])
        print(row, code, layouts[row], rgba.shape[1], rgba.shape[0])
    with open(os.path.join(layout.CATALOG, "bodybase.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(["row", "code", "layout", "png"])
        w.writerows(rows)
    print("wrote bodybase.csv", len(rows))


if __name__ == "__main__":
    main()
