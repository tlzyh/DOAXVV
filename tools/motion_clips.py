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
A script is a list of u32 opcodes, each followed by a fixed number of arguments
(ARITY), ending in 0xffffffff:
  d1 <clip id> 1      play this clip (scripts of the common bank)
  112 1               play clip id 0 (scripts of dedicated banks)
  d3 <clip id>        clip to go on with afterwards (10 = idle)
  d4                  loop the clip
  d2 <frame>          the following opcodes act from this frame of the clip on
  df <clip id>        expression: clip id of the face bank
Clip ids are looked up in entry [5] of each bank (motion.clip_lookup); the
dedicated banks hold variants of clip id 0.

ARITY was voted from the scripts themselves (the count after which the next word
is an opcode again); with it 25623 of the 25636 scripts parse up to 0xffffffff.
Opcodes seen fewer than ~20 times are guesses.

Writes
  out\\catalog\\motion_clips.csv  id, char, row, number, script, clip, next, loop, faces, found, program
      loop: 1 if the script loops (d4); faces: "frame:face clip id ..." (df);
      found: yes / no (the body bank has no such clip id) / - (no body bank)
  out\\catalog\\clip_keys.csv     hash, bank, root, keys ("clip id:clip index ..."), also for the
      generic pose bank and the hand shapes (tools\\pose_cards.py), which no mot row lists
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
from pose_cards import HAND_BANK, POSE_BANK  # noqa: E402

SCRIPT_TYPE = "5"
END = 0xFFFFFFFF
PLAY, PLAY_FIRST, AT, THEN, LOOP, FACE = 0xD1, 0x112, 0xD2, 0xD3, 0xD4, 0xDF
MAX_WORDS = 4096
ARITY = {int(op, 16): int(n) for op, n in (t.split(":") for t in """
    85:0 86:0 90:0 91:0 96:0 9b:0 9c:0 a0:9 a1:0 a2:0 a3:0 a4:0 a5:0 aa:0 ab:0 ac:0 ad:0 ae:0 af:0 b1:0
    b3:0 b4:0 b5:0 b6:0 ba:0 be:0 bf:1 c0:0 c1:0 c2:0 c3:0 c4:0 c6:0 c8:0 c9:0 d1:2 d2:1 d3:1 d4:0 d6:0
    d8:1 d9:0 da:1 dc:0 dd:2 de:3 df:1 e0:2 e1:1 e2:1 e3:1 e7:1 f0:0 f2:1 f4:0 f7:1 f8:1 fe:1 102:1 103:1
    104:0 105:0 108:1 10a:1 10b:1 10c:1 112:1 119:1 123:1 124:1 125:2 127:0 128:0 129:0 12f:2 130:2 131:1
    132:5 133:6 134:5 135:1 136:0 139:1 13a:1 13b:1 13c:1 13e:0 140:0 141:2 142:4 143:1 144:1 146:1 14d:1
    152:6 156:2 157:1 158:0 159:0 15a:0 15e:1 15f:1 160:1 161:8 162:2 163:2 164:1 167:2 168:3 16f:0 170:2
    171:0 172:1 173:6 174:7 175:0 176:3 178:0 179:0 17b:3 17d:0 17e:0 182:0 183:1 184:1 186:4 187:3 189:1
    18a:1 18b:0 18c:0 18d:0 18e:0 18f:1 191:2 193:0 194:2 195:1 196:2 198:2 19c:1 19d:7 19e:0 1a1:1 1a2:3
    1a3:0 1a4:0 1a6:2 1a7:0 1a9:2 1ab:1 1ad:0 1ae:1 1b1:0 1b3:3 1b4:1 1c1:1 1c2:1 1c3:0 1cb:1 1cc:2 1cd:2
    1ce:2 1d0:6 1f4:1""".split())}


def script_table(buf):
    """(clip table, script offsets) of a type 5 file."""
    scripts, clips = struct.unpack_from("<I", buf, 0xA8)[0], struct.unpack_from("<I", buf, 0xC0)[0]
    count = (clips - scripts) // 8
    return (struct.unpack_from("<%dI" % count, buf, clips),
            struct.unpack_from("<%dQ" % count, buf, scripts))


def program(buf, offsets, number):
    """[(opcode, args)] of one motion number's script, up to 0xffffffff or an unknown opcode."""
    pos = offsets[number]
    stop = min(len(buf), pos + 4 * MAX_WORDS)
    out = []
    while pos + 4 <= stop:
        op = struct.unpack_from("<I", buf, pos)[0]
        if op not in ARITY:
            break
        n = ARITY[op]
        out.append((op, struct.unpack_from("<%dI" % n, buf, pos + 4)))
        pos += 4 + 4 * n
    return out


def summary(instructions):
    """(clip id, next clip id or None, loops, [(frame, face clip id)])."""
    clip, then, loop, faces, frame = None, None, False, [], 0
    for op, args in instructions:
        if op == PLAY and clip is None:
            clip = args[0]
        elif op == THEN and then is None:
            then = args[0]
        elif op == LOOP:
            loop = True
        elif op == AT:
            frame = args[0]
        elif op == FACE:
            faces.append((frame, args[0]))
    return clip or 0, then, loop, faces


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
                    if k != "?" and h in index and index[h]["magic"] == "char_dat"} | {POSE_BANK, HAND_BANK})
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
            found.append((h, program(buf, offsets, number) if number < len(offsets) else []))
        found.sort(key=lambda f: not (f[1] and f[1][0][0] == PLAY))
        script, instructions = found[0] if found else ("", [])
        clip, then, loop, faces = summary(instructions)
        words = [w for op, args in instructions for w in (op,) + args]
        body = [h for h, k in zip(hashes, kinds) if k == "body" and h in keys]
        lookup = next((lk for root, lk in keys[body[0]] if root == "MOT00_Hips"), {}) if body else None
        state = "-" if lookup is None else "yes" if clip in lookup else "no"
        stats[state] = stats.get(state, 0) + 1
        out.append({"id": r["id"], "char": r["char"], "row": r["row"], "number": number, "script": script,
                    "clip": clip, "next": "" if then is None else then, "loop": int(loop),
                    "faces": " ".join("%d:%d" % f for f in faces), "found": state,
                    "program": " ".join("%x" % v for v in words)})
    with open(os.path.join(layout.CATALOG, "motion_clips.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.DictWriter(fh, ("id", "char", "row", "number", "script", "clip", "next", "loop", "faces", "found",
                                "program"))
        w.writeheader()
        w.writerows(out)
    print("rows", len(out), "body clip found:", stats)


if __name__ == "__main__":
    main()
