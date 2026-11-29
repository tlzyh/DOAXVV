# -*- coding: utf-8 -*-
"""Which clip of its motion banks the game plays for each mot row.

  python tools\\motion_clips.py [--workers N]

Every mot row (out\\catalog\\motion_sets.csv) lists, besides its char_dat banks, one
archive type 5 file: the motion script table of the character (most characters own
one, shared by the rows of their big common body bank) or the generic one
(e7eb7982f872..., one script for every row with a dedicated bank). Layout:
  +0xa8 u32  offset of the script table: u64 offset per motion number
  +0xc0 u32  offset of the clip table: u32 clip id per motion number (= script end)
  both tables have (clip table - script table) / 8 entries, indexed by motion number
A script is a list of u32 opcodes with their arguments, ending in 0xffffffff:
  d1 <clip id> 1      play this clip (scripts of the common bank)
  112 1               play clip id 0 (scripts of dedicated banks)
  d3 <clip id>        clip to go on with afterwards (10 = idle)
  d2 <frame>          later opcodes act from this frame on (df <id> = expression, ...)
Clip ids are looked up in entry [5] of each bank (motion.clip_lookup); face banks
often lack the body's id and the dedicated banks hold variants of clip id 0.

Writes
  out\\catalog\\motion_clips.csv  id, char, row, number, script, clip, next, found, program
      found: yes / no (the body bank has no such clip id) / - (no body bank)
  out\\catalog\\clip_keys.csv     hash, bank, root, keys ("clip id:clip index ...")
"""
import argparse
import csv
import multiprocessing
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402
from export_gltf import read_inflated  # noqa: E402
from motion import clip_lookup, motion_bases, motion_name  # noqa: E402

SCRIPT_TYPE = "5"
END = 0xFFFFFFFF
PLAY, PLAY_FIRST, THEN = 0xD1, 0x112, 0xD3
MAX_WORDS = 256


def script_table(buf):
    """(clip table, script offsets) of a type 5 file."""
    scripts, clips = struct.unpack_from("<I", buf, 0xA8)[0], struct.unpack_from("<I", buf, 0xC0)[0]
    count = (clips - scripts) // 8
    return (struct.unpack_from("<%dI" % count, buf, clips),
            struct.unpack_from("<%dQ" % count, buf, scripts))


def program(buf, offsets, number):
    """Script words of one motion number (up to the next script, without trailing padding)."""
    start = offsets[number]
    later = [o for o in offsets if o > start]
    stop = min(min(later) if later else len(buf), start + 4 * MAX_WORDS)
    words = list(struct.unpack_from("<%dI" % ((stop - start) // 4), buf, start))
    if END in words:
        words = words[:words.index(END) + 1]
    while words and words[-1] == 0:
        words.pop()
    return words


def clip_of(words):
    """(clip id, next clip id or None) from the head of a script."""
    if not words:
        return 0, None
    clip, at = (words[1], 3) if words[0] == PLAY and len(words) > 1 else (0, 2)
    then = words[at + 1] if len(words) > at + 1 and words[at] == THEN else None
    return clip, then


def bank_keys(row):
    try:
        buf = read_inflated(row)
        return row["hash"], [(motion_name(buf, b), clip_lookup(buf, b)) for b in motion_bases(buf)]
    except Exception as exc:  # noqa: BLE001 - one bad file must not stop the table
        return row["hash"], "error: %s" % exc


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 2) - 1))
    args = ap.parse_args()

    index = {}
    for r in sorted(csv.DictReader(open(layout.INDEX, encoding="utf-8")), key=lambda r: os.path.isabs(r["folder"])):
        index.setdefault(r["hash"], r)
    types = layout.directory_types()
    sets = list(csv.DictReader(open(os.path.join(layout.CATALOG, "motion_sets.csv"), encoding="utf-8-sig")))

    banks = sorted({h for r in sets for h, k in zip(r["banks"].split(), r["kinds"].split())
                    if k != "?" and h in index and index[h]["magic"] == "char_dat"})
    print("char_dat files", len(banks), flush=True)
    keys = {}
    with multiprocessing.Pool(args.workers) as pool:
        for n, (h, result) in enumerate(pool.imap_unordered(bank_keys, [index[h] for h in banks], 8), 1):
            if isinstance(result, str):
                print(" ", h[:16], result)
            else:
                keys[h] = result
            if n % 500 == 0:
                print("files", n, "/", len(banks), flush=True)
    with open(os.path.join(layout.CATALOG, "clip_keys.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(("hash", "bank", "root", "keys"))
        for h in sorted(keys):
            for b, (root, lookup) in enumerate(keys[h]):
                w.writerow((h, b, root, " ".join("%d:%d" % kv for kv in sorted(lookup.items()))))

    scripts = {}
    out, stats = [], {}
    for r in sets:
        hashes, kinds = r["banks"].split(), r["kinds"].split()
        number = int(r["id"], 16) >> 16
        found = []
        for h in hashes:
            if types.get(h) != SCRIPT_TYPE or h not in index:
                continue
            if h not in scripts:
                buf = read_inflated(index[h])
                scripts[h] = (buf,) + script_table(buf)
            buf, clips, offsets = scripts[h]
            words = program(buf, offsets, number) if number < len(offsets) else []
            found.append((h, words))
        found.sort(key=lambda f: not (f[1] and f[1][0] == PLAY))
        script, words = found[0] if found else ("", [])
        clip, then = clip_of(words)
        body = [h for h, k in zip(hashes, kinds) if k == "body" and h in keys]
        lookup = next((lk for root, lk in keys[body[0]] if root == "MOT00_Hips"), {}) if body else None
        state = "-" if lookup is None else "yes" if clip in lookup else "no"
        stats[state] = stats.get(state, 0) + 1
        out.append({"id": r["id"], "char": r["char"], "row": r["row"], "number": number, "script": script,
                    "clip": clip, "next": "" if then is None else then, "found": state,
                    "program": " ".join("%x" % v for v in words)})
    with open(os.path.join(layout.CATALOG, "motion_clips.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.DictWriter(fh, ("id", "char", "row", "number", "script", "clip", "next", "found", "program"))
        w.writeheader()
        w.writerows(out)
    print("rows", len(out), "body clip found:", stats)


if __name__ == "__main__":
    main()
