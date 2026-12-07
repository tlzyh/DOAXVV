// Reads the relation tables under out\catalog\ (see 阶段总结.md 4.2).
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

struct CsvTable {
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
    int column(const std::string& name) const;
};

bool read_csv(const std::filesystem::path& path, CsvTable& table, std::string& error);

// one of the character's YWCL body colliders on the motion skeleton (body_colliders.csv, tools\export_ywcl.py)
struct BodyCollider {
    enum Shape { Box, Sphere, Capsule };  // the collision world's type numbers
    std::string bone;
    Shape shape = Sphere;
    uint32_t bits = 0;  // file ignore bits
    std::array<float, 3> pos{}, size{}, axis{};  // size: radius / half length and radius / half extents
    std::array<float, 4> quat{0, 0, 0, 1};
};

struct CharacterEntry {
    int row = 0;
    int char_id = 0;  // the game's character number (chr_characters.csv char_id)
    std::string code;
    std::string face_glb;
    std::string effect_glb;
    // own body skin color texture (bodybase.csv) and its UV layout: "KAS" (KAS_/MAR_ costumes) or "HON"
    std::string body_base;
    std::string body_layout;
    std::vector<float> skin, skin_sss;  // ChrMisc Skin (5) and SkinSss (2), from bodybase.csv
    std::vector<float> eye;             // ChrEyeMoveParameters, the eye look limit (FUN_142616990)
    std::vector<float> flush;           // SkinFlushParameters color A (FUN_141f53030 at t = 0)
    std::vector<BodyCollider> colliders;
};

struct CostumeEntry {
    std::string kind;  // "cos" or "hair"
    int number = 0;
    std::string tmc_name;
    std::string glb;  // relative to out\, empty if not exported
};

struct MotionBankRef {
    std::string hash;
    std::string kind;  // body, face, hand, breast, ? (from motion_sets.csv)
};

struct MotionSet {
    int row = 0;
    std::string id;
    std::vector<MotionBankRef> banks;
    // from motion_clips.csv (tools\motion_clips.py): clip id the game plays, the one after it (-1 = none)
    int clip = -1, next = -1;
    bool loop = false;          // the script loops the clip (d4)
    bool clip_missing = false;  // the body bank has no clip of that id
    std::vector<std::pair<int, int>> faces;  // (frame, face clip id) expression changes (df)
    std::string program;        // the motion script, hex words
};

// a pose card whose clip of the generic pose bank is known (pose_cards.csv, tools\pose_cards.py)
struct PoseCard {
    int item = 0;
    std::string name;
    int clip = 0;
    int face = -1;  // expression clip id, -1 = not matched
    int hands[2] = {0, 0};  // left, right hand shape (clip id of the hand shape file)
    std::string source;
};

// clip id -> clip index, one map per bank of a char_dat file (clip_keys.csv)
using ClipKeys = std::vector<std::map<uint32_t, int>>;

class Catalog {
public:
    bool load(const std::filesystem::path& out_dir, std::string& error);

    std::filesystem::path out_dir;
    std::vector<CharacterEntry> characters;
    std::map<int, std::vector<CostumeEntry>> costumes;  // by character row
    std::map<int, std::vector<MotionSet>> motion_sets;  // by character row
    std::map<std::string, std::string> motion_files;    // char_dat hash -> path relative to the out folder
    std::map<std::string, ClipKeys> clip_keys;          // char_dat hash -> per bank clip lookup
    // generic pose bank and hand shapes (in no mot row) and the cards known to play one of its clips
    std::string pose_bank, hand_bank;
    std::vector<PoseCard> pose_cards;
    int pose_card_count = 0;  // all cards of pose_cards.csv, with or without a clip
    // chr_data scale rows (out\chr_data\scale.csv): char_id -> body part number -> x, y, z scale
    std::map<int, std::map<int, std::array<float, 3>>> body_scales;

    std::filesystem::path resolve(const std::string& relative) const { return out_dir / relative; }
};
