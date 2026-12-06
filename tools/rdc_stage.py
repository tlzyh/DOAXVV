# -*- coding: utf-8 -*-
"""Match the beach stage of a capture to VNK0 and append those draws to draws_matched.csv.

  python tools\\rdc_match.py out\\renderdoc\\dmm_misaki_jianbang --char 10
  python tools\\rdc_stage.py out\\renderdoc\\dmm_misaki_jianbang
  python tools\\rdc_scene.py out\\renderdoc\\dmm_misaki_jianbang

Pass 6 draws whose stencil low bits are the environment (stencil & 12 == 8, refs 8 and 24
in the daytime beach frame) are matched to models/stage/VNK0/VNK0.glb. A unique index count
is enough; several primitives with that count are separated by the pixel shader's textures.
rdc_scene.py then writes their constants next to the character materials. The viewer draws
them only in the full-preview mode.
"""
import collections
import csv
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from rdc_match import primitives, thumb  # noqa: E402

STAGE = "models/stage/VNK0/VNK0.glb"
# environment branch of cs_b848e33994e7: (stencil & 12) == 8
ENV_STENCIL = {8, 24}
FAMILIES = {
    "ps_55b76df67077", "ps_e627c091ff75", "ps_d0fb033099aa", "ps_f206f4f40ef4",
}


def read_csv(path):
    with open(path, encoding="utf-8-sig", newline="") as fh:
        return list(csv.DictReader(fh))


def main():
    dump = os.path.abspath(sys.argv[1])
    matched_path = os.path.join(dump, "draws_matched.csv")
    if not os.path.exists(matched_path):
        raise SystemExit("run rdc_match.py first: %s" % matched_path)
    doc, prims = primitives(STAGE)
    by_count = collections.defaultdict(list)
    for p in prims:
        by_count[p["indices"]].append(p)
    tex_dir = os.path.join(layout.OUT, "models", "stage", "VNK0", "VNK0_tex")

    actions = [r for r in read_csv(os.path.join(dump, "actions.csv"))
               if r["ps"] in FAMILIES and r["pass"] == "6"]
    rows = []
    for a in actions:
        with open(os.path.join(dump, "draws", "%s.json" % a["event"]), encoding="utf-8") as fh:
            draw = json.load(fh)
        stencil = draw["state"]["depth"].get("stencil_ref")
        if stencil not in ENV_STENCIL:
            continue
        options = by_count.get(int(a["indices"]), [])
        if not options:
            continue
        ps = draw["stages"].get("ps", {})
        scored = []
        for p in options:
            material = doc["materials"][p["material"]] if p["material"] >= 0 else {}
            extras = material.get("extras", {})
            hits = texture_hits(ps, extras, tex_dir, dump)
            scored.append((hits, p, material))
        scored.sort(key=lambda s: -s[0])
        hits, p, material = scored[0]
        tied = {s[1]["material"] for s in scored if s[0] == hits}
        confirmed = len(options) == 1 or (hits > 0 and len(tied) == 1)
        if not confirmed:
            continue
        rows.append({"event": a["event"], "pass": a["pass"], "indices": p["indices"], "glb": STAGE,
                     "mesh": p["mesh"], "primitive": p["primitive"], "submesh": p["submesh"],
                     "material": material.get("name", ""), "tmc_material": material.get("extras", {}).get("tmc_material", ""),
                     "vs": a["vs"], "ps": a["ps"], "cull": a["cull"], "blend": a["blend"],
                     "textures": "", "mtrcol": "", "texture_hits": hits, "candidates": len(options),
                     "tied": len(tied), "confirmed": True})

    existing = read_csv(matched_path)
    replace = {r["event"] for r in rows}
    kept = [r for r in existing if r["event"] not in replace]
    fields = list(existing[0].keys()) if existing else list(rows[0].keys())
    with open(matched_path, "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.DictWriter(fh, fieldnames=fields, extrasaction="ignore")
        w.writeheader()
        w.writerows(kept)
        w.writerows(rows)
    materials = {r["material"] for r in rows}
    print("stage %s: %d environment draws, %d replaced character rows, %d materials" % (
        STAGE, len(rows), len(existing) - len(kept), len(materials)))


def texture_hits(ps, extras, tex_dir, dump):
    exported = []
    for t in extras.get("textures", []):
        path = os.path.join(tex_dir, "%02d.png" % t["texture"])
        size, img = thumb(path)
        if img is not None:
            exported.append((size, img))
    hits = 0
    for bound in ps.get("textures", []):
        if bound["slot"] > 1:
            continue
        size, game = thumb(os.path.join(dump, "textures", "%d.png" % bound["resource"]))
        if game is None:
            continue
        for esize, ours in exported:
            if esize == size and float(np.abs(ours[..., :3] - game[..., :3]).mean()) < 0.01:
                hits += 1
                break
    return hits


if __name__ == "__main__":
    main()
