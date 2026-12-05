// Hair and cloth physics: the game's solvers for type 3 (hair, FUN_14006dab0 / FUN_14006a510), type 0
// (cloth, FUN_140077c40 / FUN_140073490) and type 1 (ribbon, FUN_140083630 / FUN_14007f670, the same
// template) chains of ACSCLS (阶段总结.md 15) and the collider functions,
// ported with the same field offsets and the same order of operations. One step is one game frame (dt = 1).
#pragma once

#include <DirectXMath.h>

#include <cstdint>
#include <vector>

struct Part;

class Physics {
public:
    // chains and colliders of every part's ACSCLS; parts must not change until the next build
    void build(const std::vector<Part>& parts);
    void clear();
    bool empty() const { return chains_.empty(); }
    // the next step starts again from the animated pose
    void reset();
    // frames on the parts' current pose (all read before the first): writes the world matrices of the
    // simulated bones
    void step(std::vector<Part>& parts, int steps);
    // writes the last step's bones again (frames without a step)
    void apply(std::vector<Part>& parts) const;
    // per part, per node: set by the simulation
    const std::vector<std::vector<char>>& driven() const { return driven_; }

    size_t chain_count() const { return chains_.size(); }
    size_t collider_count() const { return colliders_.size(); }

    DirectX::XMFLOAT3 gravity = {0, -0.01f, 0};  // constructor 1400698e0
    DirectX::XMFLOAT3 wind = {0, 0, 0};          // param +0x10, set every frame by the game
    int extra_passes = 1;                        // param +0x27c
    DirectX::XMFLOAT4 stretch_speed = {0, 0, 0, 0};  // param +0x30: cloth length limit only from this speed
    float write_weight = 1;  // param +0x224: cloth output blended from the animated pose (0) to the simulation (1)
    // params +0x280 / +0x283 (script switches 14005f2c0 / 14005f4e0): cloth and ribbon particles carried
    // rigidly with the chain root, no dynamics
    bool hold = false;

private:
    struct Record {
        DirectX::XMFLOAT4X4 bind;  // relative to the parent record's frame
        DirectX::XMFLOAT4 damping, restitution, tangent, push;
        float shape = 0, turn = 0;  // +0x80 position, +0x84 (cloth) rotation pull back to the bind shape
        uint32_t bone = 0;
        uint16_t particle = 0, parent = 0;
    };
    struct Edge {
        DirectX::XMFLOAT4 rest;
        DirectX::XMFLOAT4 share_a, share_b, compress, stretch;  // cloth springs
        uint16_t record_a = 0, record_b = 0, particle_a = 0, particle_b = 0;
    };
    struct Particle {
        DirectX::XMFLOAT4X4 anim;
        DirectX::XMFLOAT4 pos, up, vel, acc, extra;
    };
    // cloth sub-block 5 / ribbon sub-block 4: reset pose skinned from body bones, one per record
    struct SkinRecord {
        DirectX::XMFLOAT4X4 local;
        float weight[4] = {};
        uint8_t bone[4] = {};
        uint32_t count = 0;
    };
    struct Chain {
        int part = 0;
        uint32_t type = 3;  // ACSCLS chain type: 3 hair, 0 cloth, 1 ribbon (cloth's solver without triangles)
        std::vector<uint16_t> triangles;  // cloth: particle triples whose normals give the up vectors
        DirectX::XMFLOAT4 pivot, rotation_follow, gravity, translation_follow, wind;
        uint32_t root = 0;
        uint16_t substeps = 1, fixed = 0;
        std::vector<Record> records;
        std::vector<Edge> edges;
        std::vector<uint16_t> point_nodes, collision_edges, distance_edges;
        std::vector<uint32_t> exclude, include;
        bool has_exclude = false, has_include = false;
        std::vector<Particle> particles;
        std::vector<uint32_t> skin_bones;
        std::vector<DirectX::XMFLOAT4X4> skin_inverse, skin_world;
        std::vector<SkinRecord> skin;
        DirectX::XMFLOAT4X4 root_now, prev_root;
        bool reset = true;
        std::vector<DirectX::XMFLOAT4X4> output;  // per record, valid after a step
        bool has_output = false;
    };
    struct Slot {
        DirectX::XMFLOAT4X4 world, inverse, motion;  // +0x10, +0x50, +0x90 of each 0xc0 slot
    };
    struct Collider {
        int part = 0;
        uint32_t node = 0, id = 0;
        int type = 0;  // 1 ellipsoid, 2 cylinder, 3 box
        bool flag_d4 = false, flag_d5 = false, flag_d7 = false;
        DirectX::XMFLOAT4X4 shape;
        Slot slots[10];
        DirectX::XMFLOAT4 rotation, scale, position;
        bool ready = false;
    };

    void update_collider(Collider& c, const std::vector<Part>& parts);
    void step_chain(Chain& c);
    void step_cloth(Chain& c);
    // the substeps and the shape pass; after a reset as 140075920 / 140081780: no root motion on the free
    // particles, wind without the angle weight, colliders at their last substep
    void simulate_cloth(Chain& c, bool after_reset);
    std::vector<const Collider*> nearest_colliders(const Chain& c, size_t limit) const;
    bool point_test(const Collider& c, Particle& p, const Record& r, uint32_t slot) const;
    bool segment_test(const Collider& c, Particle& a, Particle& b, const Record& ra, const Record& rb,
                      uint32_t slot) const;

    std::vector<Chain> chains_;
    std::vector<Collider> colliders_;
    std::vector<std::vector<char>> driven_;
};
