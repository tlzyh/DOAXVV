# -*- coding: utf-8 -*-
"""Pose cards (item master category 0xf045f) and the clip of the generic pose bank each one plays.

  python tools\\pose_cards.py

The game data has no pose card -> motion link: the item rows hold only the name and icon keys,
the resident server tables are reward and shop lists, and the motion files are preloaded
(阶段总结.md 10.7). Every card captured so far plays a clip of the generic pose bank POSE_BANK
(bank 0, MOT00_Hips, 1609 clips), which no mot row lists; KNOWN holds those captures, matched with
tools\\rdc_pose.py on Misaki (renderdoc\\dmm_misaki_<name>.rdc). Add a card there after each new
capture.

The fingers are static hand shapes of HAND_BANK (banks OPT_Hand_Left_Root and OPT_Hand_Right_Root,
63 single-frame clips each, clip id = index), one per hand; which shape a card uses is not in the
local data either.

Writes out\\catalog\\pose_cards.csv: item, name, clip (clip id of POSE_BANK, empty = unknown),
face (expression clip id, empty = not matched), hand_left, hand_right (clip ids of HAND_BANK),
bank, hand_bank, source.
"""
import csv
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import layout  # noqa: E402

POSE_BANK = "b9c3f32b7fbfbbac562cec746c0638b3202ca4c6f4206ea049ba2f3b1f0d8997"
HAND_BANK = "310ad711edb5fb1aa59d6979ff6552702e62917824b8b9f0acf87feb93acec76"
# item: (clip id, face clip id or None, left hand, right hand, capture); body clips match to 1.7-5.9
# degrees, the hand shapes to 0.00
KNOWN = {
    50045: (1632, 7031, 17, 17, "dmm_misaki_わんわん"),
    50051: (1638, 7031, 0, 17, "dmm_misaki_横寝"),
    50055: (1690, 7034, 11, 18, "dmm_misaki_人魚座り"),
    50066: (1607, None, 0, 0, "dmm_misaki_立ち　パタパタ"),
}


def main():
    from live_pose import candidates

    poses, _ = candidates()
    path = os.path.join(layout.CATALOG, "pose_cards.csv")
    with open(path, "w", newline="", encoding="utf-8-sig") as fh:
        w = csv.writer(fh)
        w.writerow(("item", "name", "clip", "face", "hand_left", "hand_right", "bank", "hand_bank", "source"))
        for item in sorted(poses):
            if item in KNOWN:
                clip, face, left, right, source = KNOWN[item]
                w.writerow((item, poses[item], clip, "" if face is None else face, left, right, POSE_BANK,
                            HAND_BANK, "capture " + source))
            else:
                w.writerow((item, poses[item], "", "", "", "", "", "", ""))
    print("cards", len(poses), "with clip", sum(item in poses for item in KNOWN), "->", path)


if __name__ == "__main__":
    main()
