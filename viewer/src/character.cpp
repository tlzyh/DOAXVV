#include "character.h"

#include <stb_image.h>

#include "json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace DirectX;

namespace {

XMMATRIX load(const XMFLOAT4X4& m) { return XMLoadFloat4x4(&m); }

XMFLOAT4X4 store(FXMMATRIX m) {
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, m);
    return out;
}

XMVECTOR euler_xyz(float x, float y, float z) {
    // rotate about x, then y, then z (v * Rx * Ry * Rz), as the game and export_gltf.py do
    XMVECTOR qx = XMQuaternionRotationAxis(XMVectorSet(1, 0, 0, 0), x);
    XMVECTOR qy = XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 0), y);
    XMVECTOR qz = XMQuaternionRotationAxis(XMVectorSet(0, 0, 1, 0), z);
    return XMQuaternionMultiply(XMQuaternionMultiply(qx, qy), qz);
}

bool ends_with(const std::string& text, const char* suffix) {
    size_t n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

// model leg length / motion leg length, from frame 0 (export_gltf.py leg_ratio); the model's bones are
// measured in its rest pose with the body scale, which shortens the legs
float leg_ratio(const GltfModel& model, const MotionBank& bank, const MotionClip& clip,
                const std::vector<XMFLOAT4X4>& rest_world) {
    float model_len = 0, motion_len = 0;
    for (size_t i = 0; i < bank.names.size(); ++i) {
        const std::string& name = bank.names[i];
        if (!ends_with(name, "_LeftUpLeg") && !ends_with(name, "_LeftLeg") && !ends_with(name, "_LeftFoot"))
            continue;
        int node = model.find_node(name);
        int parent = node < 0 ? -1 : model.nodes[node].parent;
        if (parent < 0)
            continue;
        const XMFLOAT4X4 &a = rest_world[node], &b = rest_world[parent];
        float dx = a._41 - b._41, dy = a._42 - b._42, dz = a._43 - b._43;
        model_len += std::sqrt(dx * dx + dy * dy + dz * dz);
        float ch[9];
        clip.sample(uint32_t(i), 0, ch);
        motion_len += std::sqrt(ch[0] * ch[0] + ch[1] * ch[1] + ch[2] * ch[2]);
    }
    return motion_len > 0 && model_len > 0 ? model_len / motion_len : 1.0f;
}

// meshes that are not plain color passes: shadow / depth proxies (zdmodel has no normals),
// and those the game switches on by state: sweat overlays, face paint, torn clothing
bool hidden_by_default(std::string mesh) {
    std::transform(mesh.begin(), mesh.end(), mesh.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return mesh.find("SHADOW") != std::string::npos || mesh.find("ZDMODEL") != std::string::npos ||
           mesh.find("SWEAT") != std::string::npos || mesh.find("FACE_PAINT") != std::string::npos ||
           mesh.find("_Z_BREAK") != std::string::npos || ends_with(mesh, "_BRK");
}

// chr_data scale body part numbers. Limbs use the right side's MOT number for both sides (checked on the
// misaki capture for hands, upper legs and shoulders; 13 / 14 follow the same pattern). 21 / 22 are equal
// for every character, 23 / 24 (1.0 or 1.01) are not placed yet.
const std::map<int, std::vector<const char*>>& body_parts() {
    static const std::map<int, std::vector<const char*>> parts = {
        {0, {"MOT00_Hips"}},
        {2, {"MOT02_Chest"}},
        {11, {"MOT11_RightHand", "MOT05_LeftHand"}},
        {12, {"MOT12_RightUpLeg", "MOT06_LeftUpLeg"}},
        {13, {"MOT13_RightLeg", "MOT07_LeftLeg"}},
        {14, {"MOT14_RightArm", "MOT08_LeftArm"}},
        {16, {"MOT16_Waist"}},
        {19, {"MOT19_RightShoulder", "MOT17_LeftShoulder"}},
        {21, {"OPT_Breast_Left_base"}},
        {22, {"OPT_Breast_Right_base"}},
    };
    return parts;
}

// physics chain bones: the game sets their world matrices from the simulation, without the body scale;
// the *00 roots keep it
bool physics_bone(const std::string& name) {
    return name.rfind("OPT_ywrk_", 0) == 0 && !ends_with(name, "00");
}

// key of a cpf parameter: FNV-1 of its name (exe FUN_14266ad20, names in table 0x143aaaaf0)
constexpr uint32_t key_hash(const char* name) {
    uint32_t h = 0x811c9dc5;
    for (; *name; ++name)
        h = (h * 0x1000193) ^ uint32_t(int(*name));
    return h;
}

// <glb>.cpf (tools\cpf.py): nodecp has one customp per node; customp entries are (u32 type, value)
// (1 int, 2 float, 3 inline string), found through +0x28, a table of (key hash, entry index)
struct Cpf {
    const std::vector<uint8_t>& data;
    uint32_t u32(size_t o) const {
        uint32_t v = 0;
        if (o + 4 <= data.size())
            std::memcpy(&v, data.data() + o, 4);
        return v;
    }
    // entry of customp cp with that key and type, or 0
    size_t find(size_t cp, uint32_t key, uint32_t type) const {
        uint32_t n = u32(cp + 0x14), entries = u32(cp + 0x20), keys = u32(cp + 0x28);
        for (uint32_t k = 0; k < n; ++k)
            if (u32(cp + keys + 8 * k) == key) {
                size_t e = cp + u32(cp + entries + 4 * u32(cp + keys + 8 * k + 4));
                return u32(e) == type ? e : 0;
            }
        return 0;
    }
    std::string text(size_t e) const {
        std::string s;
        for (size_t o = e + 4; o < data.size() && data[o]; ++o)
            s += char(data[o]);
        return s;
    }
};

// the game's FUN_141f47df0 / 141f48440: assist bones whose base and sub are both motion bones (index < 21)
// in node order, then the others (driven by assist bones) in reverse node order
void read_assist(Part& part) {
    part.assist.clear();
    if (part.cpf.size() < 0x40)
        return;
    const GltfModel& model = *part.model;
    Cpf c{part.cpf};
    size_t nodecp = c.u32(c.u32(0x20));
    uint32_t count = c.u32(nodecp + 0x14), table = c.u32(nodecp + 0x20);
    // node index, or the named node when the name is set and found
    auto node_of = [&](size_t cp, uint32_t key, uint32_t name_key) {
        int node = -1;
        if (size_t e = c.find(cp, key, 1))
            node = int(c.u32(e + 4));
        if (size_t e = c.find(cp, name_key, 3)) {
            std::string name = c.text(e);
            int named = name.empty() ? -1 : model.find_node(name);
            if (named >= 0)
                node = named;
        }
        return node;
    };
    std::vector<AssistBone> front, back;
    for (uint32_t i = 0; i < count && i < model.nodes.size(); ++i) {
        uint32_t rel = c.u32(nodecp + table + 4 * i);
        if (!rel)
            continue;
        size_t cp = nodecp + rel;
        AssistBone a;
        a.node = int(i);
        a.base = node_of(cp, key_hash("ASSIST_BONE_BASE_NODE"), key_hash("ASSIST_BONE_BASE_NODE_NAME"));
        a.sub = node_of(cp, key_hash("ASSIST_BONE_SUB_NODE"), key_hash("ASSIST_BONE_SUB_NODE_NAME"));
        size_t percent = c.find(cp, key_hash("ASSIST_BONE_PERCENT"), 2);
        size_t type = c.find(cp, key_hash("ASSIST_BONE_TYPE"), 1);
        if (a.base < 0 || a.sub < 0 || !percent || !type || a.base >= int(model.nodes.size()) ||
            a.sub >= int(model.nodes.size()))
            continue;
        std::memcpy(&a.percent, part.cpf.data() + percent + 4, 4);
        a.type = int(c.u32(type + 4));
        size_t trans_percent = c.find(cp, key_hash("ASSIST_BONE_TRANS_PERCENT"), 2);
        size_t trans_use = c.find(cp, key_hash("ASSIST_BONE_TRANS_USE"), 1);
        if (trans_percent && trans_use) {
            std::memcpy(&a.trans_percent, part.cpf.data() + trans_percent + 4, 4);
            a.trans_use = int(c.u32(trans_use + 4) & 0xffff);
        }
        (a.base < 0x15 && a.sub < 0x15 ? front : back).push_back(a);
    }
    part.assist = std::move(front);
    part.assist.insert(part.assist.end(), back.rbegin(), back.rend());

    const char* twist[2][2] = {{"OPT_AS_L_ArmTwist_A", "OPT_AS_L_ArmTwist_B"},
                               {"OPT_AS_R_ArmTwist_A", "OPT_AS_R_ArmTwist_B"}};
    for (int side = 0; side < 2; ++side)
        for (int k = 0; k < 2; ++k) {
            int node = model.find_node(twist[side][k]);
            part.arm_twist[side][k] = node;
            part.twist_scale[side][k] = 0;
            uint32_t rel = node >= 0 && uint32_t(node) < count ? c.u32(nodecp + table + 4 * node) : 0;
            if (size_t e = rel ? c.find(nodecp + rel, key_hash("ASSIST_BONE_TWSIT_SCL"), 2) : 0)
                std::memcpy(&part.twist_scale[side][k], part.cpf.data() + e + 4, 4);
        }
}

XMVECTOR row_lengths(const XMFLOAT4X4& m) {
    return XMVectorSet(std::sqrt(m._11 * m._11 + m._12 * m._12 + m._13 * m._13),
                       std::sqrt(m._21 * m._21 + m._22 * m._22 + m._23 * m._23),
                       std::sqrt(m._31 * m._31 + m._32 * m._32 + m._33 * m._33), 1);
}

// rotation of a world matrix without its scale
XMVECTOR unscaled_rotation(const XMFLOAT4X4& m) {
    XMVECTOR s = row_lengths(m);
    XMMATRIX r = XMMatrixScalingFromVector(XMVectorReciprocal(s)) * load(m);
    return XMQuaternionNormalize(XMQuaternionRotationMatrix(r));
}

// rotation taking unit vector from onto unit vector to (exe FUN_1400cef90)
XMVECTOR arc(FXMVECTOR from, FXMVECTOR to) {
    float d = XMVectorGetX(XMVector3Dot(from, to));
    if (d < -0.99999f) {
        XMVECTOR axis = XMVector3Cross(from, XMVectorSet(1, 0, 0, 0));
        if (XMVectorGetX(XMVector3LengthSq(axis)) < 1e-6f)
            axis = XMVector3Cross(from, XMVectorSet(0, 1, 0, 0));
        return XMQuaternionRotationAxis(XMVector3Normalize(axis), XM_PI);
    }
    XMVECTOR c = XMVector3Cross(from, to);
    return XMQuaternionNormalize(XMVectorSetW(c, 1 + d));
}

// out/catalog/color_sets.json: ColorLis palettes, two or more per costume. Loaded once.
std::vector<ColorSet> color_sets_for(const std::filesystem::path& out_dir, const std::string& glb) {
    static std::map<std::string, std::vector<ColorSet>> table;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::ifstream in(out_dir / "catalog" / "color_sets.json", std::ios::binary);
        std::stringstream buffer;
        buffer << in.rdbuf();
        std::string text = buffer.str();
        if (!text.empty()) {
            Json root = Json::parse(text.c_str());
            for (auto& [path, sets] : root.fields) {
                for (auto& set : sets.items) {
                    ColorSet cs;
                    cs.name = set["name"].text;
                    for (auto& row : set["add"].items) {
                        if (row.items.size() < 4)
                            continue;
                        cs.add[row[0].as_int()] = {row[1].as_float(), row[2].as_float(), row[3].as_float(), 1};
                    }
                    if (!cs.add.empty())
                        table[path].push_back(std::move(cs));
                }
            }
        }
    }
    auto it = table.find(glb);
    return it == table.end() ? std::vector<ColorSet>{} : it->second;
}

// x of the game's euler decomposition (exe FUN_141f5ca50)
float euler_x(const XMFLOAT4X4& m) {
    if (std::fabs(m._13) >= 0.9999f)
        return std::atan2(-m._32, m._22);
    return std::atan2(m._23, m._33);
}

}  // namespace

// The game's FUN_141f4ec80, after the hierarchy and before the physics: each assist bone's world rotation is
// slerp(base, sub', percent) of the unscaled base and sub rotations, where sub' is sub turned so that its
// axis <type> lies on base's (type 3: sub itself), so 0 / 1 / 2 pass on only the twist about that axis.
// The bone keeps its own scale and its translation from the hierarchy. Bones below it are not updated.
void Character::assist_bones(Part& part) {
    for (const AssistBone& a : part.assist) {
        XMFLOAT4X4& w = part.world[a.node];
        XMVECTOR scale = row_lengths(w);
        XMVECTOR qa = unscaled_rotation(part.world[a.base]), qb = unscaled_rotation(part.world[a.sub]);
        XMVECTOR q;
        if (a.type == 3) {
            q = XMQuaternionSlerp(qa, qb, a.percent);
        } else {
            int axis = std::clamp(a.type, 0, 2);
            XMVECTOR e = XMVectorSet(axis == 0, axis == 1, axis == 2, 0);
            XMVECTOR to = XMVector3Normalize(XMVector3Rotate(e, qa));
            XMVECTOR from = XMVector3Normalize(XMVector3Rotate(e, qb));
            q = XMQuaternionSlerp(qa, XMQuaternionMultiply(qb, arc(from, to)), a.percent);
        }
        XMVECTOR t = XMVectorSet(w._41, w._42, w._43, 1);
        if (a.trans_use) {
            const XMFLOAT4X4 &b = part.world[a.base], &s = part.world[a.sub];
            t = XMVectorLerp(XMVectorSet(b._41, b._42, b._43, 1), XMVectorSet(s._41, s._42, s._43, 1),
                             a.trans_percent);
        }
        w = store(XMMatrixScalingFromVector(scale) * XMMatrixRotationQuaternion(XMQuaternionNormalize(q)) *
                  XMMatrixTranslationFromVector(t));
    }
    // arm twist bones grow across (y, z) by |twist of the upper arm relative to ArmTwist_A| * TWSIT_SCL
    const int arm[2] = {8, 14};  // MOT08_LeftArm, MOT14_RightArm
    for (int side = 0; side < 2; ++side) {
        int a = part.arm_twist[side][0];
        if (a < 0 || arm[side] >= int(part.world.size()) ||
            (part.twist_scale[side][0] == 0 && part.twist_scale[side][1] == 0))
            continue;
        XMFLOAT4X4 rel = store(load(part.world[arm[side]]) * XMMatrixInverse(nullptr, load(part.world[a])));
        float x = std::fabs(euler_x(rel));
        for (int k = 0; k < 2; ++k) {
            int node = part.arm_twist[side][k];
            if (node < 0)
                continue;
            float s = 1 + x * part.twist_scale[side][k];
            part.world[node] = store(XMMatrixScaling(1, s, s) * load(part.world[node]));
        }
    }
}

void apply_swimsuit(Part& part, bool slip) {
    bool on = slip && part.has_swimsuit_slip;
    for (int p : part.swim_off)
        if (p >= 0 && p < int(part.hidden.size()))
            part.hidden[p] = on;
    for (int p : part.swim_on)
        if (p >= 0 && p < int(part.hidden.size()))
            part.hidden[p] = !on;
}

// MeshNode +0x08 is the owner node. glb extras.owner_node carries it. Older glbs only match the name.
void prims_of_node(const GltfModel& model, int node, std::vector<int>& into) {
    const std::string& name = model.nodes[size_t(node)].name;
    for (size_t p = 0; p < model.primitives.size(); ++p) {
        int mesh = model.primitives[p].mesh;
        int owner = mesh >= 0 && mesh < int(model.mesh_owner.size()) ? model.mesh_owner[size_t(mesh)] : -1;
        if (owner == node || (owner < 0 && model.mesh_names[size_t(mesh)] == name))
            into.push_back(int(p));
    }
}

// FUN_141f487a0 writes the same visibility onto the node and every descendant. A child's own integer
// does not open another group.
void add_disp_tree(const GltfModel& model, int node, std::vector<int>& into) {
    if (node < 0 || node >= int(model.nodes.size()))
        return;
    prims_of_node(model, node, into);
    for (int child : model.nodes[node].children)
        add_disp_tree(model, child, into);
}

bool under_disp(const GltfModel& model, int node, const std::vector<int>& value) {
    for (int p = model.nodes[node].parent; p >= 0; p = model.nodes[p].parent)
        if (p < int(value.size()) && value[p] >= 0)
            return true;
    return false;
}

// FUN_141f485d0: COS_BREAK_DISP_TYPE 0 is shown at state 0 and hidden at state 1; 1 is the reverse.
// Other values are left alone. A costume with no break integer uses COS_BURST_DISP_TYPE the same way
// (FUN_141f489e0). The checkbox exists only when some node is 1.
void read_swimsuit(Part& part) {
    part.swim_off.clear();
    part.swim_on.clear();
    part.swim_hide.clear();
    part.has_swimsuit_slip = false;
    if (part.cpf.size() < 0x40)
        return;
    const GltfModel& model = *part.model;
    Cpf c{part.cpf};
    size_t nodecp = c.u32(c.u32(0x20));
    uint32_t count = c.u32(nodecp + 0x14), table = c.u32(nodecp + 0x20);
    std::vector<int> brk(model.nodes.size(), -1), burst(model.nodes.size(), -1);
    bool any_break = false;
    for (uint32_t i = 0; i < count && i < model.nodes.size(); ++i) {
        uint32_t rel = c.u32(nodecp + table + 4 * i);
        if (!rel)
            continue;
        size_t cp = nodecp + rel;
        if (size_t e = c.find(cp, key_hash("COS_BREAK_DISP_TYPE"), 1)) {
            brk[i] = int(c.u32(e + 4));
            any_break = true;
        }
        if (size_t e = c.find(cp, key_hash("COS_BURST_DISP_TYPE"), 1))
            burst[i] = int(c.u32(e + 4));
    }
    const std::vector<int>& value = any_break ? brk : burst;
    for (int i = 0; i < int(value.size()); ++i) {
        if (value[i] < 0 || under_disp(model, i, value))
            continue;
        if (value[i] == 0)
            add_disp_tree(model, i, part.swim_off);
        else if (value[i] == 1)
            add_disp_tree(model, i, part.swim_on);
    }
    part.has_swimsuit_slip = !part.swim_on.empty();
}

void show_variant(Part& part, int index) {
    part.variant = index;
    for (size_t p = 0; p < part.model->primitives.size(); ++p)
        for (int v = 0; v < int(part.variants.size()); ++v)
            if (part.model->primitives[p].mesh == part.variants[v])
                part.hidden[p] = v != index;
}

const Texture* base_override(const Part& part, int material) {
    return part.body_base && material >= 0 && material < int(part.body_skin.size()) && part.body_skin[material]
               ? part.body_base.get()
               : nullptr;
}

void Character::set_body_base(const std::filesystem::path& png, const std::string& layout, Renderer& renderer) {
    body_base_.reset();
    body_layout_ = layout;
    int w = 0, h = 0, n = 0;
    std::u8string utf8 = png.u8string();
    if (!png.empty())
        if (unsigned char* pixels = stbi_load(reinterpret_cast<const char*>(utf8.c_str()), &w, &h, &n, 4)) {
            body_base_ = renderer.create_texture(pixels, w, h);
            stbi_image_free(pixels);
        }
    if (Part* costume = part(PartRole::Costume))
        apply_body_base(*costume);
}

// costume prefixes: KAS_ and MAR_ bodies share one UV layout, HON_ has its own
void Character::apply_body_base(Part& part) const {
    std::string prefix = std::filesystem::path(reinterpret_cast<const char8_t*>(part.glb.c_str())).filename().string();
    prefix = prefix.substr(0, prefix.find('_'));
    std::string layout = prefix == "KAS" || prefix == "MAR" ? "KAS" : prefix == "HON" ? "HON" : "";
    part.body_base = !layout.empty() && layout == body_layout_ ? body_base_ : nullptr;
    part.body_skin.assign(part.model->materials.size(), 0);
    for (int m = 0; m < int(part.body_skin.size()); ++m)
        part.body_skin[m] = part.model->body_skin(m);
}

Part* Character::part(PartRole role) {
    for (auto& p : parts_)
        if (p.role == role)
            return &p;
    return nullptr;
}

bool Character::set_part(PartRole role, const std::string& glb, const std::filesystem::path& out_dir,
                         Renderer& renderer, std::string& error) {
    physics_stale_ = true;
    parts_.erase(std::remove_if(parts_.begin(), parts_.end(), [&](const Part& p) { return p.role == role; }),
                 parts_.end());
    if (glb.empty())
        return true;
    auto path = out_dir / std::filesystem::path(reinterpret_cast<const char8_t*>(glb.c_str()));
    std::shared_ptr<GltfModel> model = model_cache_[path].lock();
    if (!model) {
        model = std::make_shared<GltfModel>();
        if (!model->load(path, renderer, error))
            return false;
        model_cache_[path] = model;
    }
    Part part;
    part.role = role;
    part.glb = glb;
    part.model = model;
    part.color_sets = color_sets_for(out_dir, glb);
    part.color_set = -1;
    part.hidden.assign(model->primitives.size(), 0);
    // untextured submeshes (no UVs either) are shadow / collision proxies the game draws only into depth:
    // every face's shadow model, not always named so (NYO_face_00 WGT_face1), AZS_hair_00 *cs_backhair_mm,
    // small pieces inside costume objects
    for (size_t i = 0; i < model->primitives.size(); ++i) {
        const ModelPrimitive& prim = model->primitives[i];
        part.hidden[i] = hidden_by_default(model->mesh_names[prim.mesh]) ||
                         (prim.material >= 0 && model->materials[prim.material].textures.empty());
    }
    // costumes with WGT_A / WGT_B (... WGT_F) carry several looks of the same pieces (KAS_KAS_bi_02_a: blue
    // with gloves, black with bare arms); the game picks one, the TMC has no flag for which
    for (int m = 0; m < int(model->mesh_names.size()); ++m) {
        const std::string& name = model->mesh_names[m];
        if (name.size() == 5 && name.compare(0, 4, "WGT_") == 0 && name[4] >= 'A' && name[4] <= 'Z')
            part.variants.push_back(m);
    }
    std::sort(part.variants.begin(), part.variants.end(),
              [&](int a, int b) { return model->mesh_names[a] < model->mesh_names[b]; });
    if (part.variants.size() > 1)
        show_variant(part, 0);
    else
        part.variants.clear();
    if (role == PartRole::Costume)
        apply_body_base(part);
    auto sidecar = [&](const char* extension, std::vector<uint8_t>& bytes) {
        std::filesystem::path file = path;
        file.replace_extension(extension);
        if (std::FILE* f = _wfopen(file.c_str(), L"rb")) {
            std::fseek(f, 0, SEEK_END);
            bytes.resize(size_t(std::max(0L, std::ftell(f))));
            std::fseek(f, 0, SEEK_SET);
            if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size())
                bytes.clear();
            std::fclose(f);
        }
    };
    sidecar(".acscls", part.acscls);
    sidecar(".ywrkcls", part.ywrkcls);
    sidecar(".ywrkprm", part.ywrkprm);
    sidecar(".cpf", part.cpf);
    read_assist(part);
    if (role == PartRole::Costume) {
        read_swimsuit(part);
        apply_swimsuit(part, swimsuit_slip_);
    }
    parts_.push_back(std::move(part));
    std::stable_sort(parts_.begin(), parts_.end(), [](const Part& a, const Part& b) { return a.role < b.role; });
    return true;
}

bool Character::set_motion(const std::vector<std::pair<std::string, std::string>>& banks,
                           const std::map<std::string, std::string>& motion_files,
                           const std::map<std::string, ClipKeys>& clip_keys, const std::filesystem::path& out_dir,
                           std::string& error) {
    banks_.clear();
    physics_.reset();
    bust_.reset();
    for (auto& [hash, kind] : banks) {
        auto it = motion_files.find(hash);
        if (it == motion_files.end()) {
            // "?" entries of a mot row are not char_dat files, so export_motion.py has nothing for them
            if (kind != "?")
                error = "motion " + hash.substr(0, 12) + " is not exported (run tools\\export_motion.py)";
            continue;
        }
        std::shared_ptr<MotionFile> file = motion_cache_[hash].lock();
        if (!file) {
            file = std::make_shared<MotionFile>();
            if (!file->load(out_dir / it->second, error))
                continue;
            motion_cache_[hash] = file;
        }
        auto keys = clip_keys.find(hash);
        size_t count = kind == "pose" ? std::min<size_t>(1, file->banks.size()) : file->banks.size();
        for (size_t b = 0; b < count; ++b) {
            BankKind k = file->banks[b].kind;
            if (k == BankKind::Body || k == BankKind::Hand || k == BankKind::Face || k == BankKind::Breast)
                banks_.push_back({hash, file, b, k,
                                  keys != clip_keys.end() && b < keys->second.size() ? &keys->second[b] : nullptr});
        }
    }
    return !banks_.empty();
}

std::vector<int> Character::clip_ids() const {
    if (banks_.empty())
        return {};
    auto body = std::find_if(banks_.begin(), banks_.end(), [](const LoadedBank& b) { return b.kind == BankKind::Body; });
    const LoadedBank& bank = body != banks_.end() ? *body : banks_.front();
    std::vector<int> ids;
    if (bank.keys && !bank.keys->empty()) {
        for (auto& [id, index] : *bank.keys)
            ids.push_back(int(id));
    } else {
        for (size_t i = 0; i < bank.file->banks[bank.bank].clip_offsets.size(); ++i)
            ids.push_back(int(i));
    }
    return ids;
}

int Character::clip_index(const LoadedBank& bank, int id) const {
    if (!bank.keys || bank.keys->empty())
        return id >= 0 && size_t(id) < bank.file->banks[bank.bank].clip_offsets.size() ? id : 0;
    auto it = bank.keys->find(uint32_t(id));
    if (it == bank.keys->end())
        it = bank.keys->find(0);
    return it != bank.keys->end() ? it->second : 0;
}

int Character::clip_frames(int id) const {
    int frames = 0;
    for (auto& b : banks_)
        if (const MotionClip* c = b.file->clip(b.bank, size_t(clip_index(b, id))))
            frames = std::max(frames, int(c->samples) - 1);
    return frames;
}

void Character::set_body_scale(const std::map<int, std::array<float, 3>>& rows) {
    body_scale_.clear();
    for (auto& [number, s] : rows) {
        auto it = body_parts().find(number);
        if (it == body_parts().end() || (s[0] == 1 && s[1] == 1 && s[2] == 1))
            continue;
        for (const char* name : it->second)
            body_scale_[name] = XMFLOAT3(s[0], s[1], s[2]);
    }
}

void Character::apply_bank(Part& part, const LoadedBank& loaded, size_t clip_index, float frame,
                           const std::vector<XMFLOAT4X4>& rest_world) {
    const MotionBank& bank = loaded.file->banks[loaded.bank];
    const MotionClip* clip = loaded.file->clip(loaded.bank, clip_index);
    if (!clip)
        return;
    const GltfModel& model = *part.model;
    float ratio = loaded.kind == BankKind::Body ? leg_ratio(model, bank, *clip, rest_world) : 1.0f;
    for (size_t i = 0; i < bank.names.size(); ++i) {
        int node = bank.names[i].empty() ? -1 : model.find_node(bank.names[i]);
        if (node < 0)
            continue;
        float ch[9];
        clip->sample(uint32_t(i), frame, ch);
        const XMFLOAT4X4& bind = model.nodes[node].local;
        XMVECTOR t;
        if (model.nodes[node].parent < 0)
            t = XMVectorSet(ch[0] * ratio, ch[1] * ratio, ch[2] * ratio, 1);
        else if (loaded.kind == BankKind::Face)
            t = XMVectorSet(ch[0], ch[1], ch[2], 1);  // expressions move face bones by translation
        else
            t = XMVectorSet(bind._41, bind._42, bind._43, 1);  // keep the model's own bone lengths
        XMMATRIX m = XMMatrixScaling(ch[6], ch[7], ch[8]) * XMMatrixRotationQuaternion(euler_xyz(ch[3], ch[4], ch[5])) *
                     XMMatrixTranslationFromVector(t);
        part.local[node] = store(m);
    }
}

// The game's body scale (checked on the misaki capture palettes): a bone's scale is its own chr_data scale
// times its parent's, per axis; the skin matrix scales in the bone's bind axes before the unscaled pose,
// and the parent's scale only shortens the child's offset. Chaining scaled locals instead would shear the
// neck ring of the body against the face as soon as the neck turns.
void Character::forward(Part& part, const std::vector<int>& root_override, const Part* source,
                        bool body_scale) {
    const auto& nodes = part.model->nodes;
    part.world.resize(nodes.size());
    part.scale.assign(nodes.size(), XMFLOAT3(1, 1, 1));
    std::vector<int> stack;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].parent < 0)
            stack.push_back(int(i));
    while (!stack.empty()) {
        int i = stack.back();
        stack.pop_back();
        const ModelNode& n = nodes[i];
        if (n.parent < 0) {
            // faces and hair hang on the costume's bone without its body scale (unit scale in the capture)
            part.world[i] = source && root_override[i] >= 0 ? source->world[root_override[i]] : part.local[i];
        } else {
            XMFLOAT4X4 local = part.local[i];
            const XMFLOAT3& ps = part.scale[n.parent];
            local._41 *= ps.x;
            local._42 *= ps.y;
            local._43 *= ps.z;
            part.world[i] = store(load(local) * load(part.world[n.parent]));
        }
        if (body_scale && !physics_bone(n.name)) {
            XMFLOAT3 s = n.parent < 0 ? XMFLOAT3(1, 1, 1) : part.scale[n.parent];
            auto it = body_scale_.find(n.name);
            if (it != body_scale_.end())
                s = XMFLOAT3(s.x * it->second.x, s.y * it->second.y, s.z * it->second.z);
            part.scale[i] = s;
        }
        for (int c : n.children)
            stack.push_back(c);
    }
}

namespace {

// FUN_142616990: how far (yaw, pitch) may go before it leaves the ChrEyeMoveParameters polygon.
// yaw/pitch are the local-space angles; side mirrors the right eye's limit (the function's last argument).
float eye_limit(const std::vector<float>& p, float yaw, float pitch, bool side) {
    if (p.size() < 16)
        return 1;
    auto at = [&](int byte_off, float& x, float& y) {
        int i = byte_off / 4;
        x = p[size_t(i)];
        y = p[size_t(i + 1)];
    };
    auto pair = [&](int index, float& x, float& y) {
        x = p[size_t(index * 2)];
        y = p[size_t(index * 2 + 1)];
    };
    float scale = 1;
    int r8 = 0, r9 = 2;
    for (int iter = 0; iter < 2; ++iter) {
        const int a_off[4] = {iter * 0x20 + 0x00, iter * 0x20 + 0x08, iter * 0x20 + 0x10,
                              iter * 0x20 + 0x18};
        const int skip[4] = {7, 6, 5, 4};
        const int alt[4] = {r9 - 1, r9, r9 + 1, r9 + 2};
        for (int e = 0; e < 4; ++e) {
            int b = r8 == skip[e] ? 0 : alt[e];
            if (b < 0 || size_t(b * 2 + 1) >= p.size() || size_t(a_off[e] / 4 + 1) >= p.size())
                continue;
            float ax, ay, bx, by;
            at(a_off[e], ax, ay);
            pair(b, bx, by);
            float dx = ax - bx, dy = ay - by;
            if (side) {
                dy = -dy;
                ay = -ay;
            }
            float denom = dx * yaw - dy * pitch;
            if (denom == 0)
                continue;
            float t = (ay * dx - ax * dy) / denom;
            if (t > 0 && t < 1)
                scale = std::min(scale, t);
        }
        r8 += 4;
        r9 += 4;
    }
    return scale;
}

// local direction of the world vector in a row-vector bone matrix (rows are the axes)
void eye_local(const XMFLOAT4X4& m, XMVECTOR world_dir, float& x, float& y, float& z) {
    x = XMVectorGetX(XMVector3Dot(world_dir, XMVectorSet(m._11, m._12, m._13, 0)));
    y = XMVectorGetX(XMVector3Dot(world_dir, XMVectorSet(m._21, m._22, m._23, 0)));
    z = XMVectorGetX(XMVector3Dot(world_dir, XMVectorSet(m._31, m._32, m._33, 0)));
}

// Ry then Rx, the two matrices FUN_142616990 builds from sincos, applied as R * bone
// (140057660: translation stays, the rotation is in the bone's own axes).
XMFLOAT4X4 aim_eye(const XMFLOAT4X4& bone, float yaw, float pitch) {
    float cy = std::cos(yaw), sy = std::sin(yaw);
    float cx = std::cos(pitch), sx = std::sin(pitch);
    XMFLOAT4X4 ry(cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1);
    XMFLOAT4X4 rx(1, 0, 0, 0, 0, cx, sx, 0, 0, -sx, cx, 0, 0, 0, 0, 1);
    return store(load(rx) * (load(ry) * load(bone)));
}

// FUN_142423500 / FUN_142421cf0. Angle unit DAT_143324a50 = 32768/pi, so a short converts with /kLookScale.
// The record most slots of DAT_1439f69f0 point at (Misaki's slot 11 included): yaw ±11832, pitch ±5461,
// pitch bias 910, and the last two shorts 25, 25. (abs(yaw) * 25) >> 8 is an extra Z then X on the same
// matrix (FUN_142f02820, FUN_142f024e0). DAT_1434ced74 = 0.5 splits it: the neck takes the halfway
// slerp from the chest, the head takes the whole aim. The sample point is 0.12 up the head (the float
// at the table slot, +0xe24).
constexpr float kLookScale = 10430.378f;
constexpr float kYawLimit = 11832.f / kLookScale;
constexpr float kPitchLimit = 5461.f / kLookScale;
constexpr float kPitchBias = 910.f / kLookScale;
constexpr float kHeadLift = 0.12f;

float clampf(float v, float lo, float hi) { return std::max(lo, std::min(v, hi)); }

// The three in-place rotations, as matrices: Y (142f02680), X (142f024e0), Z (142f02820).
XMMATRIX rot_y(float a) {
    float c = std::cos(a), s = std::sin(a);
    return load(XMFLOAT4X4(c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1));
}
XMMATRIX rot_x(float a) {
    float c = std::cos(a), s = std::sin(a);
    return load(XMFLOAT4X4(1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1));
}
XMMATRIX rot_z(float a) {
    float c = std::cos(a), s = std::sin(a);
    return load(XMFLOAT4X4(c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1));
}

void set_rotation(XMFLOAT4X4& local, FXMVECTOR rotation) {
    XMVECTOR s, r, t;
    XMMatrixDecompose(&s, &r, &t, load(local));
    local = store(XMMatrixScalingFromVector(s) * XMMatrixRotationQuaternion(rotation) *
                  XMMatrixTranslationFromVector(t));
}

// FUN_142423500 with param_7 == 0. Deltas are 16-bit, so a jump from +65° to -65° comes back across the front.
// Positive pitch steps by >> 3, capped at 0x2d8. Yaw steps by / 24 (cap 0x16c) while it keeps its sign,
// and by >> 4 when it reverses. The two extra angles step by >> 2 (cap 0x2d8) and >> 1 (cap 0xb6).
int step_capped(unsigned delta, int shift, int cap) {
    int s = int(delta >> shift);
    return s > cap - 1 ? cap : s;
}

int step_pitch(short delta) {
    unsigned u = (unsigned short)delta;
    if (u < 0x8000)
        return step_capped(u, 3, 0x2d8);
    int i = int(u) - 0x10000;
    return (((i >> 31) & 7) + i) >> 3;
}

int step_yaw(short delta, short current) {
    unsigned d = (unsigned short)delta;
    if ((unsigned short)current < 0x8000) {
        if (d < 0x8000) {
            int s = int(d / 0x18);
            return s > 0x16b ? 0x16c : s;
        }
        int i = int(d) - 0x10000;
        return (((i >> 31) & 0xf) + i) >> 4;
    }
    if (d >= 0x8000)
        return (int(d) - 0x10000) / 0x18;
    return step_capped(d, 4, 0x2d8);
}

int step_share_z(short delta) {
    unsigned u = (unsigned short)delta;
    if (u < 0x8000)
        return step_capped(u, 2, 0x2d8);
    int i = int(u) - 0x10000;
    return (((i >> 31) & 3) + i) >> 2;
}

int step_share_x(short delta) {
    unsigned u = (unsigned short)delta;
    if (u < 0x8000) {
        int s = int(u >> 1);
        return s < 0xb6 ? s : 0xb6;
    }
    return (int(u) - 0x10000) / 2;
}

short advance(short current, int step) { return short(current + step); }

// FUN_142617a00's envelope. close +0x48c = 4, hold +0x490 = 3, and the open ramp
// uses the same 4: weight = t/4, then 1 through t = 7, then (11 - t)/4.
float blink_weight(bool active, float t) {
    if (!active)
        return 0;
    constexpr float kClose = 4.f;
    constexpr float kHold = 3.f;
    float w = 1.f;
    if (t < kClose)
        w = t / kClose;
    else if (t > kClose + kHold)
        w = (kClose * 2.f + kHold - t) / kClose;
    return std::max(0.f, std::min(1.f, w));
}

}  // namespace

void Character::forward_attached() {
    Part* costume = part(PartRole::Costume);
    for (auto& p : parts_) {
        if (&p == costume)
            continue;
        std::vector<int> override_of(p.model->nodes.size(), -1);
        if (costume) {
            for (size_t i = 0; i < p.model->nodes.size(); ++i) {
                int src = costume->model->find_node(p.model->nodes[i].name);
                if (src < 0)
                    continue;
                if (p.model->nodes[i].parent < 0) {
                    override_of[i] = src;
                } else {
                    XMVECTOR s, r, t, s2, r2, t2;
                    XMMatrixDecompose(&s, &r, &t, load(p.local[i]));
                    XMMatrixDecompose(&s2, &r2, &t2, load(costume->local[src]));
                    p.local[i] = store(XMMatrixScalingFromVector(s) * XMMatrixRotationQuaternion(r2) *
                                       XMMatrixTranslationFromVector(t));
                }
            }
        }
        forward(p, override_of, costume, false);
        assist_bones(p);
    }
}

void Character::look_at(float x, float y, float z, bool aim) {
    Part* costume = part(PartRole::Costume);
    bool driving = false;
    if (costume && !costume->world.empty()) {
        int neck = costume->model->find_node("MOT15_Neck");
        int head = costume->model->find_node("MOT01_Head");
        if (neck >= 0 && head >= 0) {
            int chest = costume->model->nodes[size_t(neck)].parent;
            const XMFLOAT4X4& cw = chest >= 0 ? costume->world[size_t(chest)] : costume->world[size_t(neck)];
            XMVECTOR cs, chest_q, ct, hs, head_q, ht;
            XMMatrixDecompose(&cs, &chest_q, &ct, load(cw));
            XMMatrixDecompose(&hs, &head_q, &ht, load(costume->world[size_t(head)]));
            short target_yaw = 0, target_pitch = 0, share_target = 0;
            if (aim) {
                // FUN_142f031d0: (0, +0xe24, 0) through the head matrix. Weight 1 uses this point, not the one a
                // unit forward.
                XMVECTOR sample =
                    XMVectorAdd(ht, XMVectorScale(XMVector3Rotate(XMVectorSet(0, 1, 0, 0), head_q), kHeadLift));
                XMVECTOR dir = XMVector3Normalize(XMVectorSubtract(XMVectorSet(x, y, z, 0), sample));
                if (XMVectorGetX(XMVector3LengthSq(dir)) > 0.5f) {
                    XMVECTOR local = XMVector3Rotate(dir, XMQuaternionInverse(chest_q));
                    float lx = XMVectorGetX(local), ly = XMVectorGetY(local), lz = XMVectorGetZ(local);
                    float yaw_r = clampf(std::atan2(lx, lz), -kYawLimit, kYawLimit);
                    float pitch_r = clampf(std::atan2(-ly, std::sqrt(lx * lx + lz * lz)) + kPitchBias, -kPitchLimit,
                                           kPitchLimit);
                    target_yaw = short(int(yaw_r * kLookScale));
                    target_pitch = short(int(pitch_r * kLookScale));
                    // (|desired yaw| * 25) >> 8, from the clamped target, then smoothed on its own
                    share_target = short((std::abs(int(target_yaw)) * 25) >> 8);
                    driving = true;
                }
            }
            look_pitch_ = advance(look_pitch_, step_pitch(short(target_pitch - look_pitch_)));
            look_yaw_ = advance(look_yaw_, step_yaw(short(target_yaw - look_yaw_), look_yaw_));
            look_share_z_ = advance(look_share_z_, step_share_z(short(share_target - look_share_z_)));
            look_share_x_ = advance(look_share_x_, step_share_x(short(share_target - look_share_x_)));
            // settled and not aiming: the pose owns the neck and head again
            if (driving || look_yaw_ || look_pitch_ || look_share_z_ || look_share_x_) {
                float yaw = look_yaw_ / kLookScale;
                float pitch = look_pitch_ / kLookScale;
                // identity, then Y, X, Z, X — each one left-multiplies, so the product is Rx Rz Rx Ry
                XMMATRIX look = rot_x(look_share_x_ / kLookScale) * rot_z(look_share_z_ / kLookScale) * rot_x(pitch) *
                                rot_y(yaw);
                XMVECTOR aim_q = XMQuaternionMultiply(XMQuaternionRotationMatrix(look), chest_q);
                XMVECTOR neck_q = XMQuaternionSlerp(chest_q, aim_q, 0.5f);
                set_rotation(costume->local[size_t(neck)], XMQuaternionMultiply(neck_q, XMQuaternionInverse(chest_q)));
                set_rotation(costume->local[size_t(head)], XMQuaternionMultiply(aim_q, XMQuaternionInverse(neck_q)));
                bool scaled = use_body_scale && !body_scale_.empty();
                forward(*costume, {}, nullptr, scaled);
                assist_bones(*costume);
                forward_attached();
            }
        }
    }
    // Pitches are taken before the eyes turn. The eyelid uses atan2(-y, hypot(x, z)) of that
    // same eye-local direction (FUN_142616e40), not the pitch after the limit polygon.
    float right_pitch = 0, left_pitch = 0;
    bool gaze = false;
    if (driving) {
        Part* face = part(PartRole::Face);
        if (face && !face->world.empty()) {
            int right = face->model->find_node("OPT_Face_r_eye");
            int left = face->model->find_node("OPT_Face_l_eye");
            if (right >= 0 && left >= 0) {
                auto toward = [&](int node, float& lx, float& ly, float& lz) {
                    const XMFLOAT4X4& m = face->world[size_t(node)];
                    XMVECTOR world_dir = XMVector3Normalize(XMVectorSet(x - m._41, y - m._42, z - m._43, 0));
                    eye_local(m, world_dir, lx, ly, lz);
                };
                float rx, ry, rz, lx, ly, lz;
                toward(right, rx, ry, rz);
                toward(left, lx, ly, lz);
                // both eyes are behind the target and would look opposite ways: both take the nearer one
                if (rz < 0 && lz < 0 && rx * lx < 0) {
                    if (std::fabs(rx) <= std::fabs(lx))
                        rx = lx, ry = ly, rz = lz;
                    else
                        lx = rx, ly = ry, lz = rz;
                }
                auto turn = [&](int node, float lx, float ly, float lz, bool side) {
                    float len = std::sqrt(lx * lx + ly * ly + lz * lz);
                    // The iris faces the bone's +Z. FUN_142616990's Ry (row2 = (sin, 0, cos)) carries +Z
                    // onto the target when the angle is atan2(x, z). atan2(z, x) is π/2 for a forward
                    // look, and the limit polygon then pins every forward look to the same ~27° glance.
                    float yaw = std::atan2(lx, lz);
                    float pitch = std::atan2(-ly, len);
                    float scale = eye_limit(eye_limits_, yaw, pitch, side);
                    if (scale > 0 && scale < 1) {
                        yaw *= scale;
                        pitch *= scale;
                    }
                    face->world[size_t(node)] = aim_eye(face->world[size_t(node)], yaw, pitch);
                };
                turn(right, rx, ry, rz, true);
                turn(left, lx, ly, lz, false);
                right_pitch = std::atan2(-ry, std::sqrt(rx * rx + rz * rz));
                left_pitch = std::atan2(-ly, std::sqrt(lx * lx + lz * lz));
                gaze = true;
            }
        }
    }
    close_eyelids(gaze, right_pitch, left_pitch);
}

void Character::set_eye_limits(std::vector<float> limits) {
    eye_limits_ = std::move(limits);
    // a new character starts where FUN_142617150 leaves the blink: one blink already finished
    blink_active_ = true;
    blink_phase_ = 11.f;
    blink_wait_ = 0;
    blink_clock_ = 0;
}

float Character::blink_unit() {
    // [0, 1), standing in for the game's global random stream (FUN_1400a0540)
    blink_rng_ ^= blink_rng_ << 13;
    blink_rng_ ^= blink_rng_ >> 17;
    blink_rng_ ^= blink_rng_ << 5;
    return (blink_rng_ >> 8) * (1.0f / 16777216.0f);
}

void Character::step_blink() {
    constexpr float kClose = 4.f;
    constexpr float kHold = 3.f;
    if (blink_active_) {
        blink_phase_ += 1.f;
        // t > close*2 + hold ends it. The next wait is 80 + int(u * 221), so 80..300 inclusive.
        if (blink_phase_ > kClose * 2.f + kHold) {
            blink_active_ = false;
            blink_phase_ = 0;
            blink_wait_ = float(80 + int(blink_unit() * 221.f));
        }
        return;
    }
    blink_wait_ -= 1.f;
    if (blink_wait_ <= 0.f) {
        blink_active_ = true;
        blink_phase_ = 0;
    }
}

void Character::set_blink(bool on) {
    blink_on_ = on;
    if (!on)
        return;
    blink_active_ = true;
    blink_phase_ = 11.f;
    blink_wait_ = 0;
    blink_clock_ = 0;
}

void Character::tick_blink(float dt, float fps) {
    if (!blink_on_ || !(fps > 0))
        return;
    blink_clock_ += dt;
    const float frame = 1.0f / fps;
    for (int n = 0; n < 30 && blink_clock_ >= frame; ++n) {
        blink_clock_ -= frame;
        step_blink();
    }
    if (blink_clock_ >= frame)
        blink_clock_ = 0;
}

void Character::close_eyelids(bool aim, float right_pitch, float left_pitch) {
    if (!blink_on_ || eye_limits_.size() < 20)
        return;
    Part* face = part(PartRole::Face);
    if (!face || face->world.empty())
        return;
    const float follow = eye_limits_[18];
    const float limit = eye_limits_[19];
    const float weight = blink_weight(blink_active_, blink_phase_);
    auto shut = [&](const char* name, float pitch) {
        int node = face->model->find_node(name);
        if (node < 0 || size_t(node) >= face->world.size())
            return;
        // The two matrices FUN_1400696b0 compares are still the same pose, so the current
        // angle is 0. Angle = max(weight * limit, downward pitch * scale), then clamped to limit.
        float look = aim ? pitch * follow : 0.f;
        float angle = std::max(limit * weight, look);
        if (angle > limit)
            angle = std::max(limit, 0.f);
        if (!(angle > 0.f))
            return;
        face->world[size_t(node)] = store(rot_x(angle) * load(face->world[size_t(node)]));
        std::vector<int> stack = face->model->nodes[size_t(node)].children;
        while (!stack.empty()) {
            int i = stack.back();
            stack.pop_back();
            int parent = face->model->nodes[size_t(i)].parent;
            if (parent < 0 || size_t(i) >= face->world.size() || size_t(i) >= face->local.size())
                continue;
            face->world[size_t(i)] = store(load(face->local[size_t(i)]) * load(face->world[size_t(parent)]));
            for (int c : face->model->nodes[size_t(i)].children)
                stack.push_back(c);
        }
    };
    shut("OPT_Face_r_eyelid", right_pitch);
    shut("OPT_Face_l_eyelid", left_pitch);
}

void Character::pose(int clip_id, float frame, bool animate, int face_id, float face_frame) {
    Part* costume = part(PartRole::Costume);
    for (auto& p : parts_) {
        p.local.resize(p.model->nodes.size());
        for (size_t i = 0; i < p.model->nodes.size(); ++i)
            p.local[i] = p.model->nodes[i].local;
    }
    if (costume) {
        bool scaled = use_body_scale && !body_scale_.empty();
        if (animate) {
            forward(*costume, {}, nullptr, scaled);
            std::vector<XMFLOAT4X4> rest = costume->world;
            for (auto& b : banks_) {
                if (b.kind == BankKind::Face || (b.kind == BankKind::Hand && hand_bind))
                    continue;
                int shape = -1;
                if (b.kind == BankKind::Hand) {
                    const std::string& root = b.file->banks[b.bank].root;
                    shape = hand_shapes[root.find("Right") != std::string::npos ? 1 : 0];
                    if ((shape >= 0) != (b.hash == hand_shape_hash))
                        continue;
                }
                if (shape >= 0)
                    apply_bank(*costume, b, size_t(clip_index(b, shape)), 0, rest);
                else
                    apply_bank(*costume, b, size_t(clip_index(b, clip_id)), frame, rest);
            }
        }
        forward(*costume, {}, nullptr, scaled);
        assist_bones(*costume);
    }
    for (auto& p : parts_) {
        if (&p == costume)
            continue;
        // hair is rooted at MOT01_Head and faces at MOT15_Neck: roots take the costume's world
        // transform of the same bone, other body bones copy its local rotation
        std::vector<int> override_of(p.model->nodes.size(), -1);
        if (costume) {
            for (size_t i = 0; i < p.model->nodes.size(); ++i) {
                int src = costume->model->find_node(p.model->nodes[i].name);
                if (src < 0)
                    continue;
                if (p.model->nodes[i].parent < 0) {
                    override_of[i] = src;
                } else {
                    XMVECTOR s, r, t, s2, r2, t2;
                    XMMatrixDecompose(&s, &r, &t, load(p.local[i]));
                    XMMatrixDecompose(&s2, &r2, &t2, load(costume->local[src]));
                    p.local[i] = store(XMMatrixScalingFromVector(s) * XMMatrixRotationQuaternion(r2) *
                                       XMMatrixTranslationFromVector(t));
                }
            }
        }
        if (animate)
            for (auto& b : banks_)
                if (b.kind == BankKind::Face) {
                    bool scripted = face_id >= 0 && b.keys && b.keys->count(uint32_t(face_id));
                    apply_bank(p, b, size_t(clip_index(b, scripted ? face_id : clip_id)), scripted ? face_frame : frame,
                               p.world);
                }
        forward(p, override_of, costume, false);
        assist_bones(p);
    }
}

void Character::collect(const XMMATRIX& view, std::vector<XMFLOAT4X4>& joints, std::vector<PrimitiveDraw>& draws) {
    for (auto& p : parts_) {
        GltfModel& model = *p.model;
        std::vector<int> skin_offset(model.skins.size(), -1);
        for (size_t pi = 0; pi < model.primitives.size(); ++pi) {
            if (p.hidden[pi])
                continue;
            const ModelPrimitive& prim = model.primitives[pi];
            uint32_t offset;
            if (prim.skin >= 0) {
                if (skin_offset[prim.skin] < 0) {
                    skin_offset[prim.skin] = int(joints.size());
                    const ModelSkin& skin = model.skins[prim.skin];
                    for (size_t j = 0; j < skin.joints.size(); ++j) {
                        int node = skin.joints[j];
                        const XMFLOAT3& s = p.scale[node];
                        joints.push_back(store(load(skin.inverse_bind[j]) * XMMatrixScaling(s.x, s.y, s.z) *
                                               load(p.world[node])));
                    }
                }
                offset = uint32_t(skin_offset[prim.skin]);
            } else {
                offset = uint32_t(joints.size());
                joints.push_back(p.world[prim.node]);
            }
            XMVECTOR c = XMVector3Transform(XMVectorSet(prim.center[0], prim.center[1], prim.center[2], 1),
                                            load(joints[offset]));
            draws.push_back({&p, pi, offset, -XMVectorGetZ(XMVector3Transform(c, view))});
        }
    }
}

void Character::gather(Renderer& renderer, const XMMATRIX& view, std::vector<XMFLOAT4X4>& joints,
                       std::vector<DrawItem>& items, int debug_slot, const ModelMaterial* highlight, float wet) {
    std::vector<PrimitiveDraw> draws;
    collect(view, joints, draws);
    for (auto& d : draws) {
        GltfModel& model = *d.part->model;
        const ModelPrimitive& prim = model.primitives[d.primitive];
        DrawItem item;
        item.vertices = prim.vertices.Get();
        item.indices = prim.indices.Get();
        item.index_format = prim.index_format;
        item.index_count = prim.index_count;
        item.constants.joint_offset = d.joint_offset;
        const ModelMaterial* mat = prim.material >= 0 ? &model.materials[prim.material] : nullptr;
        if (mat) {
            item.constants.alpha_mode = uint32_t(mat->alpha_mode);
            item.constants.alpha_cutoff = mat->alpha_cutoff;
            if (const TextureRef* t = mat->slot(0)) {
                item.color = base_override(*d.part, prim.material);
                if (!item.color)
                    item.color = model.texture(t->image, renderer);
                item.constants.color_uv = uint32_t(t->uv);
            }
            int normal_image = -1;
            for (const TextureRef& t : mat->textures) {
                if (t.slot == 0 || t.image < 0)
                    continue;
                const Texture* tex = model.texture(t.image, renderer);
                if (tex && model.images[t.image].normal_map) {
                    item.normal = tex;
                    item.constants.normal_uv = uint32_t(t.uv);
                    normal_image = t.image;
                    break;
                }
            }
            const TextureRef* wet_ref = mat->wet_cloth && wet > 0 ? mat->slot(1) : nullptr;
            item.wet_color = wet_ref && item.color ? model.texture(wet_ref->image, renderer) : nullptr;
            if (item.wet_color) {
                int slice = normal_image >= 0 ? model.images[size_t(normal_image)].next_slice : -1;
                item.wet_normal = slice >= 0 ? model.texture(slice, renderer) : nullptr;
                if (!item.wet_normal)
                    item.wet_normal = item.normal;
                item.constants.flags |= Wet;
                item.constants.wet = wet;
            }
            if (const TextureRef* t = mat->slot(debug_slot)) {
                item.slot = model.texture(t->image, renderer);
                item.constants.slot_uv = uint32_t(t->uv);
            }
            if (mat == highlight)
                item.constants.flags |= Highlight;
        }
        if (item.color)
            item.constants.flags |= HasColor;
        if (item.normal)
            item.constants.flags |= HasNormal;
        if (item.slot)
            item.constants.flags |= HasSlot;
        item.depth = d.depth;
        items.push_back(item);
    }
}

void Character::set_bust_character(int char_id, const std::vector<BodyCollider>& colliders) {
    physics_stale_ = true;
    bust_char_ = char_id;
    bust_.set_body(colliders);
}

void Character::simulate(int steps, bool hair, bool bust) {
    if (physics_stale_) {
        physics_.build(parts_);
        bust_.build(parts_, bust_char_);
        physics_stale_ = false;
    }
    hair = hair && !physics_.empty();
    bust = bust && !bust_.empty();
    if (!hair && !bust)
        return;
    // the game runs BustControl before the hair (both only read the body)
    if (bust) {
        if (steps > 0)
            bust_.step(parts_, steps);
        else
            bust_.apply(parts_);
    }
    if (hair) {
        if (steps > 0)
            physics_.step(parts_, steps);
        else
            physics_.apply(parts_);
    }
    // nodes below a simulated bone that the simulation does not move keep their local transform
    for (size_t pi = 0; pi < parts_.size(); ++pi) {
        Part& p = parts_[pi];
        const auto& nodes = p.model->nodes;
        std::vector<char> driven(nodes.size(), 0);
        for (const auto* source : {hair ? &physics_.driven() : nullptr, bust ? &bust_.driven() : nullptr})
            if (source && pi < source->size())
                for (size_t i = 0; i < nodes.size() && i < (*source)[pi].size(); ++i)
                    driven[i] |= (*source)[pi][i];
        std::vector<char> moved(nodes.size(), 0);
        std::vector<int> stack;
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].parent < 0)
                stack.push_back(int(i));
        while (!stack.empty()) {
            int i = stack.back();
            stack.pop_back();
            int parent = nodes[i].parent;
            if (driven[i]) {
                moved[i] = 1;
            } else if (parent >= 0 && moved[parent]) {
                XMFLOAT4X4 local = p.local[i];
                const XMFLOAT3& ps = p.scale[parent];
                local._41 *= ps.x;
                local._42 *= ps.y;
                local._43 *= ps.z;
                p.world[i] = store(load(local) * load(p.world[parent]));
                moved[i] = 1;
            }
            for (int c : nodes[i].children)
                stack.push_back(c);
        }
    }
}

void Character::set_swimsuit_slip(bool on) {
    swimsuit_slip_ = on;
    for (Part& part : parts_)
        if (part.role == PartRole::Costume)
            apply_swimsuit(part, on);
}

bool Character::has_swimsuit_slip() const {
    for (const Part& part : parts_)
        if (part.role == PartRole::Costume && part.has_swimsuit_slip)
            return true;
    return false;
}

void Character::set_blush_color(const std::vector<float>& rgba) {
    blush_base_ = {};
    if (rgba.size() >= 4)
        blush_base_ = {rgba[0], rgba[1], rgba[2], rgba[3]};
}

void Character::reset_blush() {
    blush_current_ = blush_target_ = blush_step_ = {};
    blush_weight_ = blush_target_weight_ = blush_weight_step_ = blush_time_ = 0;
    blush_counter_ = blush_duration_ = 0;
    blush_fading_ = false;
}

void Character::blush(bool on) {
    // FacialFlushPattern: id 2 is (100, 5), id 3 is (0, 5). Weight is the ushort times 0.01,
    // then clamped to [0, 1] (FUN_142619990) before FUN_142619c60.
    const float weight = std::min(1.0f, std::max(0.0f, on ? 1.0f : 0.0f));
    const int duration = 5;
    blush_counter_ = 0;
    blush_duration_ = duration;
    blush_target_ = {blush_base_.x * weight, blush_base_.y * weight, blush_base_.z * weight, blush_base_.w * weight};
    blush_target_weight_ = weight;
    blush_fading_ = true;
    const float inv = 1.0f / float(duration);
    blush_step_ = {(blush_target_.x - blush_current_.x) * inv, (blush_target_.y - blush_current_.y) * inv,
                   (blush_target_.z - blush_current_.z) * inv, (blush_target_.w - blush_current_.w) * inv};
    blush_weight_step_ = (weight - blush_weight_) * inv;
}

void Character::tick_blush(float dt, float fps) {
    if (!(fps > 0))
        return;
    blush_time_ += dt;
    const float frame = 1.0f / fps;
    for (int n = 0; n < 30 && blush_time_ >= frame; ++n) {
        blush_time_ -= frame;
        if (!blush_fading_)
            continue;
        if (blush_counter_ >= blush_duration_) {
            blush_current_ = blush_target_;
            blush_weight_ = blush_target_weight_;
            blush_fading_ = false;
            continue;
        }
        ++blush_counter_;
        blush_current_.x += blush_step_.x;
        blush_current_.y += blush_step_.y;
        blush_current_.z += blush_step_.z;
        blush_current_.w += blush_step_.w;
        blush_weight_ += blush_weight_step_;
    }
    if (blush_time_ >= frame)
        blush_time_ = 0;
}

std::vector<BoneSegment> Character::skeleton() const {
    std::vector<BoneSegment> out;
    for (auto& p : parts_) {
        if (p.role != PartRole::Costume)
            continue;
        for (size_t i = 0; i < p.model->nodes.size(); ++i) {
            int parent = p.model->nodes[i].parent;
            if (parent < 0 || p.model->nodes[i].name.rfind("mesh_", 0) == 0)
                continue;
            const XMFLOAT4X4 &a = p.world[parent], &b = p.world[i];
            out.push_back({{a._41, a._42, a._43}, {b._41, b._42, b._43}});
        }
    }
    return out;
}
