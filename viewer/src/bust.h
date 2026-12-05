// Breast / hip / leg jiggle: BustControl::Object of the game (阶段总结.md 15.3) on the six YWRKCLS chains of the
// costume, ported from its update FUN_1425fa190 in the same order: swing springs (face0), the ywrk bones' base
// pose from the body (fc5c0), swing to bone rotation (fcad0), radial spring with contacts (fdfc0), length
// constraint (02160) and frames from the chain's triangles (016d0). After all chains the collision world runs:
// the chains' spheres against the character's body colliders (YWCL) and the breasts' volume spheres; its results
// feed the next frame like in the game. Game mode 4 (DAT_143a02208, the value on the home screen). One step is one
// game frame.
#pragma once

#include "catalog.h"

#include <DirectXMath.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct Part;

class Bust {
public:
    // DAT_143a024f0 of the exe (tools\ywrkcls.py --chartab), per character 33 rows of 136 floats
    bool load_table(const std::filesystem::path& path);
    // the character's body colliders, placed on the bones of that name at the next build
    void set_body(const std::vector<BodyCollider>& colliders) { body_src_ = colliders; }
    // chains of the parts' YWRKCLS with the costume's tdpack parameters; char_id picks the table rows
    void build(const std::vector<Part>& parts, int char_id);
    void clear();
    bool empty() const { return chains_.empty(); }
    // slot 2 (FUN_1425fa2b0): the next step starts from the current pose and settles 29 frames
    void reset();
    void step(std::vector<Part>& parts, int steps);
    void apply(std::vector<Part>& parts) const;
    const std::vector<std::vector<char>>& driven() const { return driven_; }
    size_t chain_count() const { return chains_.size(); }
    size_t body_count() const { return body_.size(); }
    // one line per chain: kind, bones, parameter block, swing and spring state (+0xac..+0xc8), radial range and
    // contacts
    std::string describe() const;

    // a collider of the collision world (TFW, 阶段总结.md 15.3); mask: groups it ignores
    struct Shape {
        BodyCollider::Shape type = BodyCollider::Sphere;
        DirectX::XMFLOAT3 center{}, axis[3]{};  // capsule: axis[0]; box: the three axis rows
        DirectX::XMFLOAT3 size{};               // radius / half length and radius / half extents
        uint64_t mask = 0;
    };

private:
    struct Bone {
        uint32_t node = 0;
        uint16_t parent = 0;     // record index
        int id = 0;              // number at the end of the bone name (+0x31c)
        float weight = 0;        // +0x5c
        float rest = 0;          // |record +0x30|
        float radial = 0, radial_vel = 0;  // +0x310, +0x314: inward shift along the centre-to-bone direction
        float give = 1;          // +0x318: 1 - contact depth / outward limit, scales the second spring in fcad0
        // contact record (+0x2b0): ray from the centre to the bone's target, its depth from the last collision
        // step, and the bone's small sphere
        DirectX::XMFLOAT3 ray_from{}, ray_to{}, sphere{};
        float depth = 0;         // +0x300
        DirectX::XMFLOAT4X4 local{};  // sub-block 4: blend of the reference nodes
        float blend[8] = {};
        uint8_t ref[8] = {};
        uint32_t refs = 0;
    };
    // edge of the chain's triangles (list +0xcd0, not on the hips): the same contact record at its midpoint
    struct Edge {
        uint16_t a = 0, b = 0;
        DirectX::XMFLOAT3 ray_from{}, ray_to{}, sphere{};
        float depth = 0;
    };
    struct Chain {
        int part = 0;
        uint32_t kind = 0, attach = 0;
        bool side = false;                       // +0xce8
        int level_main = 5, level_bone = 5, level_spring = 5;  // +0xcf4, +0xcf8, +0xcfc
        bool has_params = false;
        float main[60] = {}, spring[22] = {}, bone[111] = {};
        std::vector<Bone> bones;
        std::vector<Edge> edges;
        uint16_t first = 0;                      // chain block +0x54: bones before it keep the base pose
        std::vector<uint16_t> triangles;
        std::vector<uint32_t> ref_nodes;
        std::vector<DirectX::XMFLOAT4X4> ref_bind;
        // state (+0xa4..+0xc8) and the frames face0 keeps
        float swing[2] = {}, swing_vel[2] = {}, spring_pos[2] = {}, spring_vel[2] = {};
        DirectX::XMFLOAT4X4 probe{}, probe_prev{}, inverse{};
        DirectX::XMFLOAT4 anchor_pos{};          // +0x100
        // contacts: the centre spheres (+0x268..+0x278) and the breasts' volume sphere (+0x260), placed by fdfc0
        bool placed = false;
        DirectX::XMFLOAT3 hub{}, volume{};
        DirectX::XMFLOAT3 push{};                // +0x30: summed by the collision step
        DirectX::XMFLOAT3 force{};               // +0x250: push * bone block [12], for face0
        bool touch = false;                      // +0x50: the slightly larger centre sphere touches
        float damping = 0;                       // +0xcec: from the contact depths, added to face0's damping
        float squeeze = 0;                       // +0xcf0: sum of some breast bones' radial shift
        std::vector<DirectX::XMFLOAT4X4> output;
        bool has_output = false;
    };
    struct Body {
        int part = -1;
        uint32_t node = 0;
        BodyCollider src;
        uint64_t mask = 0;
    };

    static void swing_step(Chain& c, const std::vector<DirectX::XMFLOAT4X4>& world, float dt);
    static void pose_chain(Chain& c, std::vector<DirectX::XMFLOAT4X4>& world);
    // the collision world's step after all chains (the handlers 142629b80, 14262a4f0, 14262a7e0)
    void collide(const std::vector<Part>& parts);

    std::vector<float> table_;
    int char_id_ = 0;
    std::vector<Chain> chains_;
    std::vector<BodyCollider> body_src_;
    std::vector<Body> body_;
    std::vector<std::vector<char>> driven_;
    bool settle_ = true;
};
