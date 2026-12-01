# -*- coding: utf-8 -*-
"""Which motion clip and frame a RenderDoc capture shows: skinning palettes vs every clip.

  python tools\\rdc_pose.py out\\renderdoc\\dmm_misaki_nvpu_01 [more dumps] --char 10 \\
      --costume models/costume/MIS/KAS_MIS_za_16_a.glb [--top 5]

Needs the dumps of tools\\rdc_dump.py (actions.csv, draws\\<event>.json) and the motion catalog
(motion_sets.csv, motions.csv, clip_keys.csv, the .vmot files).

The skin G-buffer draws (SKIN_PS) of the costume and of the character's face model are found by
their index count, unique among the glb primitives. Their gSkinningMatrices times the bind pose
(inverse of the glb inverseBindMatrices) give the world matrix of every palette joint; bank
roots without skin weights (OPT_Face_Root) get it from their parent and the glb rest transform.
Local rotations (parent^T child) are compared with the rotate channels of every clip of the
character's body / face banks (x then y then z, row vectors), mean angle over the bones.
Local translations are only reported (mm, after removing their common offset): the body
matches to 0, the face bones differ by centimeters from both the clip and the glb rest pose
while their rotations match to 0.00 deg (cause unknown; eyes and eyelids are also rotated
by something else, gaze or blink).
"""
import argparse
import csv
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from organize_out import read_glb  # noqa: E402
from rdc_scene import array, cbuffer, load_draw  # noqa: E402

SKIN_PS = "ps_c89ae5936261"
BODY, FACE = 1, 3  # .vmot bank kinds (export_motion.py)


def accessor(doc, binary, i):
    a = doc["accessors"][i]
    v = doc["bufferViews"][a["bufferView"]]
    comps = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
    dt = {5126: "<f4", 5125: "<u4", 5123: "<u2", 5121: "u1"}[a["componentType"]]
    off = 8 + v.get("byteOffset", 0) + a.get("byteOffset", 0)
    return np.frombuffer(binary, dt, a["count"] * comps, off).reshape(a["count"], comps)


def node_matrix(node):
    if "matrix" in node:
        return np.array(node["matrix"], float).reshape(4, 4).T
    x, y, z, w = node.get("rotation", [0, 0, 0, 1])
    m = np.eye(4)
    m[:3, :3] = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m[:3, :3] *= np.array(node.get("scale", [1, 1, 1]))
    m[:3, 3] = node.get("translation", [0, 0, 0])
    return m


def polar(a):
    u, _s, vt = np.linalg.svd(a)
    if np.linalg.det(u @ vt) < 0:
        u[:, -1] *= -1
    return u @ vt


def captured_locals(dump, glb):
    """{bone name: (local rotation, local translation)} of one model in one capture, draw events"""
    doc, binary = read_glb(os.path.join(layout.OUT, glb))
    names = [n.get("name", "") for n in doc["nodes"]]
    parents = [-1] * len(names)
    for i, n in enumerate(doc["nodes"]):
        for c in n.get("children", []):
            parents[c] = i
    bind, by_count = {}, {}
    for node in doc["nodes"]:
        if "mesh" not in node or "skin" not in node:
            continue
        skin = doc["skins"][node["skin"]]
        ibm = accessor(doc, binary, skin["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1)
        for j, m in zip(skin["joints"], ibm):
            bind[j] = np.linalg.inv(m)
        for p in doc["meshes"][node["mesh"]]["primitives"]:
            by_count.setdefault(doc["accessors"][p["indices"]]["count"], []).append(skin["joints"])
    worlds, events = {}, []
    for a in csv.DictReader(open(os.path.join(dump, "actions.csv"), encoding="utf-8-sig")):
        joints = by_count.get(int(a["indices"] or 0))
        if a["ps"] != SKIN_PS or not joints or len(joints) != 1:
            continue
        pal = cbuffer(load_draw(dump, int(a["event"]))["stages"]["vs"], "skinning_matrix_block")
        mats = [m for m in array(pal, "gSkinningMatrices") if len(m) == 12] if pal else []
        if len(mats) < len(joints[0]):
            continue
        events.append(a["event"])
        for j, m in zip(joints[0], mats):
            if j not in worlds:
                w = np.vstack([np.array(m, float).reshape(3, 4), [0, 0, 0, 1]]) @ bind[j]
                worlds[j] = (polar(w[:3, :3]), w[:3, 3])
    for i, node in enumerate(doc["nodes"]):
        p = parents[i]
        if i not in worlds and p in worlds and names[i].endswith("_Root"):
            rest = node_matrix(node)
            worlds[i] = (polar(worlds[p][0] @ rest[:3, :3]), worlds[p][1] + worlds[p][0] @ rest[:3, 3])
    out = {}
    for i in worlds:
        if parents[i] in worlds:
            (rp, tp), (rc, tc) = worlds[parents[i]], worlds[i]
            out[names[i]] = (rp.T @ rc, rp.T @ (tc - tp))
    return out, events


def read_vmot(path, kind):
    """[(clip index, (samples, nodes, 9) channels)] and bone names of the banks of one kind"""
    b = open(path, "rb").read()
    pos = 12

    def text():
        nonlocal pos
        n = struct.unpack_from("<H", b, pos)[0]
        pos += 2 + n
        return b[pos - n:pos].decode("utf-8")
    banks = []
    for _ in range(struct.unpack_from("<I", b, 8)[0]):
        root = text()
        k, nodes = struct.unpack_from("<BI", b, pos)
        pos += 5
        names = [text() for _ in range(nodes)]
        pos += 4 * nodes
        count = struct.unpack_from("<I", b, pos)[0]
        offsets = struct.unpack_from("<%dQ" % count, b, pos + 4)
        pos += 4 + 8 * count
        if k == kind:
            banks.append((root, names, offsets))
    for root, names, offsets in banks:
        n = len(names)
        for ci, o in enumerate(offsets):
            samples = struct.unpack_from("<I", b, o)[0]
            flags = np.frombuffer(b, np.uint8, n * 9, o + 4)
            p = o + 4 + n * 9
            ch = np.empty((samples, n * 9), np.float64)
            for c in range(n * 9):
                if flags[c]:
                    ch[:, c] = np.frombuffer(b, "<f4", samples, p)
                    p += 4 * samples
                else:
                    ch[:, c] = struct.unpack_from("<f", b, p)[0]
                    p += 4
            yield root, names, ci, ch.reshape(samples, n, 9)


def euler(e):
    """(..., 3) radians -> (..., 3, 3) column-vector matrices of row-vector v Rx Ry Rz"""
    c, s = np.cos(e), np.sin(e)
    one, zero = np.ones_like(c[..., 0]), np.zeros_like(c[..., 0])
    shape = e.shape[:-1] + (3, 3)
    rx = np.stack([one, zero, zero, zero, c[..., 0], -s[..., 0], zero, s[..., 0], c[..., 0]], -1).reshape(shape)
    ry = np.stack([c[..., 1], zero, s[..., 1], zero, one, zero, -s[..., 1], zero, c[..., 1]], -1).reshape(shape)
    rz = np.stack([c[..., 2], -s[..., 2], zero, s[..., 2], c[..., 2], zero, zero, zero, one], -1).reshape(shape)
    return rz @ ry @ rx


def search(captures, banks, kind, files, keys):
    """per capture: sorted [(angle, shift, hash, clip index, clip id, frame, frames, bones)]"""
    results = [[] for _ in captures]
    for h in banks:
        if h not in files:
            continue
        for root, names, ci, ch in read_vmot(os.path.join(layout.OUT, files[h]), kind):
            rot = None
            for res, loc in zip(results, captures):
                use = [k for k, n in enumerate(names) if k > 0 and n in loc]
                if len(use) < 5:
                    continue
                if rot is None:
                    rot = euler(ch[:, :, 3:6])
                g = np.stack([loc[names[k]][0] for k in use])
                t = np.stack([loc[names[k]][1] for k in use])
                cos = (np.einsum("fkij,kij->fk", rot[:, use], g) - 1) / 2
                angle = np.degrees(np.arccos(np.clip(cos, -1, 1))).mean(1)
                f = int(np.argmin(angle))
                d = ch[f, use, 0:3] - t
                shift = np.linalg.norm(d - d.mean(0), axis=-1).mean()
                clip_id = keys.get((h, root), {}).get(ci, "?")
                res.append((float(angle[f]), float(shift) * 1000, h[:12], ci, clip_id, f, len(ch) - 1, len(use)))
    for res in results:
        res.sort()
    return results


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dumps", nargs="+")
    ap.add_argument("--char", required=True, help="viewer row of characters.csv")
    ap.add_argument("--costume", required=True, help="costume glb under out\\")
    ap.add_argument("--face", help="face glb under out\\ (default: the character's)")
    ap.add_argument("--top", type=int, default=5)
    args = ap.parse_args()

    cat = layout.CATALOG
    chars = {r["row"]: r for r in csv.DictReader(open(os.path.join(cat, "characters.csv"), encoding="utf-8-sig"))}
    face_glb = args.face or chars[args.char]["face_glb"]
    files = {r["hash"]: r["file"] for r in csv.DictReader(open(os.path.join(cat, "motions.csv"), encoding="utf-8-sig"))}
    keys = {}
    for r in csv.DictReader(open(os.path.join(cat, "clip_keys.csv"), encoding="utf-8-sig")):
        keys[(r["hash"], r["root"])] = {int(i): int(c) for c, i in (kv.split(":") for kv in r["keys"].split())}
    banks = {"body": set(), "face": set()}
    for r in csv.DictReader(open(os.path.join(cat, "motion_sets.csv"), encoding="utf-8-sig")):
        if r["char"] == args.char:
            for h, k in zip(r["banks"].split(), r["kinds"].split()):
                if k in banks:
                    banks[k].add(h)

    for label, glb, kind in (("body", args.costume, BODY), ("face", face_glb, FACE)):
        captures = []
        for dump in args.dumps:
            loc, events = captured_locals(dump, glb)
            print("%s %s: draws %s, bones %d" % (os.path.basename(dump), label, " ".join(events), len(loc)))
            captures.append(loc)
        for dump, res in zip(args.dumps, search(captures, sorted(banks[label]), kind, files, keys)):
            print("  %s %s" % (os.path.basename(dump), label))
            for r in res[:args.top]:
                print("    %.2f deg  %.1f mm  bank %s clip %d (id %s) frame %d / %d  bones %d" % r)


if __name__ == "__main__":
    main()
