#include "character.h"

#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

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

}  // namespace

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
