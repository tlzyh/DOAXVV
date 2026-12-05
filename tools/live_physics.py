# -*- coding: utf-8 -*-
"""Find the game objects that use the loaded ACSCLS blocks, read-only (elevated).

  python tools\\live_physics.py refs [--span 0x200] [--levels 2]
  python tools\\live_physics.py chains [--span 0x200]   (code pointers per chain type, out\\live_physics_chains.txt)
  python tools\\live_physics.py objects [TYPE]   (solver objects of a chain type, default 3 = hair)
  python tools\\live_physics.py find ACSCLS hex:5c8f623f5c8f623f ...   (context to out\\live_physics_find.txt)

Every TMC block is loaded verbatim, so each ACSCLS block in memory starts with
"ACSCLS\\0\\0" + 00 00 01 01 30 00 00 00. refs finds them all, then every 8-byte
pointer into one of them, and around each pointer the qwords that point into
DOAX_VV.exe (vtables and code), printed as Ghidra addresses (image base
0x140000000). --levels follows pointers to the objects found, one more level each.
Opens the process with QUERY_INFORMATION | VM_READ. Writes out\\live_physics_refs.txt.
"""
import argparse
import ctypes
import os
import sys
from ctypes import wintypes

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import live_names as L  # noqa: E402

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "out")
GHIDRA_BASE = 0x140000000
HEADER = b"ACSCLS\0\0\0\0\x01\x01\x30\0\0\0"

psapi = ctypes.WinDLL("psapi", use_last_error=True)


def module(handle):
    mods = (wintypes.HMODULE * 1024)()
    need = wintypes.DWORD()
    psapi.EnumProcessModulesEx(handle, mods, ctypes.sizeof(mods), ctypes.byref(need), 3)

    class MI(ctypes.Structure):
        _fields_ = [("base", ctypes.c_void_p), ("size", wintypes.DWORD), ("entry", ctypes.c_void_p)]

    name = ctypes.create_unicode_buffer(260)
    for m in mods[:need.value // ctypes.sizeof(wintypes.HMODULE)]:
        psapi.GetModuleBaseNameW(handle, ctypes.c_void_p(m), name, 260)
        if name.value.lower() == "doax_vv.exe":
            info = MI()
            psapi.GetModuleInformation(handle, ctypes.c_void_p(m), ctypes.byref(info), ctypes.sizeof(info))
            return info.base, info.size
    sys.exit("DOAX_VV.exe module not found")


def chunks(handle, step=64 << 20, overlap=0x100):
    """(address, bytes) over all readable memory, big regions in overlapping pieces."""
    for base, size in L.regions(handle, 1 << 40):
        for off in range(0, size, step):
            blob = L.read(handle, base + off, min(step + overlap, size - off))
            if blob:
                yield base + off, blob


def scan_blocks(handle):
    found = []
    for base, blob in chunks(handle, overlap=0):
        p = blob.find(HEADER)
        while p >= 0:
            bsize = int.from_bytes(blob[p + 0x10:p + 0x14], "little")
            found.append((base + p, bsize))
            p = blob.find(HEADER, p + 1)
    return found


def scan_pointers(handle, ranges):
    """Addresses of qwords whose value falls in one of ranges [(lo, hi)]."""
    lo = np.array([r[0] for r in ranges], dtype=np.uint64)
    hi = np.array([r[1] for r in ranges], dtype=np.uint64)
    order = np.argsort(lo)
    lo, hi = lo[order], hi[order]
    hits = []
    for base, blob in chunks(handle, overlap=0):
        q = np.frombuffer(blob, dtype="<u8", count=len(blob) // 8)
        k = np.searchsorted(lo, q, side="right") - 1
        ok = (k >= 0) & (q < hi[np.clip(k, 0, None)])
        for i in np.nonzero(ok)[0]:
            hits.append((base + int(i) * 8, int(q[i]), int(order[k[i]])))
    return hits


def describe(handle, addr, span, mod_lo, mod_hi):
    blob = L.read(handle, addr - span, 2 * span) or b""
    out = []
    for i in range(0, len(blob) - 7, 8):
        v = int.from_bytes(blob[i:i + 8], "little")
        if mod_lo <= v < mod_hi:
            out.append("%+#x->%x" % (i - span, v - mod_lo + GHIDRA_BASE))
    return out


def chain_table(handle, a):
    """[(type, node, class hash, lo, hi)] of the chains in the ACSCLS block at a."""
    head = L.read(handle, a, 0x60)
    e0 = a + int.from_bytes(head[0x40:0x44], "little")
    blk = L.read(handle, e0, 0x60)
    count = int.from_bytes(blk[0x14:0x18], "little")
    table = int.from_bytes(blk[0x20:0x24], "little")
    hdr = L.read(handle, e0 + 0x30, 0x30)
    hc = int.from_bytes(hdr[0x14:0x18], "little")
    ht = int.from_bytes(hdr[0x20:0x24], "little")
    if count != hc or not 0 < count < 512:
        return []
    trip = np.frombuffer(L.read(handle, e0 + 0x30 + ht, 12 * hc), dtype="<u4").reshape(-1, 3)
    offs = np.frombuffer(L.read(handle, e0 + table, 4 * count), dtype="<u4")
    out = []
    for (ty, node, h), off in zip(trip, offs):
        lo = e0 + int(off)
        size = int.from_bytes(L.read(handle, lo + 0x10, 4), "little")
        out.append((int(ty), int(node), int(h), lo, lo + size))
    return out


def chains(handle, span):
    """Per chain type: the code pointers found around objects that point into its chains."""
    import collections
    mod_lo, mod_size = module(handle)
    mod_hi = mod_lo + mod_size
    all_chains = []
    for a, s in scan_blocks(handle):
        if mod_lo <= a < mod_hi:
            continue
        for c in chain_table(handle, a):
            all_chains.append((a,) + c)
    ranges = [(c[4], c[5]) for c in all_chains]
    hits = scan_pointers(handle, ranges)
    per_type = collections.defaultdict(collections.Counter)
    objects = collections.defaultdict(int)
    lines = ["chains %d pointers %d" % (len(all_chains), len(hits))]
    examples = {}
    for where, value, k in hits:
        a, ty, node, h, lo, hi = all_chains[k]
        key = (ty, h)
        objects[key] += 1
        for d in describe(handle, where, span, mod_lo, mod_hi):
            per_type[key][d.split("->")[1]] += 1
        if key not in examples:
            examples[key] = (where, value - lo, L.read(handle, where - span, 2 * span) or b"")
    for key in sorted(per_type):
        ty, h = key
        lines.append("\ntype %d hash %08x  pointers %d" % (ty, h, objects[key]))
        for v, n in per_type[key].most_common(30):
            lines.append("   %s x%d" % (v, n))
        where, off, blob = examples[key]
        lines.append("  example ptr at %#x -> chain +%#x" % (where, off))
        for i in range(0, len(blob), 0x20):
            lines.append("    %+05x %s" % (i - span, blob[i:i + 0x20].hex(" ", 8)))
    path = os.path.join(OUT, "live_physics_chains.txt")
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print("\n".join(l for l in lines if l.startswith(("chains", "\ntype", "type"))))
    print("->", path)


def raw(blobs, size):
    out = np.zeros((len(blobs), size), np.uint8)
    for i, b in enumerate(blobs):
        out[i, :len(b)] = np.frombuffer(b[:size], np.uint8)
    return out


def objects(handle, want_type):
    """Dump the solver objects of one chain type: the object's +0x300 is the chain sub-block.

    Writes out\\live_physics_obj_<type>.npz: per object its address, chain type / node /
    hash, 0x400 bytes of the object and the particle array (+0x310, +0x318 particles of 0x90).
    """
    mod_lo, mod_size = module(handle)
    mod_hi = mod_lo + mod_size
    found = []
    blocks = scan_blocks(handle)
    for a, s in blocks:
        if not mod_lo <= a < mod_hi:
            found += [c for c in chain_table(handle, a) if c[0] == want_type]
    starts = {c[3]: c for c in found}
    hits = scan_pointers(handle, [(lo, lo + 1) for lo in starts])
    rows = []
    for where, value, _k in hits:
        base = where - 0x300
        obj = L.read(handle, base, 0x400)
        if not obj:
            continue
        count = int.from_bytes(obj[0x318:0x31c], "little")
        parts_at = int.from_bytes(obj[0x310:0x318], "little")
        dt = np.frombuffer(obj[0x220:0x224], dtype="<f4")[0]
        if not (0 < count < 512 and parts_at and 0 < dt <= 10):
            continue
        parts = L.read(handle, parts_at, count * 0x90) or b""
        ty, node, h, lo, hi = starts[value]
        rows.append((base, ty, node, h, obj, parts))
        print("object %#x chain node %d hash %08x particles %d dt %.5f" % (base, node, h, count, dt))
    # colliders of the same skeletons: +0x7c0 definition, +0x7c8 skeleton, +0x7d0 id, +0x7d4.. flags,
    # +0x7e0 type 1 ellipsoid / 2 cylinder / 3 box
    skeletons = sorted({int.from_bytes(r[4][0x308:0x310], "little") for r in rows})
    colliders = []
    for where, value, _k in scan_pointers(handle, [(s, s + 1) for s in skeletons]):
        base = where - 0x7c8
        obj = L.read(handle, base, 0x800)
        if not obj or int.from_bytes(obj[0x7e0:0x7e8], "little") not in (1, 2, 3):
            continue
        define = int.from_bytes(obj[0x7c0:0x7c8], "little")
        colliders.append((base, value, obj, define, L.read(handle, define, 0x80) or b""))
        print("collider %#x type %d skeleton %#x id %08x flags %s def %#x" % (
            base, obj[0x7e0], value, int.from_bytes(obj[0x7d0:0x7d4], "little"), obj[0x7d4:0x7d8].hex(), define))
    np.savez(os.path.join(OUT, "live_physics_obj_%d.npz" % want_type),
             base=np.array([r[0] for r in rows], dtype=np.uint64),
             node=np.array([r[2] for r in rows]), hash=np.array([r[3] for r in rows], dtype=np.uint32),
             obj=raw([r[4] for r in rows], 0x400),
             parts=np.array([np.frombuffer(r[5], np.uint8) for r in rows] + [None], dtype=object)[:-1],
             col_base=np.array([c[0] for c in colliders], dtype=np.uint64),
             col_obj=raw([c[2] for c in colliders], 0x800),
             col_def_at=np.array([c[3] for c in colliders], dtype=np.uint64),
             col_def=raw([c[4] for c in colliders], 0x80),
             blocks=np.array([a for a, _s in blocks], dtype=np.uint64), allow_pickle=True)
    print("objects", len(rows), "colliders", len(colliders))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("cmd", choices=["refs", "find", "chains", "objects"])
    ap.add_argument("needles", nargs="*", help="find: ascii strings or hex:bytes")
    ap.add_argument("--span", type=lambda s: int(s, 0), default=0x200)
    ap.add_argument("--levels", type=int, default=2)
    args = ap.parse_args()
    pid = L.find_pid()
    if pid is None:
        sys.exit("DOAX_VV.exe is not running")
    handle = L.k32.OpenProcess(0x0410, False, pid)
    if not handle:
        sys.exit("OpenProcess failed, error %d (run elevated)" % ctypes.get_last_error())
    lines = []
    if args.cmd == "find":
        try:
            mod_lo, mod_size = module(handle)
            for n in args.needles:
                pat = bytes.fromhex(n[4:]) if n.startswith("hex:") else n.encode()
                count = 0
                for base, blob in chunks(handle):
                    p = blob.find(pat)
                    while 0 <= p < (64 << 20) and count < 200:
                        count += 1
                        ctx = blob[p:p + 0x60]
                        lines.append("%s at %#x (region %#x)\n  %s" % (n, base + p, base, ctx.hex(" ", 4)))
                        p = blob.find(pat, p + 1)
                lines.append("%s: %d hits" % (n, count))
        finally:
            L.k32.CloseHandle(handle)
        path = os.path.join(OUT, "live_physics_find.txt")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write("\n".join(lines) + "\n")
        print("\n".join(l for l in lines if "hits" in l))
        return
    if args.cmd in ("chains", "objects"):
        try:
            if args.cmd == "objects":
                return objects(handle, int(args.needles[0]) if args.needles else 3)
            return chains(handle, args.span)
        finally:
            L.k32.CloseHandle(handle)
    try:
        mod_lo, mod_size = module(handle)
        mod_hi = mod_lo + mod_size
        lines.append("module %#x size %#x" % (mod_lo, mod_size))
        blocks = scan_blocks(handle)
        lines.append("ACSCLS blocks %d" % len(blocks))
        for a, s in blocks:
            lines.append("  block %#x size %#x" % (a, s))
        ranges = [(a, a + s) for a, s in blocks]
        for level in range(args.levels):
            hits = scan_pointers(handle, ranges)
            lines.append("\nlevel %d: %d pointers" % (level, len(hits)))
            nxt = []
            for where, value, k in hits:
                lo = ranges[k][0]
                lines.append("ptr at %#x -> range %d +%#x   %s" % (
                    where, k, value - lo, " ".join(describe(handle, where, args.span, mod_lo, mod_hi))))
                nxt.append((where - args.span, where + 8))
            if not nxt or len(nxt) > 20000:
                break
            ranges = nxt
    finally:
        L.k32.CloseHandle(handle)
    path = os.path.join(OUT, "live_physics_refs.txt")
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print("\n".join(lines[:40]))
    print("->", path)


if __name__ == "__main__":
    main()
