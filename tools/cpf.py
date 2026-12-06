# -*- coding: utf-8 -*-
"""Write the raw cpf block (per-node custom parameters, e.g. the assist bones) of exported models next to their glb.

  python tools\\cpf.py --name KAS_MIS_za_16_a
  python tools\\cpf.py --all              (every exported model that has one)
  python tools\\cpf.py --dump KAS_MIS_za_16_a [--all-nodes]   (named parameters as text)

out\\models\\<category>\\<group>\\<name>.cpf is the block exactly as stored in the TMC; the game looks the
parameters up in place (阶段总结.md 15), so the viewer does too. glb node i is TMC node i.

Layout (every sub-block has the TMC block header: +0x10 size, +0x14 count, +0x20 table offset):
  cpf entries: 0 nodecp, 1 matecp
  nodecp: one entry per node, 0 = none, else a customp block
  customp: entries (u32 type, value): 0 bool, 1 int, 2 float, 3 string (inline, NUL-terminated);
           +0x28 table of (u32 key hash, u32 entry index) sorted by hash. The hash is FNV-1 (multiply,
           then xor) of the parameter name; the names are the exe's table 0x143aaaaf0.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import load_index, read_inflated  # noqa: E402
from tmc import Block, Tmc  # noqa: E402

# the assist bone parameters of the exe's name table (indices 3-9, 21, 22)
NAMES = ["ASSIST_BONE_PERCENT", "ASSIST_BONE_TYPE", "ASSIST_BONE_BASE_NODE", "ASSIST_BONE_SUB_NODE",
         "ASSIST_BONE_BASE_NODE_NAME", "ASSIST_BONE_SUB_NODE_NAME", "ASSIST_BONE_TWSIT_SCL",
         "ASSIST_BONE_TRANS_USE", "ASSIST_BONE_TRANS_PERCENT"]


def key_hash(name):
    h = 0x811c9dc5
    for c in name.encode():
        h = ((h * 0x1000193) & 0xffffffff) ^ c
    return h


def cpf_block(tmc):
    for off in tmc.root.entries():
        if off and Block(tmc.buf, off).name == "cpf":
            return tmc.buf[off:off + Block(tmc.buf, off).size]
    return None


def sidecar(glb_path):
    return os.path.splitext(glb_path)[0] + ".cpf"


def write_sidecar(tmc, glb_path):
    data = cpf_block(tmc)
    if data is None:
        return False
    with open(sidecar(glb_path), "wb") as handle:
        handle.write(data)
    return True


def node_params(data):
    """{node index: {key hash: (type, value)}} of the nodecp entry."""
    u32 = lambda o: struct.unpack_from("<I", data, o)[0]
    nodecp = u32(u32(0x20))
    out = {}
    count, table = u32(nodecp + 0x14), u32(nodecp + 0x20)
    for node in range(count):
        rel = u32(nodecp + table + 4 * node)
        if not rel:
            continue
        cp = nodecp + rel
        n, entries, keys = u32(cp + 0x14), u32(cp + 0x20), u32(cp + 0x28)
        params = {}
        for k in range(n):
            h, index = struct.unpack_from("<II", data, cp + keys + 8 * k)
            e = cp + u32(cp + entries + 4 * index)
            typ = u32(e)
            if typ == 2:
                value = struct.unpack_from("<f", data, e + 4)[0]
            elif typ == 3:
                value = data[e + 4:data.index(b"\0", e + 4)].decode("latin1")
            else:
                value = struct.unpack_from("<i", data, e + 4)[0]
            params[h] = (typ, value)
        out[node] = params
    return out


def dump(data, names, all_nodes):
    by_hash = {key_hash(n): n.replace("ASSIST_BONE_", "") for n in NAMES}
    for node, params in node_params(data).items():
        name = names[node] if node < len(names) else str(node)
        if not all_nodes and not any(h in by_hash for h in params):
            continue
        text = []
        for h, (typ, value) in params.items():
            if typ == 1 and by_hash.get(h, "").endswith("NODE") and 0 <= value < len(names):
                value = names[value]
            elif typ == 2:
                value = round(value, 4)
            elif typ == 3:
                value = repr(value)
            text.append("%s=%s" % (by_hash.get(h, "%08x" % h), value))
        print("%3d %-24s %s" % (node, name, " ".join(text)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--dump", help="print the parameters of one TMC")
    parser.add_argument("--all-nodes", action="store_true", help="with --dump: not only the assist bones")
    args = parser.parse_args()
    tmcs, tmcl = load_index()
    if args.dump:
        row = next(r for r in tmcs if r["name"] == args.dump)
        tmc = Tmc(read_inflated(row))
        data = cpf_block(tmc)
        if data is None:
            raise SystemExit("no cpf")
        return dump(data, [n.name for n in tmc.nodes], args.all_nodes)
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
    print("cpf written", written)


if __name__ == "__main__":
    main()
