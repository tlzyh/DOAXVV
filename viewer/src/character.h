// A character = costume (body + swimsuit, owns the skeleton) + hair + face (+ extras),
// posed by the banks of one official motion set (阶段总结.md 4.1, 10.4, 10.6).
#pragma once

#include "bust.h"
#include "catalog.h"
#include "gltf_model.h"
#include "motion.h"
#include "physics.h"

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

enum class PartRole { Costume, Hair, Face, Extra };

// OPT_AS_* bone whose world rotation the game blends from two other bones after the pose (cpf ASSIST_BONE_*)
struct AssistBone {
    int node = 0, base = 0, sub = 0;
    int type = 0;        // 0 / 1 / 2: twist about that axis, 3: whole rotation
    float percent = 0;   // 0 = base's rotation, 1 = sub's
    int trans_use = 0;   // != 0: translation = lerp(base, sub, trans_percent)
    float trans_percent = 0;
};

// One ColorLis palette. add is gMaterialAddColor per material index (材质号 + 3 in the table).
struct ColorSet {
    std::string name;
    std::map<int, DirectX::XMFLOAT4> add;
};

struct Part {
    PartRole role = PartRole::Extra;
    std::string glb;  // relative to the out folder
    std::shared_ptr<GltfModel> model;
    std::vector<XMFLOAT4X4> local, world;  // world without the body scale
    std::vector<DirectX::XMFLOAT3> scale;           // accumulated body scale per node, in the bone's own axes
    std::vector<char> hidden;              // per primitive
    std::vector<int> variants;             // meshes WGT_A, WGT_B, ...: alternative looks, one shown at a time
    int variant = 0;
    // ColorLis palettes (two or more). -1 keeps the untinted costume; 0.. pick a palette.
    std::vector<ColorSet> color_sets;
    int color_set = -1;
    // 满破滑落 (FUN_141f485d0). Primitives shown at break state 0, shown at state 1.
    bool has_swimsuit_slip = false;
    std::vector<int> swim_off, swim_on, swim_hide;
    // the character's own skin color, replacing slot 0 of the costume's body skin materials
    std::shared_ptr<Texture> body_base;
    std::vector<char> body_skin;  // per material
    std::vector<uint8_t> acscls;  // raw ACSCLS block of the TMC (<glb>.acscls), empty without
    std::vector<uint8_t> ywrkcls;  // raw YWRKCLS block (<glb>.ywrkcls)
    std::vector<uint8_t> ywrkprm;  // the costume's jiggle parameter tdpack (<glb>.ywrkprm)
    std::vector<uint8_t> cpf;      // raw cpf block (<glb>.cpf): per-node custom parameters
    std::vector<AssistBone> assist;  // from cpf, in the game's order
    // OPT_AS_{L,R}_ArmTwist_{A,B} (-1 = none) and their ASSIST_BONE_TWSIT_SCL: scaled across by the arm's twist
    int arm_twist[2][2] = {{-1, -1}, {-1, -1}};
    float twist_scale[2][2] = {};
};

void show_variant(Part& part, int index);
// texture to draw instead of slot 0 of that material, or null
const Texture* base_override(const Part& part, int material);

struct LoadedBank {
    std::string hash;
    std::shared_ptr<MotionFile> file;
    size_t bank = 0;
    BankKind kind = BankKind::Other;
    const std::map<uint32_t, int>* keys = nullptr;  // clip id -> clip index, null without clip_keys.csv
};

struct BoneSegment {
    float from[3], to[3];
};

// one visible primitive of the current pose
struct PrimitiveDraw {
    Part* part = nullptr;
    size_t primitive = 0;
    uint32_t joint_offset = 0;
    float depth = 0;  // view depth of the primitive centre
};

class Character {
public:
    // empty glb removes the part
    bool set_part(PartRole role, const std::string& glb, const std::filesystem::path& out_dir, Renderer& renderer,
                  std::string& error);
    Part* part(PartRole role);
    std::vector<Part>& parts() { return parts_; }
    const std::vector<Part>& parts() const { return parts_; }

    // hashes + kinds of one motion_sets.csv row; banks whose kind the viewer cannot place are skipped.
    // Kind "pose" takes only the first bank of the file (the generic pose bank: its other body banks
    // would fall back to their own clips)
    bool set_motion(const std::vector<std::pair<std::string, std::string>>& banks,
                    const std::map<std::string, std::string>& motion_files,
                    const std::map<std::string, ClipKeys>& clip_keys, const std::filesystem::path& out_dir,
                    std::string& error);
    void clear_motion() { banks_.clear(); }
    const std::vector<LoadedBank>& banks() const { return banks_; }
    bool has_motion() const { return !banks_.empty(); }
    // Clips are chosen by clip id, as the game's motion scripts do: every bank maps the id to its own
    // clip index, falling back to id 0 and then to its first clip (face banks lack most body ids).
    std::vector<int> clip_ids() const;  // ids of the body bank (or the first bank)
    int clip_index(const LoadedBank& bank, int id) const;
    int clip_frames(int id) const;  // longest bank of that clip

    // body shape of the character (chr_data scale rows: body part number -> x, y, z); applies to the
    // costume skeleton only, the game attaches face and hair without it
    void set_body_scale(const std::map<int, std::array<float, 3>>& rows);
    const std::map<std::string, DirectX::XMFLOAT3>& body_scale() const { return body_scale_; }
    bool use_body_scale = true;

    // body skin color texture of the character (bodybase.csv) and its UV layout ("KAS" or "HON");
    // used on costumes of the same layout only. Empty png clears it.
    void set_body_base(const std::filesystem::path& png, const std::string& layout, Renderer& renderer);

    // face_id >= 0: expression clip id for the face banks (the script's df), played at face_frame
    // (frames since that expression started); faces lacking it follow clip_id at frame
    void pose(int clip_id, float frame, bool animate, int face_id = -1, float face_frame = 0);
    // ChrEyeMoveParameters (bodybase.csv "eye"). The first 16 floats are the look limit.
    // Floats 18 and 19 (+0x48, +0x4c) are the eyelid follow scale and the close angle.
    void set_eye_limits(std::vector<float> limits);
    // Viewer switch. Off leaves the eyelids on the expression. On restarts at the end of a blink,
    // so the first step only schedules the wait.
    void set_blink(bool on);
    // FUN_142617a00, once per game frame (1 / fps). The close is applied at the end of look_at.
    void tick_blink(float dt, float fps);
    // the four shorts FUN_142423500 keeps at +0xe32 / +0xe30 / +0xe2e / +0xe2c; a new character starts at 0
    void reset_look() { look_yaw_ = look_pitch_ = look_share_z_ = look_share_x_ = 0; }
    // SkinFlushParameters color A. The red-face capture is this color at t = 0 (character +0xd8).
    void set_blush_color(const std::vector<float>& rgba);
    // FUN_142619c60. on is pattern 2 (weight 1, 5 frames); off is pattern 3 (weight 0, 5 frames).
    void blush(bool on);
    // FUN_142619ad0, once per game frame (1 / fps).
    void tick_blush(float dt, float fps);
    void reset_blush();
    DirectX::XMFLOAT4 blush_color() const { return blush_current_; }
    // Head, neck and eyes toward a world point. aim is the photo mode (camera slot, face +0x431):
    // off steps the four stored angles back to 0 and leaves the eyes on the pose.
    void look_at(float x, float y, float z, bool aim);
    // Break display state +0x368: 0 shows COS_BREAK_DISP_TYPE 0, 1 shows type 1. No type-1 node ignores it.
    void set_swimsuit_slip(bool on);
    bool swimsuit_slip() const { return swimsuit_slip_; }
    bool has_swimsuit_slip() const;
    // static hand shapes: clip ids of the hand shape file hand_shape_hash (banks OPT_Hand_Left_Root /
    // _Right_Root), whose banks are used only then; -1 = the other hand banks follow clip_id
    int hand_shapes[2] = {-1, -1};
    std::string hand_shape_hash;
    bool hand_bind = false;  // skip all hand banks: fingers stay in the bind pose
    // appends the joint matrices of the current pose and lists the visible primitives
    void collect(const DirectX::XMMATRIX& view, std::vector<XMFLOAT4X4>& joints, std::vector<PrimitiveDraw>& draws);
    // fills joint matrices and draw items for the current pose; wet > 0 mixes wet cloth towards its wet look
    void gather(Renderer& renderer, const DirectX::XMMATRIX& view, std::vector<XMFLOAT4X4>& joints,
                std::vector<DrawItem>& items, int debug_slot, const ModelMaterial* highlight, float wet = 0);
    std::vector<BoneSegment> skeleton() const;

    // hair and cloth physics and / or the body jiggle on the current pose: steps game frames (0 keeps the last
    // result), then the bones below the simulated ones follow them
    void simulate(int steps, bool hair, bool bust);
    Physics& physics() { return physics_; }
    void reset_physics() { physics_.reset(); }
    Bust& bust() { return bust_; }
    void reset_bust() { bust_.reset(); }
    // char_id of the jiggle table rows (chr_data id) and the character's body colliders
    void set_bust_character(int char_id, const std::vector<BodyCollider>& colliders);

private:
    void apply_bank(Part& part, const LoadedBank& bank, size_t clip, float frame,
                    const std::vector<XMFLOAT4X4>& rest_world);
    void forward(Part& part, const std::vector<int>& root_override, const Part* source, bool body_scale);
    void step_blink();
    float blink_unit();
    // FUN_142616e40 on OPT_Face_r_eyelid / OPT_Face_l_eyelid. aim uses the eye-local pitches
    // from before the eyes themselves were turned.
    void close_eyelids(bool aim, float right_pitch, float left_pitch);
    void forward_attached();
    static void assist_bones(Part& part);
    void apply_body_base(Part& part) const;

    std::vector<Part> parts_;
    std::shared_ptr<Texture> body_base_;
    std::string body_layout_;
    std::map<std::string, DirectX::XMFLOAT3> body_scale_;  // by bone name
    std::vector<LoadedBank> banks_;
    std::map<std::filesystem::path, std::weak_ptr<GltfModel>> model_cache_;
    std::map<std::string, std::weak_ptr<MotionFile>> motion_cache_;
    Physics physics_;
    Bust bust_;
    int bust_char_ = 0;
    bool physics_stale_ = true;  // parts changed since the last build
    std::vector<float> eye_limits_;
    // FUN_142617a00. Phase +0x47c starts at 11, which is already the end of one blink (close 4,
    // hold 3, open 4), so the first step schedules the wait. Wait +0x480, active +0x476.
    float blink_clock_ = 0, blink_phase_ = 11.f, blink_wait_ = 0;
    bool blink_on_ = false;
    bool blink_active_ = true;
    unsigned blink_rng_ = 0x6d2b79f5u;
    // FUN_142423500's smoothed angles, in the 32768 = π units. Yaw, pitch, then the extra Z and X.
    short look_yaw_ = 0, look_pitch_ = 0, look_share_z_ = 0, look_share_x_ = 0;
    // FUN_142619c60 state: current +0x10, target +0x20, step +0x30, weight +0x40, counter +0x4c.
    DirectX::XMFLOAT4 blush_base_{}, blush_current_{}, blush_target_{}, blush_step_{};
    float blush_weight_ = 0, blush_target_weight_ = 0, blush_weight_step_ = 0, blush_time_ = 0;
    int blush_counter_ = 0, blush_duration_ = 0;
    bool blush_fading_ = false;
    bool swimsuit_slip_ = false;
};
