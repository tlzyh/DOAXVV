# -*- coding: utf-8 -*-
"""Write the breast / hip / leg jiggle data (BustControl, 阶段总结.md 15.3) of exported costumes next to their glb.

  python tools\\ywrkcls.py --name KAS_MIS_za_16_a
  python tools\\ywrkcls.py --all
  python tools\\ywrkcls.py --chartab   (the per-character tuning table, read from the game exe)

out\\models\\costume\\<group>\\<name>.ywrkcls is the costume TMC's YWRKCLS block exactly as stored (6 chains
of ywrk bones, read in place by offsets like ACSCLS). <name>.ywrkprm is the tdpack that the costume's cos
row of chr_data references (type 51): up to 24 blocks of 0x304 bytes, one per chain kind and pose
variant, which the game uses instead of its defaults (BustControl::Object +0x4d18).

out\\catalog\\ywrk_chartab.bin is DAT_143a024f0 of DOAX_VV.exe: per character id 33 rows of 0x220 bytes
(breast rows 0-10, hip 11-21, leg 22-32; the row inside a kind is the chain's level, 5 = neutral).
"""
import argparse
import csv
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import load_index, read_inflated  # noqa: E402
from tmc import Block, Tmc  # noqa: E402

EXE = r"E:\Games\DMM\DOAX-VenusVacation\DOAX_VV.exe"
CHARTAB_RVA = 0x3a024f0
CHAR_STRIDE = 0x21 * 0x220


def ywrk_block(tmc):
    for off in tmc.root.entries():
        if off and Block(tmc.buf, off).name == "YWRKCLS":
            return tmc.buf[off:off + Block(tmc.buf, off).size]
    return None


def costume_tdpacks():
    """costume TMC hash -> tdpack hash, from the cos rows of chr_data."""
    found = {}
    path = os.path.join(layout.OUT, "chr_data", "cos.csv")
    for r in csv.DictReader(open(path, encoding="utf-8")):
        vals = [v for k, v in r.items() if k and k.startswith("w") and v and "/" in v]
        tmc = [v.rpartition("/")[2] for v in vals if v.startswith("25:")]
        td = [v.rpartition("/")[2] for v in vals if v.startswith("51:")]
        if tmc and td:
            found.setdefault(tmc[0], td[0])
    return found


def write_chartab(out_path):
    exe = open(EXE, "rb").read()
    pe = struct.unpack_from("<I", exe, 0x3c)[0]
    count, opt = struct.unpack_from("<H", exe, pe + 6)[0], struct.unpack_from("<H", exe, pe + 20)[0]
    for i in range(count):
        _name, vsize, va, rsize, raw = struct.unpack_from("<8sIIII", exe, pe + 24 + opt + 40 * i)
        if va <= CHARTAB_RVA < va + rsize:
            start = raw + CHARTAB_RVA - va
            break
    else:
        raise SystemExit("table not in the exe's initialized data")
    ids = [int(r["char_id"]) for r in csv.DictReader(open(os.path.join(layout.CATALOG, "characters.csv"),
                                                          encoding="utf-8")) if int(r["char_id"]) < 0x1000]
    chars = max(ids) + 1
    data = exe[start:start + chars * CHAR_STRIDE]
    with open(out_path, "wb") as handle:
        handle.write(data)
    print(layout.rel(out_path), "characters", chars)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--chartab", action="store_true")
    args = parser.parse_args()
    if args.chartab:
        write_chartab(os.path.join(layout.CATALOG, "ywrk_chartab.bin"))
        if not args.all and not args.name:
            return
    if not args.all and not args.name:
        parser.error("give --name, --all or --chartab")
    rows = list(csv.DictReader(open(layout.INDEX, encoding="utf-8")))
    by_hash = {r["hash"]: r for r in rows}
    tmcs, tmcl = load_index()
    names = layout.out_names(tmcs)
    tdpacks = costume_tdpacks()
    wanted = set(args.name)
    written = params = 0
    for row in tmcs:
        if not args.all and row["name"] not in wanted:
            continue
        path = layout.model_path(layout.category_of(row["hash"], tmcl["types"]), layout.group_of(row["name"]),
                                 names[row["hash"]])
        if not os.path.exists(path):
            continue
        try:
            data = ywrk_block(Tmc(read_inflated(row)))
        except (KeyError, ValueError, struct.error):
            continue
        if data is None:
            continue
        stem = os.path.splitext(path)[0]
        with open(stem + ".ywrkcls", "wb") as handle:
            handle.write(data)
        written += 1
        td = by_hash.get(tdpacks.get(row["hash"], ""))
        if td:
            blob = read_inflated(td)
            if blob[:6] == b"tdpack":
                with open(stem + ".ywrkprm", "wb") as handle:
                    handle.write(blob)
                params += 1
        if not args.all:
            print(layout.rel(stem + ".ywrkcls"), "params" if td else "no params")
    print("ywrkcls written", written, "with params", params)


if __name__ == "__main__":
    main()
