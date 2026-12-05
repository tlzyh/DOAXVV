#include "bust.h"

#include "character.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace DirectX;

namespace {

XMMATRIX load(const XMFLOAT4X4& m) { return XMLoadFloat4x4(&m); }

XMFLOAT4X4 store(FXMMATRIX m) {
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, m);
    return out;
}

XMVECTOR row(const XMFLOAT4X4& m, int r) { return XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&m.m[r][0])); }

void set_row(XMFLOAT4X4& m, int r, FXMVECTOR v) { XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&m.m[r][0]), v); }

float len3(FXMVECTOR v) { return XMVectorGetX(XMVector3Length(v)); }

// xyz scaled to unit length unless the squared length is at most 1e-36 (cef20); w passes through
XMVECTOR normalize3(FXMVECTOR v) {
    float l = XMVectorGetX(XMVector3Dot(v, v));
    if (!(l > 1e-36f))
        return v;
    return XMVectorSelect(v, XMVectorScale(v, 1.0f / std::sqrt(l)), XMVectorSelectControl(1, 1, 1, 0));
}

// 142604170: shortened to the length limit when longer (all four components scaled)
XMVECTOR clamp_length(FXMVECTOR v, float limit) {
    if (!(limit < len3(v)))
        return v;
    return XMVectorScale(normalize3(v), limit);
}

struct Bytes {
    const std::vector<uint8_t>& d;
    template <class T> T get(size_t o) const {
        T v{};
        if (o + sizeof(T) <= d.size())
            std::memcpy(&v, d.data() + o, sizeof(T));
        return v;
    }
    uint32_t u32(size_t o) const { return get<uint32_t>(o); }
    uint16_t u16(size_t o) const { return get<uint16_t>(o); }
    float f32(size_t o) const { return get<float>(o); }
    XMFLOAT4X4 mat(size_t o) const {
        XMFLOAT4X4 m;
        for (int i = 0; i < 16; ++i)
            (&m._11)[i] = f32(o + 4 * size_t(i));
        return m;
    }
};

// TMC block header: +0x14 entry count, +0x20 offset of the entry offset table (or of a list block's data)
size_t entry(const Bytes& b, size_t block, uint32_t i) {
    if (i >= b.u32(block + 0x14))
        return 0;
    uint32_t table = b.u32(block + 0x20);
    uint32_t off = table ? b.u32(block + table + 4 * size_t(i)) : 0;
    return off ? block + off : 0;
}

size_t data(const Bytes& b, size_t block) {
    uint32_t o = b.u32(block + 0x20);
    return o ? block + o : 0;
}

// PTR_s_OPT_ywrk_Left00_143a023b0: name of a chain's first bone -> kind (+0x54) and side flag (+0xce8)
struct ChainName {
    const char* name;
    uint32_t kind;
    bool side;
};
constexpr ChainName CHAIN_NAMES[] = {
    {"OPT_ywrk_Left00", 1, false},     {"OPT_ywrk_Right00", 0, true},     {"OPT_ywrk_hip_Left00", 3, false},
    {"OPT_ywrk_hip_Right00", 2, true}, {"OPT_ywrk_leg_Left00", 5, false}, {"OPT_ywrk_leg_Right00", 4, true},
};

constexpr int TABLE_ROW = 136;  // floats per 0x220-byte row of DAT_143a024f0
constexpr int TABLE_CHAR = 33 * TABLE_ROW;
constexpr float DEG = 0.017453292f;  // 1434ced48

// game mode 4 values of the globals the solver reads (live, 阶段总结.md 15.3)
constexpr float K_ACCEL_SCALE = 1.0f;      // DAT_143a02210[obj +0x20 = 0] (clamped to 1 in mode 4) * 143a01790
constexpr float K_RESTORE = 1.0f;          // 143a01794
constexpr float K_DAMP = 1.0f;             // 143a01798
constexpr float K_REST_OFFSET = 0.0f;      // 143a017a0
constexpr float K_ACCEL_VEL = 0.03f;       // 143a016bc
constexpr float K_BREAST_X_FROM_Z = 0.5f;  // aa019c
constexpr float K_OTHER_X_FROM_Z = 0.1f;   // aa01a4
constexpr float K_BREAST_Y_FROM_Z = 0.75f; // aa0198
constexpr float K_OTHER_Y_FROM_Z = 0.1f;   // aa01a0
constexpr float K_ANGLE = 0.7f;            // 143a0170c
constexpr float K_SPRING_SHIFT = 0.03f;    // 143a01708
// fdfc0, radial spring
constexpr float K_CENTER_LIFT = -0.03f;    // aa01a8
constexpr float K_SAG_HIP = 0.01f;         // 14326f1a4
constexpr float K_SAG_MIN_ROOT = -0.25f;   // 1432c8598
constexpr float K_SAG_MIN = -0.5f;         // 1434cee38
constexpr float K_BULGE_Y = 0.01f;         // 143a01700
constexpr float K_BULGE_X = 0.01f;         // 143a01704
constexpr float K_VOLUME_UP = 0.5f;        // aa01c8
// contacts
constexpr float K_SPHERE = 0.01f;          // DAT_1432da4c0: radius and outward shift of the bone and edge spheres
constexpr float K_BONE_DEPTH = 0.00119f;   // 1432e2c70
constexpr float K_EDGE_DEPTH = 1.19e-5f;   // 1434ced00
constexpr float K_EDGE_SHARE = 0.6f;       // aa01ac
constexpr float K_DAMP_DEPTH = 10.0f;      // aa01c0
constexpr float K_DAMP_MAX = 0.8f;         // aa01bc
constexpr float K_FORCE_ROOT = 25.0f;      // 1433b9264
constexpr float K_TOUCH = 0.0025f;         // aa01b8: the touch sphere is this much larger
constexpr float K_VOLUME = 0.9f;           // 1434ced80: the breast volume sphere's share of the centre radius
constexpr float K_VOLUME_SIDE = 0.05f;     // aa01b4
constexpr float K_VOLUME_BACK = -0.02f;    // 1433d7500
constexpr float K_CONTACT_KEEP = 0.75f;    // 1432c8590
constexpr float K_RUB = 0.003f;            // 143aa0174

// the collision world's shapes; core: the centre point or the capsule's axis segment
using Shape = Bust::Shape;

XMVECTOR vec(const XMFLOAT3& v) { return XMLoadFloat3(&v); }

float dot3(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

XMVECTOR core_closest(const Shape& s, FXMVECTOR p) {
    XMVECTOR c = vec(s.center);
    if (s.type == BodyCollider::Sphere)
        return c;
    if (s.type == BodyCollider::Capsule) {
        XMVECTOR ax = vec(s.axis[0]);
        return XMVectorAdd(c, XMVectorScale(ax, std::clamp(dot3(XMVectorSubtract(p, c), ax), -s.size.x, s.size.x)));
    }
    XMVECTOR d = XMVectorSubtract(p, c), out = c;
    const float* e = &s.size.x;
    for (int i = 0; i < 3; ++i) {
        XMVECTOR ax = vec(s.axis[i]);
        out = XMVectorAdd(out, XMVectorScale(ax, std::clamp(dot3(d, ax), -e[i], e[i])));
    }
    return out;
}

float radius(const Shape& s) { return s.type == BodyCollider::Capsule ? s.size.y : s.size.x; }

// closest point of the solid to p, p itself when inside
XMVECTOR surface_closest(const Shape& s, FXMVECTOR p) {
    XMVECTOR a = core_closest(s, p);
    if (s.type == BodyCollider::Box)
        return a;
    XMVECTOR d = XMVectorSubtract(p, a);
    float l = len3(d);
    return l <= radius(s) ? p : XMVectorAdd(a, XMVectorScale(d, radius(s) / l));
}

float distance(const Shape& s, FXMVECTOR p) { return len3(XMVectorSubtract(surface_closest(s, p), p)); }

bool inside(const Shape& s, FXMVECTOR p) { return distance(s, p) < 1e-9f; }

// first t >= 0 of a + t d (unit d) in the sphere, negative when it misses
float ray_sphere(FXMVECTOR c, float r, FXMVECTOR a, FXMVECTOR d) {
    XMVECTOR m = XMVectorSubtract(a, c);
    float b = dot3(m, d), cc = dot3(m, m) - r * r;
    if (cc <= 0)
        return 0;
    float disc = b * b - cc;
    if (b > 0 || disc < 0)
        return -1;
    return -b - std::sqrt(disc);
}

float ray(const Shape& s, FXMVECTOR a, FXMVECTOR d) {
    XMVECTOR c = vec(s.center);
    if (s.type == BodyCollider::Sphere)
        return ray_sphere(c, s.size.x, a, d);
    if (s.type == BodyCollider::Box) {
        float lo = 0, hi = 1e30f;
        const float* e = &s.size.x;
        for (int i = 0; i < 3; ++i) {
            XMVECTOR ax = vec(s.axis[i]);
            float l = dot3(XMVectorSubtract(a, c), ax), v = dot3(d, ax);
            if (std::fabs(v) < 1e-12f) {
                if (std::fabs(l) > e[i])
                    return -1;
                continue;
            }
            float t1 = (-e[i] - l) / v, t2 = (e[i] - l) / v;
            lo = std::max(lo, std::min(t1, t2));
            hi = std::min(hi, std::max(t1, t2));
        }
        return lo <= hi ? lo : -1;
    }
    XMVECTOR ax = vec(s.axis[0]);
    float r = s.size.y, h = s.size.x, best = -1;
    for (float end : {h, -h}) {
        float t = ray_sphere(XMVectorAdd(c, XMVectorScale(ax, end)), r, a, d);
        if (t >= 0 && (best < 0 || t < best))
            best = t;
    }
    XMVECTOR m = XMVectorSubtract(a, c);
    XMVECTOR mp = XMVectorSubtract(m, XMVectorScale(ax, dot3(m, ax)));
    XMVECTOR dp = XMVectorSubtract(d, XMVectorScale(ax, dot3(d, ax)));
    float qa = dot3(dp, dp), qb = dot3(mp, dp), qc = dot3(mp, mp) - r * r, disc = qb * qb - qa * qc;
    if (qa >= 1e-12f && disc >= 0) {
        float t = (-qb - std::sqrt(disc)) / qa;
        if (t >= 0 && std::fabs(dot3(XMVectorAdd(m, XMVectorScale(d, t)), ax)) <= h && (best < 0 || t < best))
            best = t;
    }
    return best;
}

// stand-in for FUN_14010ab20 on the chain's normal sphere: unit vector from its centre towards the shape
XMVECTOR contact_normal(const Shape& s, FXMVECTOR hub) {
    XMVECTOR v = XMVectorSubtract(surface_closest(s, hub), hub);
    if (len3(v) < 1e-9f)
        v = XMVectorSubtract(s.type == BodyCollider::Box ? vec(s.center) : core_closest(s, hub), hub);
    float l = len3(v);
    return l > 1e-12f ? XMVectorScale(v, 1.0f / l) : XMVectorZero();
}

// 142629b80 -> ce0: how far the ray from the centre to the bone's target runs inside the shape, towards the
// shape's side
float ray_depth(const Shape& s, FXMVECTOR a, FXMVECTOR b, FXMVECTOR hub) {
    XMVECTOR d = XMVectorSubtract(b, a);
    float ld = len3(d);
    if (ld < 1e-12f)
        return 0;
    d = XMVectorScale(d, 1.0f / ld);
    XMVECTOR hit = a;
    if (!inside(s, a)) {
        float t = ray(s, a, d);
        if (t < 0)
            return 0;
        hit = XMVectorAdd(a, XMVectorScale(d, t));
    }
    if (!(dot3(XMVectorSubtract(a, b), XMVectorSubtract(hit, b)) > 0))
        return 0;
    return len3(XMVectorSubtract(b, hit)) * std::max(0.0f, dot3(contact_normal(s, hub), d));
}

}  // namespace

bool Bust::load_table(const std::filesystem::path& path) {
    table_.clear();
    std::FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f)
        return false;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    table_.resize(size_t(std::max(0L, size)) / 4);
    bool ok = std::fread(table_.data(), 4, table_.size(), f) == table_.size();
    std::fclose(f);
    if (!ok)
        table_.clear();
    return ok;
}

void Bust::clear() {
    chains_.clear();
    body_.clear();
    driven_.clear();
}

void Bust::reset() {
    settle_ = true;
    for (auto& c : chains_)
        c.has_output = false;
}

void Bust::build(const std::vector<Part>& parts, int char_id) {
    clear();
    char_id_ = char_id;
    settle_ = true;
    driven_.resize(parts.size());
    // row (kind / 2) * 11 + level of the character, null without the table
    auto table_row = [&](uint32_t kind, int level) -> const float* {
        size_t at = size_t(char_id) * TABLE_CHAR + size_t((kind / 2) * 11 + uint32_t(level)) * TABLE_ROW;
        return char_id >= 0 && at + TABLE_ROW <= table_.size() ? table_.data() + at : nullptr;
    };
    for (int pi = 0; pi < int(parts.size()); ++pi) {
        const Part& part = parts[size_t(pi)];
        const auto& nodes = part.model->nodes;
        driven_[size_t(pi)].assign(nodes.size(), 0);
        if (part.ywrkcls.empty())
            continue;
        Bytes b{part.ywrkcls}, prm{part.ywrkprm};
        size_t e0 = entry(b, 0, 0);
        uint32_t chain_count = e0 ? b.u32(e0 + 0x14) : 0;
        // FUN_1425fac60: the tdpack's blocks are the parameter slots (+0x4d18)
        uint32_t slots = std::min(prm.u32(0x14), prm.u32(0x18));
        for (uint32_t ci = 0; ci < chain_count; ++ci) {
            size_t cb = entry(b, e0, ci), sub0 = cb ? entry(b, cb, 0) : 0, recs = sub0 ? data(b, sub0) : 0;
            if (!recs)
                continue;
            Chain c;
            c.part = pi;
            uint32_t count = b.u32(sub0 + 0x14);
            c.first = b.u16(cb + 0x54);
            bool ok = count > 0 && count <= 18;
            for (uint32_t k = 0; ok && k < count; ++k) {
                size_t o = recs + 0x50 * size_t(k);
                Bone bone;
                bone.rest = std::sqrt(b.f32(o + 0x30) * b.f32(o + 0x30) + b.f32(o + 0x34) * b.f32(o + 0x34) +
                                      b.f32(o + 0x38) * b.f32(o + 0x38));
                bone.node = b.u32(o + 0x40);
                bone.parent = b.u16(o + 0x46);
                ok = bone.node < nodes.size() && bone.parent < count;
                if (ok) {
                    const std::string& name = nodes[bone.node].name;
                    bone.id = name.size() >= 2 ? std::atoi(name.c_str() + name.size() - 2) : 0;
                    ok = bone.id >= 0 && bone.id < 18;
                }
                c.bones.push_back(bone);
            }
            if (!ok)
                continue;
            const auto& root = nodes[c.bones[0].node];
            const ChainName* match = nullptr;
            for (const auto& n : CHAIN_NAMES)
                if (root.name == n.name)
                    match = &n;
            if (!match || root.parent < 0)
                continue;
            c.kind = match->kind;
            c.side = match->side;
            c.attach = uint32_t(root.parent);
            // levels seen on the home screen (the setter is not found): breasts use row 6 for the bone block
            if (c.kind < 2)
                c.level_bone = 6;

            size_t sub1 = entry(b, cb, 1), tris = sub1 ? data(b, sub1) : 0;
            for (uint32_t t = 0; tris && t < b.u32(sub1 + 0x14); ++t)
                for (int k = 0; k < 3; ++k) {
                    uint16_t r = b.u16(tris + 6 * size_t(t) + 2 * size_t(k));
                    ok = ok && r < count;
                    c.triangles.push_back(r);
                }
            // the unique edges in triangle order (the hips have none)
            for (size_t t = 0; ok && c.kind != 2 && c.kind != 3 && t + 2 < c.triangles.size(); t += 3)
                for (int k = 0; k < 3; ++k) {
                    uint16_t a = c.triangles[t + size_t(k)], e = c.triangles[t + size_t(k + 1) % 3];
                    Edge edge;
                    edge.a = std::min(a, e);
                    edge.b = std::max(a, e);
                    if (std::none_of(c.edges.begin(), c.edges.end(),
                                     [&](const Edge& x) { return x.a == edge.a && x.b == edge.b; }))
                        c.edges.push_back(edge);
                }
            // sub-block 4: +0x30 a block of (node list, 0x40 matrices), +0x60 their count; per bone 0x70
            // bytes: matrix, weights f32[8] +0x40, reference indices u8[8] +0x60, count +0x68
            size_t sub4 = entry(b, cb, 4);
            if (sub4) {
                size_t nest = sub4 + 0x30, table = data(b, nest);
                uint32_t refs = b.u32(sub4 + 0x60);
                size_t list = table && b.u32(nest + 0x14) >= 1 ? b.u32(table) : 0;
                size_t mats = table && b.u32(nest + 0x14) >= 2 ? b.u32(table + 4) : 0;
                for (uint32_t r = 0; list && mats && r < refs; ++r) {
                    uint32_t node = b.u32(nest + list + 4 * size_t(r));
                    ok = ok && node < nodes.size();
                    c.ref_nodes.push_back(node);
                    c.ref_bind.push_back(b.mat(nest + mats + 0x40 * size_t(r)));
                }
                size_t at = data(b, sub4);
                for (uint32_t k = 0; at && k < count; ++k) {
                    size_t o = at + 0x70 * size_t(k);
                    Bone& bone = c.bones[k];
                    bone.local = b.mat(o);
                    bone.refs = std::min<uint32_t>(b.u32(o + 0x68), 8);
                    for (uint32_t j = 0; j < bone.refs; ++j) {
                        bone.blend[j] = b.f32(o + 0x40 + 4 * size_t(j));
                        bone.ref[j] = b.get<uint8_t>(o + 0x60 + j);
                        ok = ok && bone.ref[j] < c.ref_nodes.size();
                    }
                }
            }
            if (!ok)
                continue;

            // slot kind + 6 * variant (DAT_1433d7170); variant 1 is the game's alternative state
            size_t block = c.kind < slots ? entry(prm, 0, c.kind) : 0;
            c.has_params = block != 0;
            if (c.has_params) {
                for (int i = 0; i < 22; ++i)
                    c.spring[i] = prm.f32(block + 4 * size_t(i));
                for (int i = 0; i < 60; ++i)
                    c.main[i] = prm.f32(block + 0x58 + 4 * size_t(i));
                for (int i = 0; i < 111; ++i)
                    c.bone[i] = prm.f32(block + 0x148 + 4 * size_t(i));
                // FUN_142603900 on the main block
                if (const float* t = table_row(c.kind, c.level_main)) {
                    c.main[2] += t[22];
                    c.main[3] += t[23];
                    for (int i = 0; i < 8; ++i)
                        c.main[9 + i] *= t[24 + i];
                    c.main[17] = std::clamp(c.main[17] * t[32], 0.0f, 1.0f);
                    c.main[22] *= t[33];
                }
                // FUN_142603a10 on the spring block
                if (const float* t = table_row(c.kind, c.level_spring)) {
                    for (int i = 0; i < 4; ++i)
                        c.spring[i] += t[i];
                    for (int i = 4; i < 22; ++i)
                        if (t[i] < 1.0f || c.spring[i] >= 0.1f)
                            c.spring[i] *= t[i];
                }
                // FUN_1426036a0 on the per-bone block
                if (const float* t = table_row(c.kind, c.level_bone)) {
                    float* pb = c.bone;
                    float f8 = pb[0x27] + 0.97f, f9 = pb[0x39] + 0.98f;
                    for (int i = 0; i < 8; ++i)
                        pb[i] *= t[34 + i];
                    pb[0x11] += t[42];
                    pb[0x12] += (c.kind == 0 || c.kind == 2 || c.kind == 4) ? t[43] : -t[43];
                    pb[0x13] += t[44];
                    pb[0x14] += t[45];
                    for (int k = 0; k < 18; ++k) {
                        pb[0x15 + k] *= t[46 + k];
                        if (pb[0x27 + k] < 0.06f) {
                            pb[0x27 + k] *= f8 * t[64 + k];
                            if (pb[0x27 + k] > 0.06f)
                                pb[0x27 + k] = 0.06f;
                        }
                        pb[0x39 + k] *= f9 * t[82 + k];
                        pb[0x4b + k] *= t[100 + k];
                        pb[0x5d + k] *= t[118 + k];
                    }
                }
                // slot 7 (FUN_1425fa410): bone weights from the spring block, by bone number
                for (auto& bone : c.bones)
                    bone.weight = c.spring[4 + bone.id];
            }
            for (auto& bone : c.bones)
                driven_[size_t(pi)][bone.node] = 1;
            chains_.push_back(std::move(c));
        }
    }
    if (chains_.empty())
        return;
    // the body colliders on the first part with the bone, the chains' part first; live ignore masks: the
    // breast bits stay, any hip or leg bit becomes all four
    int home = chains_[0].part;
    for (const auto& src : body_src_) {
        Body body;
        body.src = src;
        body.mask = (src.bits & 3u) | ((src.bits & 0x3cu) ? 0x3cu : 0u);
        for (int k = -1; k < int(parts.size()) && body.part < 0; ++k) {
            int pi = k < 0 ? home : k;
            const auto& nodes = parts[size_t(pi)].model->nodes;
            for (uint32_t n = 0; n < nodes.size(); ++n)
                if (nodes[n].name == src.bone) {
                    body.part = pi;
                    body.node = n;
                    break;
                }
        }
        if (body.part >= 0)
            body_.push_back(body);
    }
}

// FUN_1425face0 for one chain: the attach frame's acceleration drives two damped swings, the attach motion
// a second pair of springs (with the costume's parameter block)
void Bust::swing_step(Chain& c, const std::vector<XMFLOAT4X4>& world, float dt) {
    const float* p = c.main;
    float scale = p[0] * K_ACCEL_SCALE;
    bool breast = c.kind < 2;
    const XMFLOAT4X4& anchor = world[breast ? 2 : c.attach];
    float reach = (c.kind == 2 || c.kind == 3 || (breast && c.level_main > 5)) ? 0.5f : 0.1f;
    XMVECTOR probe = XMVectorAdd(row(anchor, 3), XMVectorScale(XMVectorSetW(row(anchor, 2), 0), reach));
    XMVECTOR prev = row(c.probe, 3), prev2 = row(c.probe_prev, 3);
    XMVECTOR vel = XMVectorSubtract(probe, prev);
    XMVECTOR accel = XMVectorNegate(XMVectorSubtract(vel, XMVectorSubtract(prev, prev2)));
    c.probe_prev = c.probe;
    c.probe = anchor;
    set_row(c.probe, 3, probe);
    XMVECTOR move = XMVectorNegate(XMVectorSubtract(row(anchor, 3), XMLoadFloat4(&c.anchor_pos)));
    if (c.has_params)
        move = XMVectorScale(move, c.spring[3]);
    XMStoreFloat4(&c.anchor_pos, row(anchor, 3));

    float limit = breast ? K_ACCEL_VEL * len3(vel) + p[22] : p[22];
    accel = clamp_length(accel, limit);
    if (c.has_params)
        move = clamp_length(move, c.spring[2]);

    XMFLOAT4X4 inv = store(XMMatrixInverse(nullptr, load(world[c.attach])));
    c.inverse = inv;
    float ax = scale * XMVectorGetX(accel), ay = scale * XMVectorGetY(accel) - p[4], az = scale * XMVectorGetZ(accel);
    float fx = ay * inv._21 + ax * inv._11 + az * inv._31;
    float fy = ax * inv._12 + inv._22 * ay + inv._32 * az;
    float fz = inv._23 * ay + inv._13 * ax + inv._33 * az;
    float side = c.side ? 1.0f : -1.0f;
    if (c.has_params) {
        // the body's push of the last collision step in the attach frame, scaled by direction (bone block)
        const float* pb = c.bone;
        const XMFLOAT3& F = c.force;
        float c0 = F.y * inv._21 + F.x * inv._11 + F.z * inv._31;
        float c1 = F.x * inv._12 + F.y * inv._22 + F.z * inv._32;
        if ((c0 > 0 && c.side) || (c0 < 0 && !c.side))
            c0 *= pb[15] * (breast ? c.squeeze + 1.0f : 1.0f);
        else
            c0 *= pb[16];
        c1 *= c1 <= 0 ? pb[14] : pb[13];
        if (std::fabs(c0) > 0)
            fx = fx * K_CONTACT_KEEP + c0;
        if (std::fabs(c1) > 0)
            fy = fy * K_CONTACT_KEEP + c1;
    }
    float damp = 1.0f - std::min(p[3] * K_DAMP + c.damping, 1.0f);
    auto rub = [&](float v) {
        if (!c.touch)
            return v;
        return v >= 0 ? std::max(v - K_RUB * dt, 0.0f) : std::min(v + K_RUB * dt, 0.0f);
    };

    float rest;
    if (breast) {
        // how far the forearm is above the hand (nodes 4 / 8 left, 10 / 14 right)
        uint32_t arm = c.kind == 0 ? 10 : 4, hand = c.kind == 0 ? 14 : 8;
        float raise = std::clamp((world[arm]._42 - world[hand]._42) * 8.0f, 0.0f, 1.0f);
        rest = raise * p[8] + p[7] + K_REST_OFFSET;
    } else {
        rest = -p[7] - K_REST_OFFSET;
    }
    float v = rest + c.swing[0];
    float force = std::min(v * v, 1.0f) * p[2] * (v <= 0 ? 2.0f : -1.0f) * K_RESTORE;
    if (breast)
        c.swing_vel[0] += ((force - fy) - fz * K_BREAST_X_FROM_Z) * dt;
    else
        c.swing_vel[0] += (fz * K_OTHER_X_FROM_Z + fy + force) * dt;
    c.swing_vel[0] = rub(c.swing_vel[0]);
    c.swing[0] = std::clamp(c.swing_vel[0] * dt + c.swing[0], -1.0f, 1.0f);
    c.swing_vel[0] *= damp;

    float y = c.swing[1];
    force = std::min(y * y, 1.0f) * p[2] * (y > 0 ? -1.0f : 1.0f) * K_RESTORE;
    if (breast)
        c.swing_vel[1] += (side * fz * K_BREAST_Y_FROM_Z + fx + force) * dt;
    else
        c.swing_vel[1] += ((force - fx) - side * fz * K_OTHER_Y_FROM_Z) * dt;
    c.swing_vel[1] = rub(c.swing_vel[1]);
    c.swing[1] = std::clamp(c.swing_vel[1] * dt + y, -1.0f, 1.0f);
    c.swing_vel[1] *= damp;

    if (!c.has_params)
        return;
    const float k = c.spring[0], keep = 1.0f - c.spring[1];
    float mx = XMVectorGetX(move), my = XMVectorGetY(move), mz = XMVectorGetZ(move);
    float side_x = my * inv._21 + mx * inv._11 + mz * inv._31;
    float a = c.spring_pos[0], b = c.spring_pos[1];
    float va = ((std::min(a * a, 1.0f) * k * (a > 0 ? -1.0f : 1.0f) - my) -
                (mx * inv._13 + my * inv._23 + mz * inv._33) * 0.5f) * dt + c.spring_vel[0];
    c.spring_pos[0] = std::clamp(va * dt + a, -1.0f, 1.0f);
    c.spring_vel[0] = va * keep;
    float vb = (std::min(b * b, 1.0f) * k * (b > 0 ? -1.0f : 1.0f) + side_x) * dt + c.spring_vel[1];
    c.spring_vel[1] = vb * keep;
    c.spring_pos[1] = std::clamp(vb * dt + b, -1.0f, 1.0f);
}

void Bust::pose_chain(Chain& c, std::vector<XMFLOAT4X4>& world) {
    // FUN_1425fc5c0: each bone is a weighted sum of its matrix times reference frames of the body
    if (!c.ref_nodes.empty()) {
        std::vector<XMMATRIX> refs;
        for (size_t r = 0; r < c.ref_nodes.size(); ++r)
            refs.push_back(load(c.ref_bind[r]) * load(world[c.ref_nodes[r]]));
        for (auto& bone : c.bones) {
            if (!bone.refs)
                continue;
            XMMATRIX local = load(bone.local), sum{};
            for (int i = 0; i < 4; ++i)
                sum.r[i] = XMVectorZero();
            for (uint32_t j = 0; j < bone.refs; ++j) {
                XMMATRIX m = local * refs[bone.ref[j]];
                for (int i = 0; i < 4; ++i)
                    sum.r[i] = XMVectorMultiplyAdd(m.r[i], XMVectorReplicate(bone.blend[j]), sum.r[i]);
            }
            world[bone.node] = store(sum);
        }
    }

    // FUN_1425fcad0: swing angles to a rotation and shift of every bone in the attach frame
    const float* p = c.main;
    bool breast = c.kind < 2;
    float x = c.swing[0], y = c.swing[1];
    bool up = x > 0, toward = (y > 0 && c.side) || (y < 0 && !c.side);
    bool toward_bone = toward;
    if (!breast) {
        up = !up;
        toward = !toward;
    }
    float angle_x = x * (up ? p[10] : p[9]) * DEG;
    float angle_y = y * (toward ? p[11] : p[12]) * DEG;
    float shift_from_x = x * -(up ? p[14] : p[13]);
    float shift_from_y = y * (toward ? p[15] : p[16]);
    if (!breast) {
        shift_from_x = -shift_from_x;
        shift_from_y = -shift_from_y;
    }
    if (breast && p[15] >= 0.007f) {
        // lying down: the chest's up axis away from vertical scales the sideways swing
        XMFLOAT4 chest_up;
        XMStoreFloat4(&chest_up, row(world[2], 1));
        float pitch = std::atan2(chest_up.y, std::sqrt(chest_up.z * chest_up.z + chest_up.x * chest_up.x));
        float f = std::cos(std::fmod(pitch, 6.2831855f)) *
                  (std::fabs(std::cos(std::atan2(chest_up.y, chest_up.x)) * 0.5f) + 0.5f);
        float f3 = f * 3.0f;
        float shift_a = std::min(std::max(p[15] * f3 * 0.5f, p[15]), p[20]);
        float shift_b = std::min(std::max(p[16] * f3 * 0.5f, p[16]), p[21]);
        float g = toward ? std::min(std::max(f * p[11] * 3.0f, p[11]), p[18])
                         : std::min(std::max(f * p[12] * 0.1f, p[12]), p[19]) * 0.5f;
        angle_y = y * g * DEG;
        shift_from_y = y * (toward ? shift_a : shift_b * 0.5f);
    }
    XMMATRIX inv = load(c.inverse), attach = load(world[c.attach]);
    float k_angle = std::clamp(K_ANGLE, 0.0f, 1.0f), k_shift = std::clamp(K_SPRING_SHIFT, 0.0f, 0.5f);
    for (auto& bone : c.bones) {
        float wa = p[24 + bone.id], wb = p[42 + bone.id];
        float shift_y = p[17] * shift_from_y, tx;
        if (!breast) {
            tx = shift_y * wa;
        } else {
            bool inner = bone.id <= 16 && ((0x10706u >> bone.id) & 1);  // 1, 2, 8, 9, 10, 16
            bool outer = (bone.id >= 4 && bone.id <= 6) || (bone.id >= 12 && bone.id <= 14);
            float less = std::max(wa * 0.5f, 0.2f), more = std::min(wa * 1.5f, 1.0f);
            if (inner)
                tx = shift_y * (toward_bone ? more : less);
            else if (outer)
                tx = shift_y * (toward_bone ? less : more);
            else
                tx = shift_y;
        }
        float ty = wa * shift_from_x;
        float s1 = 0, s2 = 0;
        if (bone.weight > 0) {
            s1 = bone.weight * c.spring_pos[1] * bone.give;
            s2 = bone.weight * c.spring_pos[0] * bone.give;
        }
        float rx = s2 + wb * angle_x, ry = s1 + wb * p[17] * angle_y;
        XMMATRIX m = load(world[bone.node]) * inv;
        if (breast) {
            m = m * XMMatrixRotationX(rx * k_angle) * XMMatrixRotationY(ry * k_angle);
            m = m * XMMatrixTranslation(s1 * k_shift + tx, s2 * k_shift + ty, 0);
        } else {
            m = m * XMMatrixRotationX(rx) * XMMatrixRotationY(ry) * XMMatrixTranslation(tx, ty, 0);
        }
        world[bone.node] = store(m * attach);
    }
    if (!c.has_params)
        return;

    // FUN_1425fdfc0: every bone springs along the direction from the chain's centre towards a target of sag
    // (attach tilted away from up), the depth the last collision step found, bulge from the swing, and volume
    // kept against the other bones; then the contact records for the next collision step
    const float* pb = c.bone;
    const size_t count = c.bones.size();
    XMMATRIX root = load(world[c.bones[0].node]);
    float lift = breast ? std::fabs(world[c.attach]._32) * K_CENTER_LIFT : 0.0f;
    XMVECTOR center = XMVectorAdd(row(world[c.bones[0].node], 3),
                                  XMVector3TransformNormal(XMVectorSet(pb[0x12], pb[0x13], pb[0x14] + lift, 0), root));
    // the centre spheres (+0x8e normal, +0x90 push, +0x92 touch) and the breasts' volume sphere (+0x8c)
    XMVECTOR hub = XMVectorAdd(row(world[c.bones[0].node], 3),
                               XMVector3TransformNormal(XMVectorSet(pb[9], pb[10], pb[11], 0), root));
    XMStoreFloat3(&c.hub, hub);
    if (breast) {
        float side_x = (c.kind == 0 ? 1.0f : -1.0f) * c.squeeze * K_VOLUME_SIDE;
        XMStoreFloat3(&c.volume, XMVectorAdd(hub, XMVector3TransformNormal(XMVectorSet(side_x, 0, K_VOLUME_BACK, 0),
                                                                          load(world[c.attach]))));
    }
    c.placed = true;
    c.touch = false;

    XMVECTOR tilt = XMVectorSubtract(row(world[c.attach], 1), XMVectorSet(0, 1, 0, 0));
    std::vector<XMVECTOR> outward(count);
    std::vector<float> target(count), sag_target(count), depth(count, 0.0f);
    std::vector<char> contact(count, 0);
    for (size_t k = 0; k < count; ++k) {
        int id = c.bones[k].id;
        outward[k] = normalize3(XMVectorSubtract(row(world[c.bones[k].node], 3), center));
        float v = XMVectorGetX(XMVector3Dot(outward[k], tilt)) * pb[7];
        if (c.kind >= 2 && c.kind <= 5)
            v *= K_SAG_HIP;
        float sag;
        if (v >= 0)
            sag = std::clamp(v * pb[0x15 + id], 0.0f, pb[0x27 + id] * 0.5f);
        else
            sag = std::max(pb[0x39 + id] * (id == 0 && breast ? K_SAG_MIN_ROOT : K_SAG_MIN), v);
        sag_target[k] = -sag;
    }
    for (const Edge& e : c.edges)
        if (e.depth > K_EDGE_DEPTH)
            for (uint16_t end : {e.a, e.b})
                depth[end] = std::max(depth[end], std::min(e.depth, pb[0x39 + c.bones[end].id]) * K_EDGE_SHARE);
    float sum = 0, total = 0, depth_sum = 0;
    std::vector<float> clamped(count);
    for (size_t k = 0; k < count; ++k) {
        Bone& bone = c.bones[k];
        int id = bone.id;
        if (bone.depth > K_BONE_DEPTH) {
            contact[k] = 1;
            depth[k] = std::max(depth[k], bone.depth);
        }
        float v = depth[k] + sag_target[k];
        target[k] = v;
        if (v < 0 && -v > pb[0x27 + id])
            v = -pb[0x27 + id];
        else if (v > pb[0x39 + id])
            v = pb[0x39 + id];
        clamped[k] = v;
        XMVECTOR pos = row(world[bone.node], 3);
        bone.depth = 0;
        XMStoreFloat3(&bone.ray_from, center);
        XMStoreFloat3(&bone.ray_to, XMVectorSubtract(pos, XMVectorScale(outward[k], sag_target[k])));
        XMStoreFloat3(&bone.sphere, XMVectorAdd(pos, XMVectorScale(outward[k], K_SPHERE - bone.radial)));
        bone.give = depth[k] <= 0 ? 1.0f : std::max(1.0f - depth[k] / pb[0x39 + id], 0.0f);
        depth_sum += depth[k];
        sum += v;
        total += pb[0x15 + id];
    }
    for (Edge& e : c.edges) {
        XMVECTOR mid = XMVectorScale(
            XMVectorAdd(row(world[c.bones[e.a].node], 3), row(world[c.bones[e.b].node], 3)), 0.5f);
        XMVECTOR n = normalize3(XMVectorSubtract(mid, center));
        float radial = (c.bones[e.a].radial + c.bones[e.b].radial) * 0.5f;
        e.depth = 0;
        XMStoreFloat3(&e.ray_from, center);
        XMStoreFloat3(&e.ray_to, XMVectorSubtract(mid, XMVectorScale(n, sag_target[e.b] * 0.5f)));
        XMStoreFloat3(&e.sphere, XMVectorAdd(mid, XMVectorScale(n, K_SPHERE - radial)));
    }
    c.damping = std::min(depth_sum * K_DAMP_DEPTH / float(count), K_DAMP_MAX);
    XMVECTOR force = XMVectorScale(vec(c.push), pb[12]);
    if (breast && contact[0])
        force = XMVectorScale(force, std::max(1.0f - clamped[0] * K_FORCE_ROOT, 0.0f));
    XMStoreFloat3(&c.force, force);
    c.push = {};
    if (total != 0) {
        float ratio = std::max(sum / total, 0.0f);
        bool bulge_x = !(x > 0), bulge_y = toward_bone;
        if (!breast) {
            bulge_x = !bulge_x;
            bulge_y = !bulge_y;
        }
        for (size_t k = 0; k < count; ++k) {
            int id = c.bones[k].id;
            float v = bulge_y ? y * K_BULGE_Y * (c.side ? 1.0f : -1.0f) * pb[0x4b + id] : 0.0f;
            if (bulge_x)
                v = -(x * K_BULGE_X * pb[0x5d + id]);
            if (!breast)
                v = -v;
            float down = -XMVectorGetY(outward[k]);
            target[k] = (target[k] - v) - ratio * pb[0x15 + id] * pb[0x11] * (down * K_VOLUME_UP + 1.0f);
        }
    }
    c.squeeze = 0;
    for (size_t k = 0; k < count; ++k) {
        Bone& bone = c.bones[k];
        float goal = std::clamp(target[k], -pb[0x27 + bone.id], pb[0x39 + bone.id]);
        // pressed in: the contact gains
        const float* g = contact[k] && bone.radial < goal ? pb + 4 : pb + 1;
        float v = ((goal - bone.radial) * g[0] * pb[0] - bone.radial_vel * g[1] * pb[0]) + bone.radial_vel;
        float friction = g[2] * pb[0];
        bone.radial_vel = v > 0 ? std::max(v - friction, 0.0f) : std::min(v + friction, 0.0f);
        bone.radial += bone.radial_vel;
        if (breast && bone.id <= 15 && ((0xf0f1u >> bone.id) & 1))  // 0, 4..7, 12..15
            c.squeeze += bone.radial;
        XMFLOAT4X4& m = world[bone.node];
        set_row(m, 3, XMVectorSubtract(row(m, 3), XMVectorScale(outward[k], bone.radial)));
    }

    // FUN_142602160: a bone closer to its parent than its rest length is pushed back, at most the bone's limit
    for (size_t k = c.first; k < c.bones.size(); ++k) {
        const Bone& bone = c.bones[k];
        XMVECTOR d = XMVectorSubtract(row(world[bone.node], 3), row(world[c.bones[bone.parent].node], 3));
        float now = len3(d);
        if (!(now < bone.rest))
            continue;
        XMVECTOR push = clamp_length(XMVectorScale(normalize3(d), bone.rest - now), c.bone[0x27 + bone.id]);
        set_row(world[bone.node], 3, XMVectorAdd(row(world[bone.node], 3), push));
    }

    // FUN_1426016d0: vertex normals of the chain's triangles; y towards the parent, x = y cross normal
    std::vector<XMVECTOR> normal(c.bones.size(), XMVectorZero());
    for (size_t t = 0; t + 2 < c.triangles.size(); t += 3) {
        uint16_t ia = c.triangles[t], ib = c.triangles[t + 1], ic = c.triangles[t + 2];
        XMVECTOR pa = row(world[c.bones[ia].node], 3);
        XMVECTOR e2 = XMVectorSubtract(row(world[c.bones[ib].node], 3), pa);
        XMVECTOR e1 = XMVectorSubtract(row(world[c.bones[ic].node], 3), pa);
        XMVECTOR n = XMVectorSetW(normalize3(XMVector3Cross(e2, e1)), 0);
        normal[ia] = XMVectorAdd(normal[ia], n);
        normal[ib] = XMVectorAdd(normal[ib], n);
        normal[ic] = XMVectorAdd(normal[ic], n);
    }
    for (size_t k = c.first; k < c.bones.size(); ++k) {
        const Bone& bone = c.bones[k];
        if (!(len3(normal[k]) > 0))
            continue;
        XMVECTOR pos = row(world[bone.node], 3);
        XMVECTOR dir = normalize3(XMVectorSubtract(row(world[c.bones[bone.parent].node], 3), pos));
        XMVECTOR x_axis = XMVectorSetW(normalize3(XMVector3Cross(dir, normal[k])), 0);
        XMVECTOR z_axis = XMVectorSetW(normalize3(XMVector3Cross(x_axis, dir)), 0);
        XMFLOAT4X4& m = world[bone.node];
        set_row(m, 0, x_axis);
        set_row(m, 1, dir);
        set_row(m, 2, z_axis);
    }
}

void Bust::step(std::vector<Part>& parts, int steps) {
    if (settle_)
        for (auto& c : chains_) {
            const auto& world = parts[size_t(c.part)].world;
            // slot 2: zeroed state, the attach frame as the last anchor, then 0x1d frames on this pose
            c.swing[0] = c.swing[1] = c.swing_vel[0] = c.swing_vel[1] = 0;
            c.spring_pos[0] = c.spring_pos[1] = c.spring_vel[0] = c.spring_vel[1] = 0;
            c.probe = c.probe_prev = store(XMMatrixIdentity());
            c.anchor_pos = {world[c.attach]._41, world[c.attach]._42, world[c.attach]._43, world[c.attach]._44};
            c.placed = c.touch = false;
            c.push = c.force = {};
            c.damping = c.squeeze = 0;
            for (auto& bone : c.bones) {
                bone.depth = 0;
                bone.give = 1;
            }
            for (auto& e : c.edges)
                e.depth = 0;
            for (int i = 0; i < 0x1d; ++i)
                swing_step(c, world, 1.0f);
        }
    settle_ = false;
    for (int i = 0; i < steps; ++i) {
        for (auto& c : chains_) {
            std::vector<XMFLOAT4X4> posed = parts[size_t(c.part)].world;
            swing_step(c, posed, 1.0f);
            pose_chain(c, posed);
            c.output.resize(c.bones.size());
            for (size_t k = 0; k < c.bones.size(); ++k)
                c.output[k] = posed[c.bones[k].node];
            c.has_output = true;
        }
        collide(parts);
    }
    apply(parts);
}

void Bust::collide(const std::vector<Part>& parts) {
    // body colliders: the position on the bone, the axes turned by the bone without its scale
    std::vector<Shape> shapes;
    for (const Body& b : body_) {
        XMMATRIX m = load(parts[size_t(b.part)].world[b.node]);
        XMMATRIX rn = m;
        for (int i = 0; i < 3; ++i)
            rn.r[i] = XMVectorSetW(normalize3(m.r[i]), 0);
        rn.r[3] = XMVectorSet(0, 0, 0, 1);
        const BodyCollider& src = b.src;
        XMMATRIX r = XMMatrixRotationQuaternion(XMVectorSet(src.quat[0], src.quat[1], src.quat[2], src.quat[3])) * rn;
        Shape s;
        s.type = src.shape;
        s.mask = b.mask;
        XMStoreFloat3(&s.center, XMVector3Transform(XMVectorSet(src.pos[0], src.pos[1], src.pos[2], 1), m));
        s.size = {src.size[0], src.size[1], src.size[2]};
        if (s.type == BodyCollider::Capsule)
            XMStoreFloat3(&s.axis[0], XMVector3TransformNormal(XMVectorSet(src.axis[0], src.axis[1], src.axis[2], 0), r));
        else if (s.type == BodyCollider::Box)
            for (int i = 0; i < 3; ++i)
                XMStoreFloat3(&s.axis[i], r.r[i]);
        shapes.push_back(s);
    }
    for (const Chain& c : chains_)
        if (c.kind < 2 && c.has_params && c.placed) {
            Shape s;
            s.center = c.volume;
            s.size.x = c.bone[8] * K_VOLUME;
            s.mask = uint64_t(1) << c.kind;
            shapes.push_back(s);
        }
    for (Chain& c : chains_) {
        if (!c.has_params || !c.placed)
            continue;
        uint64_t group = uint64_t(1) << c.kind;
        XMVECTOR hub = vec(c.hub);
        float r = c.bone[8];
        for (const Shape& s : shapes) {
            if (s.mask & group)
                continue;
            // 14262a4f0: the centre sphere is pushed out of the shape; 14262a7e0: the larger one touches it
            float d = distance(s, hub);
            if (d < r + K_TOUCH)
                c.touch = true;
            if (d > 0 && d < r) {
                XMVECTOR v = XMVectorSubtract(surface_closest(s, hub), hub);
                XMStoreFloat3(&c.push, XMVectorSubtract(vec(c.push), XMVectorScale(v, (r - d) / d)));
            }
            // 142629b80: the deepest ray depth of the bone and edge spheres in the shape
            for (Bone& bone : c.bones)
                if (distance(s, vec(bone.sphere)) < K_SPHERE)
                    bone.depth = std::max(bone.depth, ray_depth(s, vec(bone.ray_from), vec(bone.ray_to), hub));
            for (Edge& e : c.edges)
                if (distance(s, vec(e.sphere)) < K_SPHERE)
                    e.depth = std::max(e.depth, ray_depth(s, vec(e.ray_from), vec(e.ray_to), hub));
        }
    }
}

std::string Bust::describe() const {
    std::string out;
    char line[512];
    for (auto& c : chains_) {
        float lo = 0, hi = 0, depth = 0;
        int touching = 0;
        for (auto& bone : c.bones) {
            lo = std::min(lo, bone.radial);
            hi = std::max(hi, bone.radial);
            depth = std::max(depth, bone.depth);
            touching += bone.depth > K_BONE_DEPTH;
        }
        for (auto& e : c.edges)
            depth = std::max(depth, e.depth);
        std::snprintf(line, sizeof(line),
                      "bust chain kind %u side %d bones %zu edges %zu params %d table %d: swing %.4f %.4f vel %.4f "
                      "%.4f spring %.4f %.4f radial %.4f..%.4f contact bones %d depth %.4f push %.4f touch %d "
                      "damping %.3f squeeze %.4f\n",
                      c.kind, int(c.side), c.bones.size(), c.edges.size(), int(c.has_params), int(!table_.empty()),
                      c.swing[0], c.swing[1], c.swing_vel[0], c.swing_vel[1], c.spring_pos[0], c.spring_pos[1], lo,
                      hi, touching, depth, len3(vec(c.push)), int(c.touch), c.damping, c.squeeze);
        out += line;
    }
    std::snprintf(line, sizeof(line), "bust body colliders %zu of %zu\n", body_.size(), body_src_.size());
    out += line;
    return out;
}

void Bust::apply(std::vector<Part>& parts) const {
    for (auto& c : chains_) {
        if (!c.has_output)
            continue;
        Part& part = parts[size_t(c.part)];
        for (size_t k = 0; k < c.bones.size(); ++k)
            part.world[c.bones[k].node] = c.output[k];
    }
}
