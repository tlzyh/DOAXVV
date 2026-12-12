#include "physics.h"

#include "character.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace DirectX;

namespace {

XMMATRIX load(const XMFLOAT4X4& m) { return XMLoadFloat4x4(&m); }

XMFLOAT4X4 store(FXMMATRIX m) {
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, m);
    return out;
}

XMVECTOR ld(const XMFLOAT4& v) { return XMLoadFloat4(&v); }

XMFLOAT4 st(FXMVECTOR v) {
    XMFLOAT4 out;
    XMStoreFloat4(&out, v);
    return out;
}

float dot3(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

// xyz scaled to unit length unless the squared length is at most 1e-36 (cef20); w passes through
XMVECTOR normalize3(FXMVECTOR v) {
    float l = dot3(v, v);
    if (!(l > 1e-36f))
        return v;
    return XMVectorSelect(v, XMVectorScale(v, 1.0f / std::sqrt(l)), XMVectorSelectControl(1, 1, 1, 0));
}

XMVECTOR xyz(FXMVECTOR v) { return XMVectorSetW(v, 0); }

// 140068270: the point with w = 1 times the matrix
XMVECTOR transform(FXMVECTOR v, const XMFLOAT4X4& m) { return XMVector3Transform(v, load(m)); }

// raw ACSCLS bytes, read by offset as the game does; reads past the end give 0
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
    XMFLOAT4 vec(size_t o) const { return {get<float>(o), get<float>(o + 4), get<float>(o + 8), get<float>(o + 12)}; }
    XMFLOAT4X4 mat(size_t o) const {
        XMFLOAT4X4 m;
        for (int i = 0; i < 16; ++i)
            (&m._11)[i] = get<float>(o + 4 * size_t(i));
        return m;
    }
};

// TMC block header: +0x14 entry count, +0x20 offset of the entry offset table (or of the data of a list
// block); offsets are relative to the block, 0 = absent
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

template <class T> std::vector<T> list(const Bytes& b, size_t block) {
    std::vector<T> out;
    size_t at = block ? data(b, block) : 0;
    if (!at)
        return out;
    uint32_t count = b.u32(block + 0x14);
    if (at + size_t(count) * sizeof(T) > b.d.size())
        return out;
    for (uint32_t i = 0; i < count; ++i)
        out.push_back(b.get<T>(at + sizeof(T) * i));
    return out;
}

// entry k of the block nested at +0x28 of a chain sub-block
std::vector<uint16_t> nested_list(const Bytes& b, size_t sub, uint32_t k) {
    uint32_t off = b.u32(sub + 0x28);
    if (!off)
        return {};
    return list<uint16_t>(b, entry(b, sub + off, k));
}

// 140085cd0: rotation of euler angles x, y, z (row vectors)
XMMATRIX euler_matrix(float x, float y, float z) {
    float sx = std::sin(x), cx = std::cos(x), sy = std::sin(y), cy = std::cos(y), sz = std::sin(z), cz = std::cos(z);
    return XMMATRIX(cy * cz, cy * sz, -sy, 0,                                 //
                    sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy, 0,  //
                    cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy, 0,  //
                    0, 0, 0, 1);
}

// 140085fd0 as compiled: s = a . (b - a) where the closest point to the origin needs -a . (b - a)
XMVECTOR segment_point(FXMVECTOR a, FXMVECTOR b) {
    XMVECTOR d = b - a;
    float s = dot3(d, a);
    if (!(s > 0))
        return a;
    float l = dot3(d, d);
    if (l <= s)
        return b;
    return a + d * (s / l);
}

// 140093cc0: point of the segment for the cylinder test (t = a.y / d.y as compiled)
XMVECTOR cylinder_segment_point(FXMVECTOR a, FXMVECTOR b) {
    XMVECTOR d = b - a;
    float dy = XMVectorGetY(d);
    float t = std::fabs(dy) > 1e-5f ? XMVectorGetY(a) / dy : dot3(a, d) / std::sqrt(dot3(d, d));
    XMVECTOR p = a + d * t;
    float t2 = dot3(p - a, d) / dot3(d, d);
    if (!(t2 >= 0))
        return a;
    return t2 > 1 ? b : p;
}

// inside test of a local point: the masked point (components the push keeps) and its unit normal
bool contact(int type, FXMVECTOR l, XMVECTOR& masked, XMVECTOR& n) {
    float x = XMVectorGetX(l), y = XMVectorGetY(l), z = XMVectorGetZ(l);
    if (type == 1) {  // 140088620 unit sphere
        if (!(x * x + y * y + z * z < 1))
            return false;
        masked = XMVectorSet(x, y, z, 0);
    } else if (type == 2) {  // 1400936c0 unit cylinder along y: cap or side, whichever is nearer
        float r2 = z * z + x * x, y2 = y * y;
        if (r2 <= y2) {
            if (!(y2 < 1))
                return false;
            masked = XMVectorSet(0, y, 0, 0);
        } else {
            if (!(r2 < 1))
                return false;
            masked = XMVectorSet(x, 0, z, 0);
        }
    } else if (type == 3) {  // 1400865f0 unit cube: out along the largest axis
        float x2 = x * x, y2 = y * y, z2 = z * z;
        if (!(x2 < 1 && y2 < 1 && z2 < 1))
            return false;
        if (x2 <= y2 || x2 <= z2)
            masked = z2 < y2 ? XMVectorSet(0, y, 0, 0) : XMVectorSet(0, 0, z, 0);
        else
            masked = XMVectorSet(x, 0, 0, 0);
    } else {
        return false;
    }
    n = xyz(normalize3(masked));
    return true;
}

// velocity at a contact: normal part |vn| x restitution, tangential part x tangent, plus the collider's
// own motion along the normal (slot +0x90: this slot's local -> last slot's local) x push
XMVECTOR respond(const XMFLOAT4X4& world, const XMFLOAT4X4& motion, FXMVECTOR n, FXMVECTOR point, FXMVECTOR vel,
                 const XMFLOAT4& restitution, const XMFLOAT4& tangent, const XMFLOAT4& push) {
    XMVECTOR big_n = xyz(normalize3(XMVector3TransformNormal(n, load(world))));
    float vn = dot3(big_n, vel);
    XMVECTOR v = big_n * std::fabs(vn) * ld(restitution) + (vel - big_n * vn) * ld(tangent);
    float delta = dot3(transform(point, motion) - point, n);
    if (delta > 0)
        v += big_n * delta * ld(push);
    return v;
}

float angle_between(FXMVECTOR a, FXMVECTOR b) {
    float d = dot3(normalize3(a), normalize3(b));
    return std::acos(std::clamp(d, -1.0f, 1.0f));
}

XMMATRIX frame_of(FXMVECTOR row1_to, FXMVECTOR pos, FXMVECTOR up) {
    XMVECTOR y = xyz(normalize3(row1_to - pos));
    XMVECTOR x = xyz(normalize3(XMVector3Cross(y, up)));
    XMVECTOR z = xyz(normalize3(XMVector3Cross(x, y)));
    return XMMATRIX(x, y, z, XMVectorSetW(pos, 1));
}

constexpr uint32_t CHAIN_CLOTH = 0, CHAIN_RIBBON = 1, CHAIN_HAIR = 3;
constexpr size_t MAX_COLLIDERS = 16, MAX_CLOTH_COLLIDERS = 32;  // c7b7c, c8888

}  // namespace

void Physics::clear() {
    chains_.clear();
    colliders_.clear();
    driven_.clear();
}

void Physics::reset() {
    for (auto& c : chains_) {
        c.reset = true;
        c.has_output = false;
    }
    for (auto& c : colliders_)
        c.ready = false;
}

void Physics::build(const std::vector<Part>& parts) {
    clear();
    driven_.resize(parts.size());
    for (int pi = 0; pi < int(parts.size()); ++pi) {
        const Part& part = parts[size_t(pi)];
        size_t nodes = part.model->nodes.size();
        driven_[size_t(pi)].assign(nodes, 0);
        if (part.acscls.empty())
            continue;
        Bytes b{part.acscls};
        size_t e0 = entry(b, 0, 0), e1 = entry(b, 0, 1);
        if (e0) {
            // +0x30: one (type, start node, class hash) triple per chain block of the table
            size_t head = e0 + 0x30, triples = data(b, head);
            uint32_t count = b.u32(head + 0x14);
            for (uint32_t i = 0; triples && i < count; ++i) {
                size_t cb = entry(b, e0, i);
                uint32_t type = b.u32(triples + 12 * size_t(i));
                if ((type != CHAIN_HAIR && type != CHAIN_CLOTH && type != CHAIN_RIBBON) || !cb)
                    continue;
                size_t sub0 = entry(b, cb, 0), sub1 = entry(b, cb, 1);
                if (!sub0 || !sub1)
                    continue;
                Chain c;
                c.part = pi;
                c.type = type;
                const bool cloth = type == CHAIN_CLOTH;
                c.pivot = b.vec(cb + 0x30);
                c.rotation_follow = b.vec(cb + 0x50);
                c.gravity = b.vec(cb + 0x60);
                c.translation_follow = b.vec(cb + 0x70);
                c.wind = b.vec(cb + 0x80);
                c.root = b.u32(cb + 0x90);
                c.substeps = std::clamp<uint16_t>(b.u16(cb + 0x94), 1, 10);
                c.fixed = b.u16(cb + 0x96);
                bool ok = c.root < nodes;
                size_t at = data(b, sub0);
                uint32_t records = b.u32(sub0 + 0x14);
                uint16_t particles = 0;
                for (uint32_t r = 0; at && ok && r < records; ++r) {
                    size_t o = at + 0xa0 * size_t(r);
                    Record rec;
                    rec.bind = b.mat(o);
                    rec.damping = b.vec(o + 0x40);
                    rec.restitution = b.vec(o + 0x50);
                    rec.tangent = b.vec(o + 0x60);
                    rec.push = b.vec(o + 0x70);
                    rec.shape = b.get<float>(o + 0x80);
                    rec.turn = b.get<float>(o + 0x84);
                    rec.bone = b.u32(o + 0x88);
                    rec.particle = b.u16(o + 0x8c);
                    rec.parent = b.u16(o + 0x8e);
                    ok = rec.bone < nodes && rec.parent < records && rec.particle < 1024;
                    particles = std::max<uint16_t>(particles, uint16_t(rec.particle + 1));
                    c.records.push_back(rec);
                }
                at = data(b, sub1);
                uint32_t edges = b.u32(sub1 + 0x14);
                for (uint32_t e = 0; at && ok && e < edges; ++e) {
                    size_t o = at + 0x60 * size_t(e);
                    Edge edge;
                    edge.rest = b.vec(o);
                    edge.share_a = b.vec(o + 0x10);
                    edge.share_b = b.vec(o + 0x20);
                    edge.compress = b.vec(o + 0x30);
                    edge.stretch = b.vec(o + 0x40);
                    edge.record_a = b.u16(o + 0x50);
                    edge.record_b = b.u16(o + 0x52);
                    edge.particle_a = b.u16(o + 0x54);
                    edge.particle_b = b.u16(o + 0x56);
                    ok = edge.record_a < records && edge.record_b < records && edge.particle_a < particles &&
                         edge.particle_b < particles;
                    c.edges.push_back(edge);
                }
                c.point_nodes = nested_list(b, sub0, 0);
                c.collision_edges = nested_list(b, sub1, 0);
                c.distance_edges = nested_list(b, sub1, 1);
                for (uint16_t r : c.point_nodes)
                    ok = ok && r < records;
                for (uint16_t e : c.collision_edges)
                    ok = ok && e < edges;
                for (uint16_t e : c.distance_edges)
                    ok = ok && e < edges;
                // 140098060: one sub-block lists the only collider ids, else another the excluded ones
                // (hair and ribbon 3 and 2; cloth 4 and 3, its sub-block 2 being the triangles)
                size_t inc = entry(b, cb, cloth ? 4 : 3), exc = entry(b, cb, cloth ? 3 : 2);
                c.has_exclude = exc != 0;
                c.has_include = inc != 0;
                c.exclude = list<uint32_t>(b, exc);
                c.include = list<uint32_t>(b, inc);
                if (size_t tri = cloth ? entry(b, cb, 2) : 0) {
                    size_t tat = data(b, tri);
                    uint32_t n = b.u32(tri + 0x14);
                    for (uint32_t t = 0; tat && ok && t < 3 * n; ++t) {
                        c.triangles.push_back(b.u16(tat + 2 * size_t(t)));
                        ok = c.triangles.back() < particles;
                    }
                }
                // 140077c40 reset: +0x60 bone count; nested block at +0x30 holds the bones' node indices
                // and inverse bind matrices; 0x60 per record: local matrix, 4 weights, 4 byte indices, count
                if (size_t sk = type == CHAIN_HAIR ? 0 : entry(b, cb, cloth ? 5 : 4)) {
                    size_t inner = sk + 0x30, bones_at = entry(b, inner, 0), mats_at = entry(b, inner, 1);
                    size_t at_skin = data(b, sk);
                    uint32_t bones = b.u32(sk + 0x60), recs = b.u32(sk + 0x14);
                    bool skin_ok = bones_at && mats_at && at_skin && bones <= 256 && recs >= c.records.size();
                    for (uint32_t k = 0; skin_ok && k < bones; ++k) {
                        c.skin_bones.push_back(b.u32(bones_at + 4 * size_t(k)));
                        c.skin_inverse.push_back(b.mat(mats_at + 0x40 * size_t(k)));
                        skin_ok = c.skin_bones.back() < nodes;
                    }
                    for (size_t r = 0; skin_ok && r < c.records.size(); ++r) {
                        size_t o = at_skin + 0x60 * r;
                        SkinRecord s;
                        s.local = b.mat(o);
                        s.count = b.u32(o + 0x54);
                        skin_ok = s.count <= 4;
                        for (uint32_t k = 0; skin_ok && k < s.count; ++k) {
                            s.weight[k] = b.get<float>(o + 0x40 + 4 * size_t(k));
                            s.bone[k] = b.get<uint8_t>(o + 0x50 + k);
                            skin_ok = s.bone[k] < bones;
                        }
                        c.skin.push_back(s);
                    }
                    if (!skin_ok) {
                        c.skin_bones.clear();
                        c.skin_inverse.clear();
                        c.skin.clear();
                    }
                    c.skin_world.resize(c.skin_bones.size());
                }
                if (!ok || c.records.empty() || c.fixed > c.records.size())
                    continue;
                c.particles.resize(particles);
                for (size_t r = c.fixed; r < c.records.size(); ++r)
                    driven_[size_t(pi)][c.records[r].bone] = 1;
                chains_.push_back(std::move(c));
            }
        }
        // The face block's only collider is a 0.40 m sphere on MOT01_Head (nag, szk; hash 7d328af9).
        // It is not one of the hair solver's colliders: the game keeps nag's ponytail on the authored
        // hang, and this sphere pushes every strand out to its surface. The two face colliders seen on
        // Misaki's hair object come from somewhere else (阶段总结.md 15.2).
        if (e1 && part.role != PartRole::Face) {
            // +0x30: (file type, node, id) triples, file type 2 = ellipsoid, 1 = cylinder
            size_t head = e1 + 0x30, triples = data(b, head);
            uint32_t count = b.u32(e1 + 0x14);
            for (uint32_t i = 0; triples && i < count; ++i) {
                uint32_t file_type = b.u32(triples + 12 * size_t(i));
                size_t def = entry(b, e1, i);
                Collider c;
                c.part = pi;
                c.type = file_type == 2 ? 1 : file_type == 1 ? 2 : 0;
                if (!def || !c.type)
                    continue;
                XMFLOAT4 euler = b.vec(def), radii = b.vec(def + 0x10), offset = b.vec(def + 0x20);
                c.node = b.u32(def + 0x30);
                c.id = b.u32(def + 0x34);
                if (c.node >= nodes)
                    continue;
                // 1400881d0: radii x rotation, then the offset
                XMMATRIX shape = XMMatrixScaling(radii.x, radii.y, radii.z) * euler_matrix(euler.x, euler.y, euler.z);
                shape.r[3] = XMVectorSet(offset.x, offset.y, offset.z, 1);
                c.shape = store(shape);
                colliders_.push_back(c);
            }
        }
    }
}

// 140089920: the bone matrix interpolated from the last frame in 10 slots (rotation slerp, scale and position
// lerp), each slot shape x bone; the first frame fills all slots with the current matrix
void Physics::update_collider(Collider& c, const std::vector<Part>& parts) {
    const Part& part = parts[size_t(c.part)];
    const XMFLOAT3& s = part.scale[c.node];
    XMMATRIX bone = XMMatrixScaling(s.x, s.y, s.z) * load(part.world[c.node]);
    XMVECTOR scale, rotation, position;
    XMMatrixDecompose(&scale, &rotation, &position, bone);
    rotation = XMQuaternionNormalize(rotation);
    XMMATRIX shape = load(c.shape);
    if (!c.ready) {
        XMMATRIX w = shape * bone;
        for (Slot& slot : c.slots) {
            slot.world = store(w);
            slot.inverse = store(XMMatrixInverse(nullptr, w));
            slot.motion = store(XMMatrixIdentity());
        }
    } else {
        XMVECTOR r0 = ld(c.rotation), s0 = ld(c.scale), p0 = ld(c.position);
        XMMATRIX prev_inverse = load(c.slots[9].inverse);
        for (int i = 0; i < 10; ++i) {
            float t = float(i + 1) * 0.1f;  // ced5c
            XMMATRIX m = XMMatrixScalingFromVector(XMVectorLerp(s0, scale, t)) *
                         XMMatrixRotationQuaternion(XMQuaternionSlerp(r0, rotation, t)) *
                         XMMatrixTranslationFromVector(XMVectorLerp(p0, position, t));
            XMMATRIX w = shape * m;
            XMMATRIX inv = XMMatrixInverse(nullptr, w);
            c.slots[i].world = store(w);
            c.slots[i].inverse = store(inv);
            c.slots[i].motion = store(w * prev_inverse);
            prev_inverse = inv;
        }
    }
    c.rotation = st(rotation);
    c.scale = st(scale);
    c.position = st(position);
    c.ready = true;
}

bool Physics::point_test(const Collider& c, Particle& p, const Record& r, uint32_t slot) const {
    const Slot& s = c.slots[slot];
    XMVECTOR pos = ld(p.pos);
    XMVECTOR l = transform(pos, s.inverse), masked, n;
    if (!contact(c.type, l, masked, n))
        return false;
    XMVECTOR pushed = l + (n - masked);
    p.pos = st(XMVectorSetW(transform(pushed, s.world), XMVectorGetW(pos)));
    p.vel = st(respond(s.world, s.motion, n, pushed, ld(p.vel), r.restitution, r.tangent, r.push));
    return true;
}

// 140088c50 / 140093cc0 / 140086c50: the segment's point is pushed out, both ends move by the same offset
bool Physics::segment_test(const Collider& c, Particle& a, Particle& b, const Record& ra, const Record& rb,
                           uint32_t slot) const {
    const Slot& s = c.slots[slot];
    XMVECTOR pa = ld(a.pos), pb = ld(b.pos);
    XMVECTOR la = transform(pa, s.inverse), lb = transform(pb, s.inverse);
    XMVECTOR q = c.type == 2 ? cylinder_segment_point(la, lb) : segment_point(la, lb), masked, n;
    if (!contact(c.type, q, masked, n))
        return false;
    XMVECTOR delta = n - masked;
    a.pos = st(XMVectorSetW(transform(la + delta, s.world), XMVectorGetW(pa)));
    b.pos = st(XMVectorSetW(transform(lb + delta, s.world), XMVectorGetW(pb)));
    a.vel = st(respond(s.world, s.motion, n, q, ld(a.vel), ra.restitution, ra.tangent, ra.push));
    b.vel = st(respond(s.world, s.motion, n, q, ld(b.vel), rb.restitution, rb.tangent, rb.push));
    return true;
}

// colliders that pass the id lists, nearest to the pivot first (14006f550 / 140079150 partial sort)
std::vector<const Physics::Collider*> Physics::nearest_colliders(const Chain& c, size_t limit) const {
    XMVECTOR pivot = transform(XMVectorSetW(ld(c.pivot), 1), c.root_now);
    std::vector<std::pair<float, const Collider*>> nearest;
    for (auto& col : colliders_) {
        if (c.has_include ? !std::binary_search(c.include.begin(), c.include.end(), col.id)
                          : c.has_exclude && std::binary_search(c.exclude.begin(), c.exclude.end(), col.id))
            continue;
        nearest.push_back({XMVectorGetX(XMVector3Length(transform(pivot, col.slots[9].inverse))), &col});
    }
    std::stable_sort(nearest.begin(), nearest.end(), [](auto& a, auto& b) { return a.first < b.first; });
    if (nearest.size() > limit)
        nearest.resize(limit);
    std::vector<const Collider*> out;
    for (auto& n : nearest)
        out.push_back(n.second);
    return out;
}

// 14006a510 for one chain, on the animated matrices already in the particles and root_now
void Physics::step_chain(Chain& c) {
    const float dt = 1.0f;  // param +0x220
    const XMMATRIX root = load(c.root_now);
    auto particle = [&](uint32_t record) -> Particle& { return c.particles[c.records[record].particle]; };
    const uint32_t count = uint32_t(c.records.size()), fixed = c.fixed;
    if (c.reset) {
        for (auto& p : c.particles) {
            XMMATRIX m = load(p.anim);
            p.pos = st(m.r[3]);
            p.up = st(m.r[2]);
            p.vel = p.acc = p.extra = XMFLOAT4(0, 0, 0, 0);
        }
        c.prev_root = c.root_now;
        c.reset = false;
        c.has_output = false;
        return;
    }

    const std::vector<const Collider*> nearest = nearest_colliders(c, MAX_COLLIDERS);
    // fixed particles follow their bones; free ones get the root's motion since the last frame
    for (uint32_t i = 0; i < fixed; ++i) {
        Particle& p = particle(i);
        p.extra = st((load(p.anim).r[3] - ld(p.pos)) / dt);
    }
    XMFLOAT4X4 m = store(XMMatrixInverse(nullptr, load(c.prev_root)) * root);
    XMVECTOR w = XMVectorSet(m._23, m._31, m._12, 0);
    XMVECTOR moved = root.r[3] - load(c.prev_root).r[3];
    for (uint32_t i = fixed; i < count; ++i) {
        Particle& p = particle(i);
        XMVECTOR d = ld(p.pos) - root.r[3];
        XMVECTOR e = XMVector3Cross(w, XMVector3Cross(w, d));
        p.extra = st((moved * ld(c.translation_follow) - e * ld(c.rotation_follow)) / dt);
    }

    const XMVECTOR gravity_term = XMLoadFloat3(&gravity) * ld(c.gravity);
    const XMVECTOR wind_term = XMLoadFloat3(&wind) * ld(c.wind);
    const uint32_t stride = 10 / c.substeps;
    const float h = dt / float(c.substeps);
    auto average = [](Particle& p, XMVECTOR v0, XMVECTOR sum, float n) {
        p.vel = st(sum / n * 0.5f + v0 * 0.5f);  // cf040, cf0c0
    };
    for (uint32_t slot = stride - 1; slot < 10; slot += stride) {
        for (uint32_t i = 0; i < fixed; ++i) {
            Particle& p = particle(i);
            p.pos = st(ld(p.extra) * h + ld(p.pos));
        }
        for (uint32_t i = fixed; i < count; ++i) {
            Particle& p = particle(i);
            XMVECTOR acc = gravity_term + wind_term - ld(p.vel) * dt * ld(c.records[i].damping);
            XMVECTOR vel = acc * h + ld(p.vel);
            XMVECTOR pos = vel * h + ld(p.pos);
            p.acc = st(acc);
            p.vel = st(vel);
            p.pos = st(ld(p.extra) * h + pos);
        }
        for (uint16_t ei : c.collision_edges) {
            const Edge& e = c.edges[ei];
            Particle &a = c.particles[e.particle_a], &b = c.particles[e.particle_b];
            const XMVECTOR va = ld(a.vel), vb = ld(b.vel);
            XMVECTOR sa = va, sb = vb;
            float n = 1;
            for (const Collider* col : nearest) {
                if (col->flag_d4 && !col->flag_d5)
                    continue;
                if (segment_test(*col, a, b, c.records[e.record_a], c.records[e.record_b], slot)) {
                    sa += ld(a.vel);
                    sb += ld(b.vel);
                    a.vel = st(va);
                    b.vel = st(vb);
                    n += 1;
                }
            }
            average(a, va, sa, n);
            average(b, vb, sb, n);
        }
        for (uint16_t ri : c.point_nodes) {
            Particle& p = particle(ri);
            const XMVECTOR v0 = ld(p.vel);
            XMVECTOR sum = v0;
            float n = 1;
            for (const Collider* col : nearest) {
                if (col->flag_d4 && !col->flag_d5)
                    continue;
                if (point_test(*col, p, c.records[ri], slot)) {
                    sum += ld(p.vel);
                    p.vel = st(v0);
                    n += 1;
                }
            }
            average(p, v0, sum, n);
        }
    }

    // distance constraints: only stretching is undone, by moving the second end
    for (uint16_t ei : c.distance_edges) {
        const Edge& e = c.edges[ei];
        Particle &a = c.particles[e.particle_a], &b = c.particles[e.particle_b];
        XMVECTOR diff = ld(a.pos) - ld(b.pos);
        float len = std::sqrt(dot3(diff, diff));
        const XMFLOAT4& rest = e.rest;
        if (len > rest.x && len > rest.y && len > rest.z && len > rest.w)
            b.pos = st(ld(b.pos) + diff / len * (XMVectorReplicate(len) - ld(rest)));
    }

    // back towards the bind shape: the record's bind matrix on the parent's frame, by an angle-weighted step
    for (uint32_t i = fixed; i < count; ++i) {
        const Record& r = c.records[i];
        float k = r.shape * dt;
        Particle& p = particle(i);
        const Record& pr = c.records[r.parent];
        Particle& parent = c.particles[pr.particle];
        XMMATRIX f = r.parent < fixed ? load(parent.anim)
                                      : frame_of(ld(c.particles[c.records[pr.parent].particle].pos), ld(parent.pos),
                                                 ld(parent.up));
        XMMATRIX target = load(r.bind) * f;
        p.up = st(target.r[2]);
        float angle = angle_between(ld(p.pos) - target.r[3], target.r[2]);
        float t = (angle * 0.63662f + 0.5f) * k;  // ced78 = 2 / pi, ced74
        if (t >= 1)
            t = 1;
        if (t <= k)
            t = k;
        p.pos = st(ld(p.pos) * (1 - t) + target.r[3] * t);
    }

    // +0x27c extra rounds of point tests against the colliders flagged at +0x7d4 (none in the viewer yet)
    for (uint32_t slot = stride - 1; slot < 10; slot += stride)
        for (uint16_t ri : c.point_nodes) {
            Particle& p = particle(ri);
            const XMVECTOR v0 = ld(p.vel);
            XMVECTOR sum = v0;
            float n = 1;
            for (int pass = 0; pass < extra_passes; ++pass)
                for (const Collider* col : nearest)
                    if (col->flag_d4 && point_test(*col, p, c.records[ri], slot)) {
                        sum += ld(p.vel);
                        p.vel = st(v0);
                        n += 1;
                    }
            average(p, v0, sum, n);
        }

    // write-back (14006dab0): y towards the parent particle, x and z from the stored up vector
    for (auto& p : c.particles)
        if (!std::isfinite(p.pos.x) || !std::isfinite(p.pos.y) || !std::isfinite(p.pos.z)) {
            c.reset = true;
            c.has_output = false;
            return;
        }
    c.output.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        Particle& p = particle(i);
        if (i < fixed) {
            c.output[i] = p.anim;
        } else {
            Particle& parent = c.particles[c.records[c.records[i].parent].particle];
            c.output[i] = store(frame_of(ld(parent.pos), ld(p.pos), ld(p.up)));
        }
    }
    c.has_output = true;
    c.prev_root = c.root_now;
}

// length limit: only stretching, by moving the second end back to the rest length (all four components strict)
static void limit_length(XMFLOAT4& a, XMFLOAT4& b, const XMFLOAT4& rest) {
    XMVECTOR diff = ld(a) - ld(b);
    float len = std::sqrt(dot3(diff, diff));
    if (len > rest.x && len > rest.y && len > rest.z && len > rest.w)
        b = st(ld(b) + diff / len * (XMVectorReplicate(len) - ld(rest)));
}

// 140077c40 for one cloth or ribbon chain: a reset (skinned or animated pose, then one pass of the reset
// variant), the hold branch or the normal substeps, then the write-back: the length limit again on a copy,
// frames as for hair, blended from the animated pose by param +0x224
void Physics::step_cloth(Chain& c) {
    auto particle = [&](uint32_t record) -> Particle& { return c.particles[c.records[record].particle]; };
    const uint32_t count = uint32_t(c.records.size()), fixed = c.fixed;
    if (c.reset) {
        std::vector<XMMATRIX> skin(c.skin_bones.size());
        for (size_t k = 0; k < skin.size(); ++k)
            skin[k] = load(c.skin_inverse[k]) * load(c.skin_world[k]);
        for (uint32_t i = 0; i < count; ++i) {
            Particle& p = particle(i);
            if (c.skin.empty()) {
                XMMATRIX m = load(p.anim);
                p.pos = st(m.r[3]);
                p.up = st(m.r[2]);
            } else {
                // linear blend of the record's matrix through its bones: row 3 position, row 2 up
                const SkinRecord& s = c.skin[i];
                XMVECTOR up = XMVectorZero(), pos = XMVectorZero();
                for (uint32_t k = 0; k < s.count; ++k) {
                    XMMATRIX m = load(s.local) * skin[s.bone[k]];
                    up += m.r[2] * s.weight[k];
                    pos += m.r[3] * s.weight[k];
                }
                p.pos = st(pos);
                p.up = st(up);
            }
            p.vel = p.acc = p.extra = XMFLOAT4(0, 0, 0, 0);
        }
        simulate_cloth(c, true);
        c.reset = false;
    } else if (hold) {
        // 140077c40 with +0x280 / +0x283: every particle moved by inv(previous root) x root, up rotated only
        XMMATRIX carry = XMMatrixInverse(nullptr, load(c.prev_root)) * load(c.root_now);
        for (uint32_t i = 0; i < count; ++i) {
            Particle& p = particle(i);
            float pw = p.pos.w, uw = p.up.w;
            p.pos = st(XMVectorSetW(XMVector4Transform(XMVectorSetW(ld(p.pos), 1), carry), pw));
            p.up = st(XMVectorSetW(XMVector3TransformNormal(ld(p.up), carry), uw));
        }
    } else {
        simulate_cloth(c, false);
    }

    std::vector<XMFLOAT4> out(c.particles.size());
    for (uint32_t i = 0; i < count; ++i) {
        const Particle& p = particle(i);
        out[c.records[i].particle] = XMFLOAT4(p.pos.x, p.pos.y, p.pos.z, 1);
    }
    for (uint16_t ei : c.distance_edges) {
        const Edge& e = c.edges[ei];
        limit_length(out[e.particle_a], out[e.particle_b], e.rest);
    }
    // a non-finite particle resets the chain on the next step; this step still writes its frames
    for (uint32_t i = 0; i < count; ++i) {
        XMVECTOR v = ld(out[c.records[i].particle]) + ld(particle(i).up);
        if (XMVector4IsNaN(v) || XMVector4IsInfinite(v))
            c.reset = true;
    }
    const float weight = write_weight;
    c.output.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const Record& r = c.records[i];
        const XMMATRIX anim = load(c.particles[r.particle].anim);
        if (i < fixed || !(weight > 0)) {
            c.output[i] = store(anim);
            continue;
        }
        XMMATRIX f = frame_of(ld(out[c.records[r.parent].particle]), ld(out[r.particle]), ld(c.particles[r.particle].up));
        if (weight >= 1) {
            c.output[i] = store(f);
            continue;
        }
        // position and axis lengths lerped, rotation slerped from the animated frame to the simulated one
        float u = 1 - weight;
        XMVECTOR pos = anim.r[3] * u + f.r[3] * weight;
        XMVECTOR len_a = XMVectorSet(XMVectorGetX(XMVector3Length(anim.r[0])), XMVectorGetX(XMVector3Length(anim.r[1])),
                                     XMVectorGetX(XMVector3Length(anim.r[2])), 0);
        XMVECTOR len_f = XMVectorSet(XMVectorGetX(XMVector3Length(f.r[0])), XMVectorGetX(XMVector3Length(f.r[1])),
                                     XMVectorGetX(XMVector3Length(f.r[2])), 0);
        XMVECTOR scale = len_a * u + len_f * weight;
        XMVECTOR q = XMQuaternionSlerp(XMQuaternionNormalize(XMQuaternionRotationMatrix(anim)),
                                       XMQuaternionNormalize(XMQuaternionRotationMatrix(f)), weight);
        XMMATRIX m = XMMatrixScalingFromVector(scale) * XMMatrixRotationQuaternion(q);
        m.r[3] = XMVectorSetW(pos, 1);
        c.output[i] = store(m);
    }
    c.has_output = true;
    c.prev_root = c.root_now;
}

// 140073490 / 14007f670: springs on every edge, always 10 substeps, sequential collisions (no averaging),
// normals from the triangles as up vectors (cloth), the pull back to the bind shape by a fixed fraction with
// a rotation slerp
void Physics::simulate_cloth(Chain& c, bool after_reset) {
    const float dt = 1.0f;     // param +0x220
    const float shape = 1.0f;  // param +0x228
    const XMMATRIX root = load(c.root_now);
    auto particle = [&](uint32_t record) -> Particle& { return c.particles[c.records[record].particle]; };
    const uint32_t count = uint32_t(c.records.size()), fixed = c.fixed;

    const std::vector<const Collider*> nearest = nearest_colliders(c, MAX_CLOTH_COLLIDERS);
    for (uint32_t i = 0; i < fixed; ++i) {
        Particle& p = particle(i);
        p.extra = st((load(p.anim).r[3] - ld(p.pos)) / dt);
    }
    if (!after_reset) {
        XMFLOAT4X4 m = store(XMMatrixInverse(nullptr, load(c.prev_root)) * root);
        XMVECTOR w = XMVectorSet(m._23, m._31, m._12, 0);
        XMVECTOR moved = root.r[3] - load(c.prev_root).r[3];
        for (uint32_t i = fixed; i < count; ++i) {
            Particle& p = particle(i);
            XMVECTOR d = ld(p.pos) - root.r[3];
            XMVECTOR e = XMVector3Cross(w, XMVector3Cross(w, d));
            p.extra = st((moved * ld(c.translation_follow) - e * ld(c.rotation_follow)) / dt);
        }
    }

    const XMVECTOR gravity_term = XMLoadFloat3(&gravity) * ld(c.gravity);
    const XMVECTOR wind_v = XMLoadFloat3(&wind);
    const float wind2 = dot3(wind_v, wind_v);
    const float h = dt * 0.1f;  // ced5c
    // cloth only (140097f90, 140069e40); the ribbon solver 14007f670 tests every collider
    auto skip = [&](const Collider* col) { return c.type == CHAIN_CLOTH && col->flag_d7 && col->flag_d4; };
    for (uint32_t step = 0; step < 10; ++step) {
        const uint32_t slot = after_reset ? 9 : step;  // the reset variant tests the colliders' last substep
        for (uint32_t i = 0; i < fixed; ++i) {
            Particle& p = particle(i);
            p.pos = st(ld(p.extra) * h + ld(p.pos));
        }
        for (uint32_t i = fixed; i < count; ++i) {
            Particle& p = particle(i);
            XMVECTOR acc = gravity_term;
            // wind by the squared sine of its angle to the segment towards the parent (after a reset: plain)
            XMVECTOR d = ld(particle(c.records[i].parent).pos) - ld(p.pos);
            float d2 = dot3(d, d);
            if (after_reset) {
                acc += wind_v * ld(c.wind);
            } else if (wind2 > 1e-5f && d2 > 1e-5f) {  // cf020
                XMVECTOR cr = XMVector3Cross(wind_v, d);
                acc += wind_v * ld(c.wind) * (dot3(cr, cr) / (d2 * wind2));
            }
            acc -= ld(p.vel) * dt * ld(c.records[i].damping);
            p.acc = st(acc);
        }
        // springs: (closing speed + stretch x stiffness) along the edge, stiffness +0x40 once any rest
        // component is reached, else +0x30; shared between the ends by +0x10 / +0x20
        for (const Edge& e : c.edges) {
            Particle &a = c.particles[e.particle_a], &b = c.particles[e.particle_b];
            XMVECTOR diff = ld(a.pos) - ld(b.pos);
            float len = std::sqrt(dot3(diff, diff));
            if (!(len > 1e-5f))
                continue;
            XMVECTOR n = diff / len;
            float vn = dot3(n, ld(a.vel) - ld(b.vel));
            const XMFLOAT4& r = e.rest;
            bool stretched = r.x <= len || r.y <= len || r.z <= len || r.w <= len;
            XMVECTOR k = ld(stretched ? e.stretch : e.compress);
            XMVECTOR f = n * (XMVectorReplicate(vn) + (XMVectorReplicate(len) - ld(r)) * k);
            a.acc = st(ld(a.acc) - f * ld(e.share_a));
            b.acc = st(ld(b.acc) + f * ld(e.share_b));
        }
        for (uint32_t i = fixed; i < count; ++i) {
            Particle& p = particle(i);
            XMVECTOR vel = ld(p.acc) * h + ld(p.vel);
            p.vel = st(vel);
            p.pos = st(ld(p.extra) * h + (vel * h + ld(p.pos)));
        }
        for (uint16_t ei : c.collision_edges) {
            const Edge& e = c.edges[ei];
            Particle &a = c.particles[e.particle_a], &b = c.particles[e.particle_b];
            for (const Collider* col : nearest)
                if (!skip(col))
                    segment_test(*col, a, b, c.records[e.record_a], c.records[e.record_b], slot);
        }
        for (uint16_t ri : c.point_nodes) {
            Particle& p = particle(ri);
            for (const Collider* col : nearest)
                if (!skip(col))
                    point_test(*col, p, c.records[ri], slot);
        }
    }

    // length limit once either end moves at least param +0x30
    const XMFLOAT4& s = stretch_speed;
    auto fast = [&](const Particle& p) {
        float v = std::sqrt(dot3(ld(p.vel), ld(p.vel)));
        return s.x <= v || s.y <= v || s.z <= v || s.w <= v;
    };
    for (uint16_t ei : c.distance_edges) {
        const Edge& e = c.edges[ei];
        Particle &a = c.particles[e.particle_a], &b = c.particles[e.particle_b];
        if (fast(a) || fast(b))
            limit_length(a.pos, b.pos, e.rest);
    }

    if (!c.triangles.empty()) {
        for (auto& p : c.particles)
            p.up = XMFLOAT4(0, 0, 0, 0);
        for (size_t t = 0; t + 2 < c.triangles.size(); t += 3) {
            Particle &p0 = c.particles[c.triangles[t]], &p1 = c.particles[c.triangles[t + 1]],
                     &p2 = c.particles[c.triangles[t + 2]];
            XMVECTOR n = xyz(normalize3(XMVector3Cross(ld(p1.pos) - ld(p0.pos), ld(p2.pos) - ld(p0.pos))));
            for (Particle* p : {&p0, &p1, &p2})
                p->up = st(ld(p->up) + n);
        }
    }

    for (uint32_t i = fixed; i < count; ++i) {
        const Record& r = c.records[i];
        float t = shape * dt * r.shape, turn = r.turn * dt;
        Particle& p = particle(i);
        const Record& pr = c.records[r.parent];
        Particle& parent = c.particles[pr.particle];
        XMMATRIX now = frame_of(ld(parent.pos), ld(p.pos), ld(p.up));
        XMMATRIX f = r.parent < fixed ? load(parent.anim)
                                      : frame_of(ld(c.particles[c.records[pr.parent].particle].pos), ld(parent.pos),
                                                 ld(parent.up));
        XMMATRIX target = load(r.bind) * f;
        XMVECTOR q = XMQuaternionSlerp(XMQuaternionRotationMatrix(now), XMQuaternionRotationMatrix(target), turn);
        p.up = st(XMMatrixRotationQuaternion(q).r[2]);
        p.pos = st(ld(p.pos) * (1 - t) + target.r[3] * t);
    }
}

void Physics::step(std::vector<Part>& parts, int steps) {
    for (auto& c : chains_) {
        const Part& part = parts[size_t(c.part)];
        c.root_now = part.world[c.root];
        for (auto& r : c.records)
            c.particles[r.particle].anim = part.world[r.bone];
        for (size_t k = 0; k < c.skin_bones.size(); ++k)
            c.skin_world[k] = part.world[c.skin_bones[k]];
    }
    for (int i = 0; i < steps; ++i) {
        for (auto& col : colliders_)
            update_collider(col, parts);
        for (auto& c : chains_)
            c.type == CHAIN_HAIR ? step_chain(c) : step_cloth(c);
    }
    apply(parts);
}

void Physics::apply(std::vector<Part>& parts) const {
    for (auto& c : chains_) {
        if (!c.has_output)
            continue;
        Part& part = parts[size_t(c.part)];
        for (size_t i = c.fixed; i < c.records.size(); ++i)
            part.world[c.records[i].bone] = c.output[i];
    }
}
