# -*- coding: utf-8 -*-
"""Which game resource files DOAX_VV.exe opens while you click through the game (elevated).

  python tools\\live_fileio.py start          start recording file I/O (Windows wpr, FileIO profile)
  python tools\\live_fileio.py stop [TAG]     stop, convert, list the resources opened
  python tools\\live_fileio.py parse TAG [PID]   list again from out\\fileio\\TAG.csv

Only records: wpr.exe traces file activity of the whole system, tracerpt.exe converts the
trace to CSV. Every resource is one file DX11_data\\<COMMON|HIGH>\\<hash>; the game keeps
about a thousand of them open, so a click shows up as FileIo Read events (no path, only
the file key) and the FileRundown / FileCreate / Create events give key -> path. The first
read of a char_dat after a click tells which motion bank that click loaded.

Writes out\\fileio\\TAG.etl, TAG.csv (tracerpt output) and TAG_resources.csv: one row per
resource the game read, in order of its first read (seconds from the first read, root,
hash, magic, reads, bytes, motion rows using it as "char:number:kind ...").
"""
import collections
import csv
import datetime
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402

OUT = os.path.join(layout.OUT, "fileio")
RESOURCE = re.compile(r"DX11_data\\(COMMON|HIGH)\\([0-9a-f]{64})", re.I)


def game_pid():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq DOAX_VV.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for row in out.splitlines():
        if "DOAX_VV" in row:
            return int(row.split(",")[1].strip('"'))
    return None


def parse(tag, pid=None):
    pid = pid or game_pid()
    if pid is None:
        sys.exit("DOAX_VV.exe is not running; pass its pid: parse TAG PID")
    pid_text = "0x%08X" % pid
    index = {}
    for r in csv.DictReader(open(layout.INDEX, encoding="utf-8")):
        index.setdefault(r["hash"], r)
    users = collections.defaultdict(list)
    for r in csv.DictReader(open(os.path.join(layout.CATALOG, "motion_sets.csv"), encoding="utf-8-sig")):
        for h, k in zip(r["banks"].split(), r["kinds"].split()):
            users[h].append("%s:%d:%s" % (r["char"], int(r["id"], 16) >> 16, k))
    names, reads = {}, []
    with open(os.path.join(OUT, tag + ".csv"), encoding="utf-8", errors="replace") as fh:
        next(fh)
        for line in fh:
            f = [x.strip() for x in line.split(",")]
            if len(f) < 20 or f[0] != "FileIo":
                continue
            if f[1] in ("FileRundown", "FileCreate", "Create"):
                m = RESOURCE.search(line)
                if m:
                    for key in f[19:23]:
                        if key.startswith("0xFFFF"):
                            names[key] = (m.group(1).upper(), m.group(2).lower())
            elif f[1] == "Read" and f[9] == pid_text:
                # Offset, IrpPtr, FileObject, FileKey, TTID, IoSize, IoFlags
                reads.append((int(f[16]), f[21], f[22], int(f[24]) if f[24].isdigit() else 0))
    first = {}
    for t, obj, key, size in sorted(reads):
        name = names.get(key) or names.get(obj)
        if not name:
            continue
        entry = first.setdefault(name, [t, 0, 0])
        entry[1] += 1
        entry[2] += size
    t0 = min((v[0] for v in first.values()), default=0)
    out = []
    for (root, h), (t, n, size) in sorted(first.items(), key=lambda kv: kv[1][0]):
        out.append(("%.3f" % ((t - t0) / 1e7), root, h, index.get(h, {}).get("magic", ""), n, size,
                    " ".join(users.get(h, []))))
    path = os.path.join(OUT, tag + "_resources.csv")
    with open(path, "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(("seconds", "root", "hash", "magic", "reads", "bytes", "motion_rows"))
        w.writerows(out)
    print("game reads", len(reads), "resources", len(out), "->", path)
    for s, root, h, magic, n, size, rows in out:
        if magic == "char_dat":
            print(" ", s, h[:12], n, size, rows[:120])


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    os.makedirs(OUT, exist_ok=True)
    if cmd == "start":
        subprocess.run(["wpr", "-start", "FileIO", "-filemode"], check=True)
        print("recording")
    elif cmd == "stop":
        tag = sys.argv[2] if len(sys.argv) > 2 else datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        etl = os.path.join(OUT, tag + ".etl")
        subprocess.run(["wpr", "-stop", etl], check=True)
        subprocess.run(["tracerpt", etl, "-o", os.path.join(OUT, tag + ".csv"), "-of", "CSV", "-y"], check=True)
        parse(tag)
    elif cmd == "parse":
        parse(sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else None)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
