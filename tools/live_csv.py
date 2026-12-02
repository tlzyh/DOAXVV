# -*- coding: utf-8 -*-
"""Dump the server master tables the running game holds as decrypted CSV text, read-only.

  python tools\\live_csv.py [--min-rows 20] [--max-region-mb 256]   (elevated)

The master data the game downloads (production/csv/19/<md5>, encrypted on the CDN) sits in
the heap as header-less CSV text: quoted fields, empty ones unquoted, CRLF, first field a
number ("1","1507880",,"4"). The heap cuts a table into pieces of a few hundred bytes, so
rows are matched one by one and rows with the same field count that follow each other
within --gap bytes are joined into one table. Opens DOAX_VV.exe with
PROCESS_QUERY_INFORMATION | PROCESS_VM_READ only.

Writes out\\server_csv\\<address>_<rows>x<columns>.csv (the text as found, one copy per
distinct content) and out\\server_csv\\index.csv (file, address, rows, columns, first line).
"""
import argparse
import collections
import csv
import ctypes
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(__file__))
import live_names as L  # noqa: E402

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "out", "server_csv")
ROW = re.compile(rb'"[0-9]+"(?:,(?:"[^"\r\n\x00]*")?)+\r\n')


def tables(blob, gap):
    """[(offset, columns, [row bytes])] of one memory region"""
    out, cur, end = [], None, -1
    for m in ROW.finditer(blob):
        row = m.group()
        cols = len(re.findall(rb'(?:^|,)(?:"[^"]*")?', row[:-2]))
        if cur and cur[1] == cols and m.start() - end <= gap:
            cur[2].append(row)
        else:
            cur = (m.start(), cols, [row])
            out.append(cur)
        end = m.end()
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--min-rows", type=int, default=5)
    ap.add_argument("--gap", type=int, default=96)
    ap.add_argument("--max-region-mb", type=int, default=1024)
    args = ap.parse_args()

    pid = L.find_pid()
    if pid is None:
        sys.exit("DOAX_VV.exe is not running")
    handle = L.k32.OpenProcess(0x0410, False, pid)
    if not handle:
        sys.exit("OpenProcess failed, error %d (run elevated)" % ctypes.get_last_error())
    os.makedirs(OUT, exist_ok=True)
    seen, index, scanned = set(), [], 0
    try:
        for base, size in L.regions(handle, args.max_region_mb << 20):
            blob = L.read(handle, base, size)
            if not blob:
                continue
            scanned += len(blob)
            for offset, cols, rows in tables(blob, args.gap):
                if len(rows) < args.min_rows:
                    continue
                raw = b"".join(rows)
                digest = hashlib.md5(raw).digest()
                if digest in seen:
                    continue
                seen.add(digest)
                text = raw.decode("utf-8", "replace").replace("\r\n", "\n")
                name = "%012x_%dx%d.csv" % (base + offset, len(rows), cols)
                with open(os.path.join(OUT, name), "w", encoding="utf-8", newline="") as fh:
                    fh.write(text)
                index.append((name, "%x" % (base + offset), len(rows), cols, text.split("\n", 1)[0][:200]))
    finally:
        L.k32.CloseHandle(handle)
    with open(os.path.join(OUT, "index.csv"), "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(("file", "address", "rows", "columns", "first"))
        w.writerows(sorted(index, key=lambda r: -r[2]))
    print("scanned MB", scanned >> 20, "tables", len(index))


if __name__ == "__main__":
    main()
