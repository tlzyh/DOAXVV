# -*- coding: utf-8 -*-
"""After a game update: download what is missing from the CDN and bring out\\ up to date.

  python tools\\update_all.py [--char mis ...] [--from STEP] [--only STEP ...] [--workers 8] [--list] [--dry-run]

Runs the steps below in order and stops at the first one that fails; rerun with --from <that step>.
Every step only reads the game folder (paths.ini). Already exported glbs and vmots are kept, so
a normal update only exports the new files. --char limits the CDN download to these characters
(cdn_fetch.py --char); all later steps still cover the whole library. --dry-run prints the
commands and runs cdn_fetch.py --dry-run in place of the download, nothing else.
"""
import argparse
import os
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)


def steps(args):
    workers = ["--workers", str(args.workers)]
    chars = [x for c in args.char for x in ("--char", c)]
    return [
        ("archive_dir", ["archive_dir.py"], "archive directory -> out\\archive_dir.csv"),
        ("chr_data", ["chr_data.py"], "master tables -> out\\chr_data\\, tmc_pairs.csv"),
        ("cdn_fetch", ["cdn_fetch.py"] + chars, "download missing files -> cdn\\"),
        ("build_index", ["build_index.py"], "index of every file -> index.csv"),
        ("survey_motion", ["survey_motion.py"], "motion survey -> out\\motions.csv"),
        ("chr_data2", ["chr_data.py"], "master tables again, now with the new files' names"),
        ("strpack", ["strpack.py"], "text packs -> out\\strpack.csv"),
        ("export_gltf", ["export_gltf.py", "--all", "--retry-failed"] + workers,
         "new and failed models -> out\\models\\ (with .acscls, .cpf)"),
        ("cpf", ["cpf.py", "--all"], "node parameters (assist bones) of every model -> .cpf"),
        ("ywrkcls", ["ywrkcls.py", "--all", "--chartab"], "costume jiggle chains -> .ywrkcls / .ywrkprm"),
        ("export_motion", ["export_motion.py", "--all", "--skip-existing"] + workers, "new motions -> out\\motions\\"),
        ("organize_out", ["organize_out.py"], "catalog tables -> out\\catalog\\ (char_costumes.csv too)"),
        ("export_bodybase", ["export_bodybase.py"], "skin base textures -> bodybase.csv"),
        ("export_ywcl", ["export_ywcl.py"], "body colliders -> body_colliders.csv"),
        ("motion_clips", ["motion_clips.py"] + workers, "clip of each motion set -> motion_clips.csv"),
        ("pose_cards", ["pose_cards.py"], "pose cards -> pose_cards.csv"),
    ]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--char", action="append", default=[], help="only download for this character (repeatable)")
    ap.add_argument("--from", dest="start", help="start at this step")
    ap.add_argument("--only", action="append", default=[], help="run just this step (repeatable)")
    ap.add_argument("--workers", type=int, default=8)
    ap.add_argument("--list", action="store_true", help="list the steps")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    todo = steps(args)
    names = [name for name, _, _ in todo]
    for name in ([args.start] if args.start else []) + args.only:
        if name not in names:
            ap.error("unknown step %s; steps: %s" % (name, " ".join(names)))
    if args.list:
        for i, (name, _, what) in enumerate(todo, 1):
            print("%2d. %-16s %s" % (i, name, what))
        return 0
    if args.start:
        todo = todo[names.index(args.start):]
    if args.only:
        todo = [step for step in todo if step[0] in args.only]
    for name, command, what in todo:
        if args.dry_run and name == "cdn_fetch":
            command = command + ["--dry-run"]
        line = [sys.executable, os.path.join(TOOLS, command[0])] + command[1:]
        print("==== %s: %s\n     %s" % (name, what, " ".join(command)), flush=True)
        if args.dry_run and name != "cdn_fetch":
            continue
        began = time.time()
        code = subprocess.call(line, cwd=REPO)
        print("==== %s done in %.0f s, exit %d" % (name, time.time() - began, code), flush=True)
        if code:
            print("stopped; continue with: python tools\\update_all.py --from %s" % name)
            return code
    return 0


if __name__ == "__main__":
    sys.exit(main())
