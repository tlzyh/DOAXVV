# -*- coding: utf-8 -*-
"""Export each character's body colliders (YWCL0.1, chrall row) for the viewer's jiggle contacts.

  python tools\\export_ywcl.py

The file (a PDS1 container) holds 18 shapes on the motion skeleton: spheres
(hips, head), capsules (arms, legs) and boxes (chest, waist, hands, feet).
Layout (offsets of the "Cols" section B = u32 at 0x90):
  0x130            bone names, each a length byte, the text and a NUL
  0xa0             18 pairs (name offset from 0x130, collider index)
  B + 0x18         collider count; B + 0xe0 one entry of 8 u32 per collider:
                   record, type (0x25 sphere, 0x39 capsule, 0x61 box), flag,
                   ignore bits, quaternion (0 = none), ?, ?, position (all from B)
  record + 0x21    sphere: radius
                   capsule: axis (3 floats + 0), half length +0x31, radius +0x35
                   box: 3x3 rows +0x21 / +0x31 / +0x41 (identity), half extents +0x51
In the game (checked on misaki, 阶段总结.md 15.3) the world shape is the position
times the bone's world matrix (with the body scale), the axes rotated by the
quaternion and then by the bone's rotation, the sizes unscaled.

out\\catalog\\body_colliders.csv
    row, code, index, bone, shape, flag, bits, px py pz, qx qy qz qw, size (3), axis (3)
    size: sphere radius; capsule half length and radius; box half extents
"""
import csv
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import read_inflated  # noqa: E402

SHAPES = {0x25: "sphere", 0x39: "capsule", 0x61: "box"}


def parse(b):
    u32 = lambda o: struct.unpack_from("<I", b, o)[0]
    f32 = lambda o, n: struct.unpack_from("<%df" % n, b, o)
    if b[:7] != b"YWCL0.1":
        raise ValueError("not a YWCL0.1 file")
    names, o = {}, 0x130
    while b[o]:
        names[o - 0x130] = b[o + 1:o + 1 + b[o]].decode()
        o += b[o] + 2
    base = u32(0x90)
    count = u32(base + 0x18)
    bone = {}
    for i in range(count):
        name_off, index = u32(0xa0 + 8 * i), u32(0xa4 + 8 * i)
        bone[index] = names[name_off]
    out = []
    for i in range(count):
        rec, kind, flag, bits, quat, _a, _b, pos = struct.unpack_from("<8I", b, base + 0xe0 + 0x20 * i)
        rec += base
        shape = SHAPES[kind]
        q = f32(base + quat, 4) if quat else (0.0, 0.0, 0.0, 1.0)
        axis = ()
        if shape == "sphere":
            size = (f32(rec + 0x21, 1)[0], 0.0, 0.0)
        elif shape == "capsule":
            axis = f32(rec + 0x21, 3)
            size = (f32(rec + 0x31, 1)[0], f32(rec + 0x35, 1)[0], 0.0)
        else:
            rows = f32(rec + 0x21, 3) + f32(rec + 0x31, 3) + f32(rec + 0x41, 3)
            if any(abs(v - (1.0 if k % 4 == 0 else 0.0)) > 1e-6 for k, v in enumerate(rows)):
                raise ValueError("box %d is not axis aligned in its frame" % i)
            size = f32(rec + 0x51, 3)
        out.append(dict(index=i, bone=bone[i], shape=shape, flag=flag, bits=bits, pos=f32(base + pos, 3), quat=q,
                        size=size, axis=axis))
    return out


def floats(values):
    return " ".join("%.9g" % v for v in values)


def main():
    index = {r["hash"]: r for r in csv.DictReader(open(layout.INDEX, encoding="utf-8"))}
    chars = {r["row"]: r["code"] for r in
             csv.DictReader(open(os.path.join(layout.CATALOG, "characters.csv"), encoding="utf-8-sig"))}
    rows = []
    for r in csv.reader(open(os.path.join(layout.OUT, "chr_data", "chrall.csv"), encoding="utf-8-sig")):
        if r[0] != "chrall" or not chars.get(r[2]):
            continue
        row, code = r[2], chars[r[2]]
        keys = [v.split("/")[-1] if ":" in v else "" for v in r[4:]]
        entry = next((index[h] for h in keys if h in index and index[h]["magic"] == "YWCL0.1"), None)
        if entry is None:
            print(row, code, "no YWCL")
            continue
        cols = parse(read_inflated(entry))
        for c in cols:
            rows.append([row, code, c["index"], c["bone"], c["shape"], c["flag"], "%#x" % c["bits"], floats(c["pos"]),
                         floats(c["quat"]), floats(c["size"]), floats(c["axis"])])
        print(row, code, len(cols), " ".join("%s:%s" % (c["bone"][6:], c["shape"][0]) for c in cols))
    with open(os.path.join(layout.CATALOG, "body_colliders.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(["row", "code", "index", "bone", "shape", "flag", "bits", "pos", "quat", "size", "axis"])
        w.writerows(rows)
    print("wrote body_colliders.csv", len(rows))


if __name__ == "__main__":
    main()
