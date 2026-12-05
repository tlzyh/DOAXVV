# -*- coding: utf-8 -*-
"""Write the raw ACSCLS block (hair / cloth physics and colliders) of exported models next to their glb.

  python tools\\acscls.py --name MIS_hair_07 --name KAS_MIS_za_16_a
  python tools\\acscls.py --all              (every exported model that has one)
  python tools\\acscls.py --dump MIS_hair_07 (chains and colliders as text)

out\\models\\<category>\\<group>\\<name>.acscls is the block exactly as stored in the TMC: the game
reads it in place by offsets (阶段总结.md 15), so the viewer does too. glb node i is TMC node i.

Layout (every sub-block has the TMC block header: +0x10 size, +0x14 count, +0x20 table offset):
  +0x40 u32[5] entry offsets: 0 chains, 1 colliders, 2, 3 node lists, 4 chain starts
  entry 0: +0x30 a block of (type, node, class hash) triples, table = one block per chain
  entry 1: +0x30 a block of (file type, node, id) triples (2 ellipsoid, 1 cylinder), then
           0x40-byte definitions: euler xyz, radii xyz, offset xyz 1, u32 node, u32 id
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import load_index, read_inflated  # noqa: E402
from tmc import Block, Tmc  # noqa: E402


def acscls_block(tmc):
    for off in tmc.root.entries():
        if off and Block(tmc.buf, off).name == "ACSCLS":
            block = Block(tmc.buf, off)
            return tmc.buf[off:off + block.size]
    return None


def sidecar(glb_path):
    return os.path.splitext(glb_path)[0] + ".acscls"


def write_sidecar(tmc, glb_path):
    data = acscls_block(tmc)
    if data is None:
        return False
    with open(sidecar(glb_path), "wb") as handle:
        handle.write(data)
    return True


def dump(data, names):
    u32 = lambda o, n=1: struct.unpack_from("<%dI" % n, data, o)
    f32 = lambda o, n=1: struct.unpack_from("<%df" % n, data, o)
    name = lambda i: names[i] if i < len(names) else str(i)
    entries = u32(0x40, 5)
    e0, e1 = entries[0], entries[1]
    count, = u32(e0 + 0x14)
    head = e0 + 0x30
    hcount, htable = u32(head + 0x14)[0], u32(head + 0x20)[0]
    offs = u32(e0 + u32(e0 + 0x20)[0], count)
    for i in range(hcount):
        ty, node, h = u32(head + htable + 12 * i, 3)
        c = e0 + offs[i]
        n_sub = u32(c + 0x14)[0]
        print("chain %2d type %d %08x %-28s substeps %d fixed %d subblocks %d" % (
            i, ty, h, name(node), *struct.unpack_from("<2H", data, c + 0x94), n_sub))
    ccount, = u32(e1 + 0x14)
    chead = e1 + 0x30
    ctable = u32(chead + 0x20)[0]
    defs = u32(e1 + u32(e1 + 0x20)[0], ccount)
    for i in range(ccount):
        ty, node, ident = u32(chead + ctable + 12 * i, 3)
        d = e1 + defs[i]
        print("collider %2d file type %d %08x %-24s euler %s radii %s offset %s" % (
            i, ty, ident, name(u32(d + 0x30)[0]), ["%.3f" % v for v in f32(d, 3)],
            ["%.4f" % v for v in f32(d + 0x10, 3)], ["%.4f" % v for v in f32(d + 0x20, 3)]))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--dump", help="print the chains and colliders of one TMC")
    args = parser.parse_args()
    tmcs, tmcl = load_index()
    if args.dump:
        row = next(r for r in tmcs if r["name"] == args.dump)
        tmc = Tmc(read_inflated(row))
        data = acscls_block(tmc)
        if data is None:
            raise SystemExit("no ACSCLS")
        return dump(data, [n.name for n in tmc.nodes])
    if not args.all and not args.name:
        parser.error("give --name, --all or --dump")
    names = layout.out_names(tmcs)
    wanted = set(args.name)
    written = 0
    for row in tmcs:
        if not args.all and row["name"] not in wanted:
            continue
        path = layout.model_path(layout.category_of(row["hash"], tmcl["types"]), layout.group_of(row["name"]),
                                 names[row["hash"]])
        if not os.path.exists(path):
            continue
        try:
            tmc = Tmc(read_inflated(row))
        except (KeyError, ValueError, struct.error):
            continue
        if write_sidecar(tmc, path):
            written += 1
            if not args.all:
                print(layout.rel(sidecar(path)))
    print("acscls written", written)


if __name__ == "__main__":
    main()
