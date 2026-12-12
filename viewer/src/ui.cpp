#include "ui.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace {

const char* role_name(PartRole role) {
    switch (role) {
        case PartRole::Costume: return "服装";
        case PartRole::Hair: return "发型";
        case PartRole::Face: return "脸";
        default: return "其他";
    }
}

const CharacterEntry* current_character(const AppState& app) {
    return app.character_index >= 0 && app.character_index < int(app.catalog.characters.size())
               ? &app.catalog.characters[app.character_index]
               : nullptr;
}

}  // namespace

void load_part(AppState& app, PartRole role, const std::string& glb) {
    std::string error;
    if (!app.character.set_part(role, glb, app.catalog.out_dir, *app.renderer, error))
        app.status = error;
    if (role == PartRole::Costume)
        app.costume_glb = glb;
    else if (role == PartRole::Hair)
        app.hair_glb = glb;
    app.inspect_material = -1;
    app.preview_slot = -1;
}

void apply_hands(AppState& app) {
    Character& c = app.character;
    c.hand_bind = app.hand_mode == HandMode::Bind;
    c.hand_shape_hash = app.catalog.hand_bank;
    for (int side = 0; side < 2; ++side)
        c.hand_shapes[side] = app.hand_mode == HandMode::Fixed ? app.hands[side] : -1;
}

void select_motion(AppState& app, int index) {
    bool had_motion = app.character.has_motion();
    app.motion_set = index;
    app.pose_library = false;
    app.own_hands = false;
    app.hand_mode = HandMode::Follow;
    apply_hands(app);
    app.clip = 0;
    app.frame = 0;
    app.face_override = -1;
    const CharacterEntry* ch = current_character(app);
    if (!ch || index < 0) {
        app.character.clear_motion();
        if (had_motion)
            frame_camera(app);
        return;
    }
    const MotionSet& set = app.catalog.motion_sets[ch->row][index];
    std::vector<std::pair<std::string, std::string>> banks;
    for (auto& b : set.banks)
        banks.push_back({b.hash, b.kind});
    // for 固定手型; sets without hand banks would leave the fingers spread in the bind pose
    if (!app.catalog.hand_bank.empty())
        banks.push_back({app.catalog.hand_bank, "hand"});
    std::string error;
    if (!app.character.set_motion(banks, app.catalog.motion_files, app.catalog.clip_keys, app.catalog.out_dir, error))
        app.status = error.empty() ? "这个动作组里没有身体、手、表情或胸部动作" : error;
    else
        app.status = error;
    for (auto& b : app.character.banks())
        app.own_hands |= b.kind == BankKind::Hand && b.hash != app.catalog.hand_bank;
    if (!app.own_hands) {
        app.hand_mode = HandMode::Fixed;
        app.hands[0] = app.hands[1] = 0;
        apply_hands(app);
    }
    std::vector<int> ids = app.character.clip_ids();
    app.clip = set.clip >= 0 ? set.clip : ids.empty() ? 0 : ids.front();
    if (had_motion != app.character.has_motion())
        frame_camera(app);
}

const MotionSet* current_motion_set(const AppState& app) {
    const CharacterEntry* ch = current_character(app);
    if (!ch || app.motion_set < 0)
        return nullptr;
    auto it = app.catalog.motion_sets.find(ch->row);
    if (it == app.catalog.motion_sets.end() || app.motion_set >= int(it->second.size()))
        return nullptr;
    return &it->second[size_t(app.motion_set)];
}

int script_face(const AppState& app, int* start) {
    if (app.face_override >= 0) {
        if (start)
            *start = 0;
        return app.face_override;
    }
    const MotionSet* set = current_motion_set(app);
    if (!app.follow_script || !set || app.clip != set->clip)
        return -1;
    int face = -1, from = -1;
    for (auto& [frame, id] : set->faces)
        if (frame <= app.frame && frame >= from)
            from = frame, face = id;
    if (start)
        *start = from;
    return face;
}

void pose_character(AppState& app) {
    int start = 0;
    int face = script_face(app, &start);
    float face_frame = app.face_override >= 0 ? 0.0f : app.frame - float(start);
    app.character.pose(app.clip, app.frame, app.animate && app.character.has_motion(), face, face_frame);
}

void simulate_physics(AppState& app, float seconds, int fixed_steps) {
    if (!app.physics && !app.bust)
        return;
    int steps = fixed_steps;
    if (steps < 0) {
        app.physics_carry += std::min(seconds, 0.1f) * 60.0f;
        steps = std::min(int(app.physics_carry), 6);
        app.physics_carry -= float(int(app.physics_carry));
    }
    app.physics_time += float(steps) / 60.0f;
    // the game's wind generator is not found yet: a gust within the range sampled on the home screen,
    // turned into the viewer's world (the game's character faces 86 degrees away from +z, 阶段总结.md 15.2)
    float t = app.physics_time;
    float strength = 0.0895f + 0.0215f * std::sin(t * 1.57f);
    DirectX::XMFLOAT3 wind(0.765f * strength, 0.003f * std::sin(t * 2.3f), -0.644f * strength);    app.character.physics().wind = app.wind ? wind : DirectX::XMFLOAT3(0, 0, 0);
    app.character.simulate(steps, app.physics, app.bust);
}

namespace {

constexpr int kHomeClip = 11;
constexpr int kHomeFace = 7034;
constexpr int kHomeMinFrames = 1500;  // kok's other frame-0 matches are 1097 and 677 frames
constexpr float kHomeMaxDegrees = 1.f;  // stand-ins are under 0.1 degrees; a different stance is about 5

bool bank0_has_clip(const Catalog& catalog, const std::string& hash, int id) {
    auto it = catalog.clip_keys.find(hash);
    if (it == catalog.clip_keys.end() || it->second.empty())
        return false;
    return it->second[0].count(uint32_t(id)) != 0;
}

bool file_has_clip(const Catalog& catalog, const std::string& hash, int id) {
    auto it = catalog.clip_keys.find(hash);
    if (it == catalog.clip_keys.end())
        return false;
    for (auto& bank : it->second)
        if (bank.count(uint32_t(id)))
            return true;
    return false;
}

// body hash -> how many motion sets use it, in first-seen order
std::vector<std::pair<std::string, int>> body_counts(const Catalog& catalog, int row) {
    std::vector<std::pair<std::string, int>> counts;
    auto it = catalog.motion_sets.find(row);
    if (it == catalog.motion_sets.end())
        return counts;
    for (auto& set : it->second) {
        std::vector<std::string> seen;
        for (auto& b : set.banks) {
            if (b.kind != "body" || std::find(seen.begin(), seen.end(), b.hash) != seen.end())
                continue;
            seen.push_back(b.hash);
            auto found = std::find_if(counts.begin(), counts.end(), [&](auto& e) { return e.first == b.hash; });
            if (found == counts.end())
                counts.push_back({b.hash, 1});
            else
                ++found->second;
        }
    }
    return counts;
}

float angle_delta(float a, float b) {
    float d = a - b;
    const float pi = 3.14159265358979323846f;
    while (d > pi)
        d -= 2.f * pi;
    while (d < -pi)
        d += 2.f * pi;
    return std::fabs(d);
}

struct HomePose {
    std::vector<std::string> names;
    std::vector<std::array<float, 3>> rot;
    std::unordered_map<std::string, size_t> index;
};

bool load_home_pose(const Catalog& catalog, HomePose& pose, std::string& error) {
    static HomePose cached;
    static bool ready = false;
    if (ready) {
        pose = cached;
        return true;
    }
    const CharacterEntry* misaki = nullptr;
    for (auto& c : catalog.characters)
        if (c.code == "mis")
            misaki = &c;
    if (!misaki) {
        error = "目录里没有海咲，没法对照主页待机";
        return false;
    }
    auto counts = body_counts(catalog, misaki->row);
    std::stable_sort(counts.begin(), counts.end(), [](auto& a, auto& b) { return a.second > b.second; });
    std::string hash;
    for (auto& entry : counts)
        if (bank0_has_clip(catalog, entry.first, kHomeClip)) {
            hash = entry.first;
            break;
        }
    if (hash.empty()) {
        error = "海咲的身体库里没有剪辑 11";
        return false;
    }
    auto file_it = catalog.motion_files.find(hash);
    if (file_it == catalog.motion_files.end()) {
        error = "海咲的主页待机动作没有导出";
        return false;
    }
    MotionFile file;
    if (!file.load(catalog.resolve(file_it->second), error)) {
        error = "读不了海咲的主页待机动作";
        return false;
    }
    int bank = -1;
    for (size_t i = 0; i < file.banks.size(); ++i)
        if (file.banks[i].kind == BankKind::Body) {
            bank = int(i);
            break;
        }
    auto keys = catalog.clip_keys.find(hash);
    if (bank < 0 || keys == catalog.clip_keys.end() || size_t(bank) >= keys->second.size()) {
        error = "海咲的身体库里没有剪辑 11";
        return false;
    }
    auto clip = keys->second[size_t(bank)].find(kHomeClip);
    uint32_t frames = 0;
    if (clip == keys->second[size_t(bank)].end() ||
        !file.frame0_rotations(size_t(bank), size_t(clip->second), cached.rot, frames)) {
        error = "读不了海咲主页待机的第 0 帧";
        return false;
    }
    cached.names = file.banks[size_t(bank)].names;
    cached.index.clear();
    for (size_t i = 0; i < cached.names.size(); ++i)
        if (!cached.names[i].empty())
            cached.index[cached.names[i]] = i;
    ready = true;
    pose = cached;
    return true;
}

float pose_error_deg(const HomePose& ref, const std::vector<std::string>& names,
                      const std::vector<std::array<float, 3>>& rot) {
    double sum = 0;
    int n = 0;
    for (size_t i = 0; i < names.size() && i < rot.size(); ++i) {
        if (names[i].empty())
            continue;
        auto it = ref.index.find(names[i]);
        if (it == ref.index.end())
            continue;
        for (int c = 0; c < 3; ++c)
            sum += angle_delta(rot[i][size_t(c)], ref.rot[it->second][size_t(c)]);
        n += 3;
    }
    if (n < 24)
        return 1.0e9f;
    return float(sum / n * (180.0 / 3.14159265358979323846));
}

// Closest frame-0 match among clips longer than kHomeMinFrames. kok's 710 is 0.003 degrees and
// another long clip (6278) is 0.03, so the first clip under the limit would be the wrong one.
// -1 with an empty error means nothing was close enough. A load failure fills error.
int match_home_clip(const Catalog& catalog, const std::string& hash, const HomePose& ref, std::string& error) {
    auto file_it = catalog.motion_files.find(hash);
    if (file_it == catalog.motion_files.end()) {
        error = "常用身体库没有导出（先运行 tools\\export_motion.py）";
        return -1;
    }
    MotionFile file;
    if (!file.load(catalog.resolve(file_it->second), error)) {
        error = "读不了常用身体库 " + hash.substr(0, 12);
        return -1;
    }
    int bank = -1;
    for (size_t i = 0; i < file.banks.size(); ++i)
        if (file.banks[i].kind == BankKind::Body) {
            bank = int(i);
            break;
        }
    auto keys = catalog.clip_keys.find(hash);
    if (bank < 0 || keys == catalog.clip_keys.end() || size_t(bank) >= keys->second.size())
        return -1;
    std::map<int, int> id_of;  // clip index -> smallest clip id
    for (auto& entry : keys->second[size_t(bank)])
        if (!id_of.count(entry.second) || int(entry.first) < id_of[entry.second])
            id_of[entry.second] = int(entry.first);
    int best_id = -1;
    float best = 1.0e9f;
    const std::vector<std::string>& names = file.banks[size_t(bank)].names;
    for (auto& entry : id_of) {
        std::vector<std::array<float, 3>> rot;
        uint32_t frames = 0;
        if (!file.frame0_rotations(size_t(bank), size_t(entry.first), rot, frames) || int(frames) <= kHomeMinFrames)
            continue;
        float degrees = pose_error_deg(ref, names, rot);
        if (degrees < best) {
            best = degrees;
            best_id = entry.second;
        }
    }
    if (best_id < 0 || best > kHomeMaxDegrees)
        return -1;
    return best_id;
}

int find_clip11_set(const Catalog& catalog, int row, std::string& hash_out) {
    auto it = catalog.motion_sets.find(row);
    if (it == catalog.motion_sets.end())
        return -1;
    for (int i = 0; i < int(it->second.size()); ++i)
        for (auto& b : it->second[size_t(i)].banks)
            if (b.kind == "body" && bank0_has_clip(catalog, b.hash, kHomeClip)) {
                hash_out = b.hash;
                return i;
            }
    return -1;
}

int find_face_set(const Catalog& catalog, int row, const std::string& body_hash) {
    auto it = catalog.motion_sets.find(row);
    if (it == catalog.motion_sets.end())
        return -1;
    for (int i = 0; i < int(it->second.size()); ++i) {
        bool body = false, face = false;
        for (auto& b : it->second[size_t(i)].banks) {
            if (b.kind == "body" && b.hash == body_hash)
                body = true;
            if (b.kind == "face" && file_has_clip(catalog, b.hash, kHomeFace))
                face = true;
        }
        if (body && face)
            return i;
    }
    return -1;
}

}  // namespace

bool home_idle(AppState& app) {
    const CharacterEntry* ch = current_character(app);
    if (!ch) {
        app.status = "没有选中角色";
        return false;
    }
    auto sets = app.catalog.motion_sets.find(ch->row);
    if (sets == app.catalog.motion_sets.end() || sets->second.empty()) {
        app.status = "这个角色没有动作组";
        return false;
    }
    std::string hash;
    int set_index = find_clip11_set(app.catalog, ch->row, hash);
    int clip = kHomeClip;
    if (set_index < 0) {
        auto counts = body_counts(app.catalog, ch->row);
        if (counts.empty()) {
            app.status = "这个角色没有身体动作";
            return false;
        }
        auto most = std::max_element(counts.begin(), counts.end(),
                                     [](auto& a, auto& b) { return a.second < b.second; });
        hash = most->first;
        HomePose ref;
        std::string error;
        if (!load_home_pose(app.catalog, ref, error)) {
            app.status = error;
            return false;
        }
        clip = match_home_clip(app.catalog, hash, ref, error);
        if (!error.empty()) {
            app.status = error;
            return false;
        }
        if (clip < 0) {
            app.status = "这个角色没有主页待机：常用身体库里没有剪辑 11，也没有和第 0 帧相近的长待机";
            return false;
        }
        set_index = find_face_set(app.catalog, ch->row, hash);
        if (set_index < 0) {
            char text[160];
            std::snprintf(text, sizeof(text), "找到待机剪辑 %d，但没有同时带这份身体库和表情 %d 的动作组", clip,
                          kHomeFace);
            app.status = text;
            return false;
        }
    }
    select_motion(app, set_index);
    if (!app.character.has_motion())
        return false;
    app.clip = clip;
    app.frame = 0;
    app.face_override = kHomeFace;
    app.follow_script = false;
    app.scroll_to_selection = true;
    char text[96];
    std::snprintf(text, sizeof(text), "主页待机：身体剪辑 %d，表情 %d", clip, kHomeFace);
    app.status = text;
    return true;
}

namespace {

constexpr int POSE_FACE = 7031;  // two of the three matched cards

const PoseCard* pose_card(const AppState& app, int clip) {
    for (auto& c : app.catalog.pose_cards)
        if (c.clip == clip)
            return &c;
    return nullptr;
}

int pose_face(const AppState& app, int clip) {
    const PoseCard* card = pose_card(app, clip);
    return card && card->face >= 0 ? card->face : POSE_FACE;
}

// the card's captured hand shapes, else shape 0 (relaxed, two of the four cards) on both hands
void pose_hands(AppState& app, int clip) {
    const PoseCard* card = pose_card(app, clip);
    app.hand_mode = HandMode::Fixed;
    for (int side = 0; side < 2; ++side)
        app.hands[side] = card ? card->hands[side] : 0;
    apply_hands(app);
}

}  // namespace

bool select_pose(AppState& app, int clip) {
    const CharacterEntry* ch = current_character(app);
    if (!ch || app.catalog.pose_bank.empty())
        return false;
    bool had_motion = app.character.has_motion();
    if (!app.pose_library) {
        std::string face;
        for (auto& set : app.catalog.motion_sets[ch->row])
            for (auto& b : set.banks)
                if (b.kind == "face" && face.empty()) {
                    auto keys = app.catalog.clip_keys.find(b.hash);
                    if (keys != app.catalog.clip_keys.end() && !keys->second.empty() &&
                        keys->second[0].count(POSE_FACE))
                        face = b.hash;
                }
        if (face.empty())
            return false;
        std::vector<std::pair<std::string, std::string>> banks{{app.catalog.pose_bank, "pose"}, {face, "face"}};
        if (!app.catalog.hand_bank.empty())
            banks.push_back({app.catalog.hand_bank, "hand"});
        std::string error;
        if (!app.character.set_motion(banks, app.catalog.motion_files, app.catalog.clip_keys, app.catalog.out_dir,
                                      error)) {
            app.status = error;
            return false;
        }
        app.status = error;
        app.motion_set = -1;
        app.pose_library = true;
        app.own_hands = false;
    }
    app.clip = clip;
    app.frame = 0;
    app.face_override = pose_face(app, clip);
    pose_hands(app, clip);
    if (had_motion != app.character.has_motion())
        frame_camera(app);
    return true;
}

namespace {

bool matches(const std::string& text, const char* filter) {
    if (!*filter)
        return true;
    auto lower = [](std::string s) {
        for (char& c : s)
            c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    return lower(text).find(lower(filter)) != std::string::npos;
}

std::vector<int> iota(int count) {
    std::vector<int> out(size_t(std::max(count, 0)));
    for (int i = 0; i < count; ++i)
        out[size_t(i)] = i;
    return out;
}

// ◀ ▶ buttons stepping through order (the list as displayed, wrapping around); the item to select or -1
int prev_next(AppState& app, const char* id, const std::vector<int>& order, int current) {
    ImGui::PushID(id);
    ImGui::BeginDisabled(order.empty());
    bool prev = ImGui::ArrowButton("prev", ImGuiDir_Left);
    ImGui::SameLine(0, 2);
    bool next = ImGui::ArrowButton("next", ImGuiDir_Right);
    ImGui::EndDisabled();
    ImGui::PopID();
    if (order.empty() || (!prev && !next))
        return -1;
    int n = int(order.size());
    auto it = std::find(order.begin(), order.end(), current);
    int pos = it == order.end() ? -1 : int(it - order.begin());
    app.scroll_to_selection = true;
    if (prev)
        return order[size_t(pos < 0 ? n - 1 : (pos + n - 1) % n)];
    return order[size_t(pos < 0 ? 0 : (pos + 1) % n)];
}

void character_panel(AppState& app) {
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330, 640), ImGuiCond_FirstUseEver);
    ImGui::Begin("角色");
    const auto& chars = app.catalog.characters;
    const CharacterEntry* ch = current_character(app);
    int pick_char = prev_next(app, "char", iota(int(chars.size())), app.character_index);
    if (pick_char >= 0)
        select_character(app, pick_char);
    ch = current_character(app);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("角色", ch ? ch->code.c_str() : "-")) {
        for (int i = 0; i < int(chars.size()); ++i)
            if (ImGui::Selectable(chars[i].code.c_str(), i == app.character_index))
                select_character(app, i);
        ImGui::EndCombo();
    }
    ch = current_character(app);
    if (!ch) {
        ImGui::End();
        return;
    }
    ImGui::TextDisabled("脸 %s", ch->face_glb.c_str());
    ImGui::InputTextWithHint("##filter", "按名字过滤", app.filter, sizeof(app.filter));
    auto& list = app.catalog.costumes[ch->row];
    for (const char* kind : {"cos", "hair"}) {
        bool is_hair = std::string(kind) == "hair";
        std::string& current = is_hair ? app.hair_glb : app.costume_glb;
        int count = int(std::count_if(list.begin(), list.end(), [&](const CostumeEntry& e) { return e.kind == kind; }));
        char label[64];
        std::snprintf(label, sizeof(label), "%s (%d)###%s", is_hair ? "发型" : "服装", count, kind);
        if (!ImGui::CollapsingHeader(label, is_hair ? 0 : ImGuiTreeNodeFlags_DefaultOpen))
            continue;
        std::vector<int> order;
        int selected = -1;
        for (int i = 0; i < int(list.size()); ++i) {
            if (list[i].kind != kind)
                continue;
            if (list[i].glb == current && !current.empty())
                selected = i;
            if (matches(list[i].tmc_name, app.filter))
                order.push_back(i);
        }
        auto choose = [&](int i) {
            current = list[size_t(i)].glb;
            load_part(app, is_hair ? PartRole::Hair : PartRole::Costume, current);
        };
        int pick = prev_next(app, kind, order, selected);
        if (pick >= 0)
            choose(selected = pick);
        ImGui::SameLine();
        auto pos = std::find(order.begin(), order.end(), selected);
        ImGui::TextDisabled("%s / %d", pos == order.end() ? "-" : std::to_string(pos - order.begin() + 1).c_str(),
                            int(order.size()));
        ImGui::BeginChild(kind, ImVec2(0, is_hair ? 140.0f : 300.0f), ImGuiChildFlags_Borders);
        for (int i : order) {
            const CostumeEntry& e = list[size_t(i)];
            char item[160];
            std::snprintf(item, sizeof(item), "%s  #%d", e.tmc_name.c_str(), e.number);
            if (ImGui::Selectable(item, i == selected))
                choose(i);
            if (i == selected && app.scroll_to_selection)
                ImGui::SetScrollHereY();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", e.glb.c_str());
        }
        ImGui::EndChild();
    }
    if (ImGui::Button("去掉发型")) {
        app.hair_glb.clear();
        load_part(app, PartRole::Hair, "");
    }
    ImGui::SameLine();
    if (ImGui::Button("去掉脸"))
        load_part(app, PartRole::Face, "");
    ImGui::SameLine();
    if (ImGui::Button("加回脸"))
        load_part(app, PartRole::Face, ch->face_glb);
    ImGui::End();
}

void hand_controls(AppState& app) {
    int shapes = 0;
    for (auto& b : app.character.banks())
        if (b.kind == BankKind::Hand && b.hash == app.catalog.hand_bank)
            shapes = std::max(shapes, int(b.file->banks[b.bank].clip_offsets.size()));
    ImGui::SeparatorText("手型");
    int mode = int(app.hand_mode);
    ImGui::BeginDisabled(!app.own_hands);
    ImGui::RadioButton("跟随动作", &mode, int(HandMode::Follow));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(app.own_hands ? "动作组自带的手部库" : "这个动作没有自带手部库");
    ImGui::SameLine();
    ImGui::BeginDisabled(shapes == 0);
    ImGui::RadioButton("固定手型", &mode, int(HandMode::Fixed));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(shapes ? "手型文件 %s 里的单帧手型（每只手 %d 个）。姿势卡的手型只有抓帧对上的才有，\n"
                                   "其他姿势和没有手部库的动作默认 0 号（放松）；主页待机游戏里手指在动，这里只是近似"
                                 : "没有手型文件（pose_cards.csv 的 hand_bank）",
                          app.catalog.hand_bank.substr(0, 12).c_str(), shapes);
    ImGui::SameLine();
    ImGui::RadioButton("绑定姿势##hand", &mode, int(HandMode::Bind));
    if (mode != int(app.hand_mode)) {
        app.hand_mode = HandMode(mode);
        apply_hands(app);
    }
    if (app.hand_mode != HandMode::Fixed || shapes == 0)
        return;
    const char* labels[] = {"左手", "右手"};
    for (int side = 0; side < 2; ++side) {
        ImGui::PushID(side);
        int pick = prev_next(app, "shape", iota(shapes), app.hands[side]);
        if (pick >= 0)
            app.hands[side] = pick;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150);
        ImGui::SliderInt(labels[side], &app.hands[side], 0, shapes - 1);
        ImGui::PopID();
    }
    apply_hands(app);
}

void motion_panel(AppState& app) {
    ImGui::SetNextWindowPos(ImVec2(10, 660), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330, 330), ImGuiCond_FirstUseEver);
    ImGui::Begin("动作");
    const CharacterEntry* ch = current_character(app);
    if (!ch) {
        ImGui::End();
        return;
    }
    auto& sets = app.catalog.motion_sets[ch->row];
    if (app.catalog.motion_files.empty())
        ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "没有 catalog\\motions.csv，先运行 tools\\export_motion.py");
    ImGui::Checkbox("播放动作", &app.animate);
    ImGui::SameLine();
    if (ImGui::Button("绑定姿势"))
        select_motion(app, -1);
    ImGui::SameLine();
    if (ImGui::Button("主页待机"))
        home_idle(app);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("有剪辑 11 的角色循环播 11。没有的（kas、aya、kok、htm、hel）播常用身体库里\n"
                          "长于 1500 帧、第 0 帧最接近海咲主页待机的那条。表情固定 7034，不走动作脚本");
    auto pose_keys = app.catalog.clip_keys.find(app.catalog.pose_bank);
    if (pose_keys != app.catalog.clip_keys.end() && !pose_keys->second.empty()) {
        const auto& ids = pose_keys->second[0];
        char header[128];
        std::snprintf(header, sizeof(header), "姿势库 (%d 个剪辑, 已知 %d / %d 张卡)###poses", int(ids.size()),
                      int(app.catalog.pose_cards.size()), app.catalog.pose_card_count);
        if (ImGui::CollapsingHeader(header, ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("姿势卡都用通用姿势库 %s 的剪辑；卡名只有抓帧对上的才有，\n"
                                  "游戏数据里没有卡到剪辑的对应（阶段总结.md 10.7）",
                                  app.catalog.pose_bank.substr(0, 12).c_str());
            std::vector<int> order;  // as displayed: cards first
            std::vector<std::string> labels;
            for (bool named : {true, false})
                for (auto& [id, index] : ids) {
                    const PoseCard* card = pose_card(app, int(id));
                    if ((card != nullptr) != named || (app.pose_named_only && !card))
                        continue;
                    char label[160];
                    std::snprintf(label, sizeof(label), "%4u  %s", id, card ? card->name.c_str() : "");
                    if (!matches(label, app.pose_filter))
                        continue;
                    order.push_back(int(id));
                    labels.push_back(label);
                }
            auto choose = [&](int id) {
                if (!select_pose(app, id))
                    app.status = "这个角色没有带表情 7031 的表情库";
            };
            int pick = prev_next(app, "poses", order, app.pose_library ? app.clip : -1);
            if (pick >= 0)
                choose(pick);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(130);
            ImGui::InputTextWithHint("##pose_filter", "卡名或剪辑编号", app.pose_filter, sizeof(app.pose_filter));
            ImGui::SameLine();
            ImGui::Checkbox("只看有卡名的", &app.pose_named_only);
            ImGui::BeginChild("poses", ImVec2(0, 150), ImGuiChildFlags_Borders);
            for (size_t k = 0; k < order.size(); ++k) {
                int id = order[k];
                bool selected = app.pose_library && app.clip == id;
                if (ImGui::Selectable(labels[k].c_str(), selected))
                    choose(id);
                if (selected && app.scroll_to_selection)
                    ImGui::SetScrollHereY();
                const PoseCard* card = pose_card(app, id);
                if (card && ImGui::IsItemHovered())
                    ImGui::SetTooltip("物品 %d, 表情 %s, 手型 左 %d 右 %d, %s", card->item,
                                      card->face >= 0 ? std::to_string(card->face).c_str() : "没对上（用 7031）",
                                      card->hands[0], card->hands[1], card->source.c_str());
            }
            ImGui::EndChild();
        }
    }
    char sets_header[64];
    std::snprintf(sets_header, sizeof(sets_header), "动作组 (%d)###sets", int(sets.size()));
    if (ImGui::CollapsingHeader(sets_header, ImGuiTreeNodeFlags_DefaultOpen)) {
        int pick = prev_next(app, "sets", iota(int(sets.size())), app.motion_set);
        if (pick >= 0)
            select_motion(app, pick);
        ImGui::SameLine();
        if (app.motion_set >= 0)
            ImGui::TextDisabled("%d / %d  %s", app.motion_set + 1, int(sets.size()),
                                sets[size_t(app.motion_set)].id.c_str());
        else
            ImGui::TextDisabled("- / %d", int(sets.size()));
        ImGui::BeginChild("sets", ImVec2(0, 130), ImGuiChildFlags_Borders);
        if (app.scroll_to_selection && app.motion_set >= 0)
            ImGui::SetScrollY(std::max(0.0f, (app.motion_set + 0.5f) * ImGui::GetTextLineHeightWithSpacing() -
                                                 ImGui::GetWindowHeight() * 0.5f));
        ImGuiListClipper clipper;
        clipper.Begin(int(sets.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                std::string kinds;
                for (auto& b : sets[i].banks)
                    kinds += b.kind + " ";
                char label[160];
                std::snprintf(label, sizeof(label), "%3d  %s  %s", sets[i].row, sets[i].id.c_str(), kinds.c_str());
                if (ImGui::Selectable(label, i == app.motion_set))
                    select_motion(app, i);
            }
        ImGui::EndChild();
    }
    if (app.character.has_motion()) {
        const MotionSet* set = app.motion_set >= 0 ? &sets[size_t(app.motion_set)] : nullptr;
        int game_clip = set ? set->clip : -1;
        std::vector<int> ids = app.character.clip_ids();
        const LoadedBank* body = nullptr;
        for (auto& b : app.character.banks())
            if (b.kind == BankKind::Body && !body)
                body = &b;
        auto clip_label = [&](int id) {
            char text[96];
            int index = body ? app.character.clip_index(*body, id) : id;
            std::snprintf(text, sizeof(text), "%d  (第 %d 个, %d 帧)%s", id, index, app.character.clip_frames(id),
                          id == game_clip ? "  游戏默认" : "");
            return std::string(text);
        };
        auto choose_clip = [&](int id) {
            app.clip = id;
            app.frame = 0;
            app.face_override = app.pose_library ? pose_face(app, id) : -1;
            if (app.pose_library)
                pose_hands(app, id);
        };
        int pick_clip = prev_next(app, "clips", ids, app.clip);
        if (pick_clip >= 0)
            choose_clip(pick_clip);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        if (ImGui::BeginCombo("剪辑", clip_label(app.clip).c_str())) {
            for (int id : ids)
                if (ImGui::Selectable(clip_label(id).c_str(), id == app.clip))
                    choose_clip(id);
            ImGui::EndCombo();
        }
        if (app.face_override >= 0) {
            ImGui::TextDisabled("固定表情 %d", app.face_override);
            ImGui::SameLine();
            if (ImGui::SmallButton("取消"))
                app.face_override = -1;
        }
        hand_controls(app);
        if (set && set->clip_missing)
            ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "游戏要的剪辑 %d 不在本地身体库里", set->clip);
        if (set && set->clip >= 0) {
            ImGui::Checkbox("按游戏脚本", &app.follow_script);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("表情按脚本的 df 切换；不循环的动作播完接下一个剪辑");
            int face = script_face(app);
            ImGui::TextDisabled("游戏剪辑 %d, %s, 表情 %s", set->clip,
                                set->loop ? "循环" : ("之后接 " + std::to_string(set->next)).c_str(),
                                face >= 0 ? std::to_string(face).c_str() : "-");
            if (ImGui::IsItemHovered() && !set->program.empty())
                ImGui::SetTooltip("动作脚本: %s", set->program.c_str());
        }
        int frames = app.character.clip_frames(app.clip);
        ImGui::SliderFloat("帧", &app.frame, 0, float(std::max(frames, 1)), "%.1f");
        ImGui::Text("%d 帧, %.2f 秒 @ %.0f fps", frames, frames / app.fps, app.fps);
        if (ImGui::Button(app.playing ? "暂停 (空格)" : "播放 (空格)"))
            app.playing = !app.playing;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::SliderFloat("速度", &app.speed, 0.05f, 2.0f, "%.2f");
        ImGui::SliderFloat("fps", &app.fps, 10, 120, "%.0f");
        for (auto& b : app.character.banks())
            ImGui::TextDisabled("%s  %s", b.file->banks[b.bank].root.c_str(), b.hash.substr(0, 12).c_str());
    }
    ImGui::Separator();
    if (ImGui::Checkbox("头发和布料物理", &app.physics))
        app.character.reset_physics();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("游戏的头发求解器（ACSCLS 类型 3 的链）和布料求解器（类型 0 的链，裙子；类型 1 的链，缎带和飘带），每秒 60 步");
    if (app.physics) {
        ImGui::SameLine();
        ImGui::Checkbox("风", &app.wind);
        ImGui::SameLine();
        if (ImGui::SmallButton("重置"))
            app.character.reset_physics();
        Physics& ph = app.character.physics();
        ImGui::SameLine();
        ImGui::Checkbox("冻结布料", &ph.hold);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("游戏脚本的物理暂停开关（+0x280 / +0x283）：裙子和缎带不做模拟，\n"
                              "保持当前形状随角色根骨骼移动；头发照常模拟");
        ImGui::TextDisabled("%zu 条链, %zu 个碰撞体", ph.chain_count(), ph.collider_count());
    }
    if (ImGui::Checkbox("身体晃动", &app.bust))
        app.character.reset_bust();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("游戏的胸、臀、腿晃动（BustControl，YWRKCLS 的链和泳装的参数包），每秒 60 步；\n"
                          "和角色的身体碰撞体（YWCL：手、臂、腿、胸盒等）及两侧胸之间有接触");
    if (app.bust) {
        ImGui::SameLine();
        if (ImGui::SmallButton("重置##bust"))
            app.character.reset_bust();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu 条链, %zu 个身体碰撞体", app.character.bust().chain_count(),
                            app.character.bust().body_count());
    }
    ImGui::End();
}

void simple_settings(AppState& app);
void game_settings(AppState& app);
void game_material(AppState& app, Part& part, int index);

void view_panel(AppState& app) {
    ImGui::SetNextWindowPos(ImVec2(350, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(300, 420), ImGuiCond_FirstUseEver);
    ImGui::Begin("显示");
    ViewSettings& v = app.view;
    int mode = int(app.render);
    const char* render_modes[] = {"简单光照", "游戏（抓帧光照）"};
    if (ImGui::Combo("渲染", &mode, render_modes, IM_ARRAYSIZE(render_modes)))
        app.render = RenderMode(mode);
    if (!app.scene.loaded() && !app.scene_error.empty())
        ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "%s", app.scene_error.c_str());
    if (app.render == RenderMode::Game && app.scene.loaded())
        game_settings(app);
    else
        simple_settings(app);
    ImGui::Checkbox("湿身", &app.wet);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("湿布料材质（ps_524852116c9f）在干、湿两张颜色图和两层法线之间混合。\n"
                          "剧情湿身抓帧是 0.75，喷水壶那帧的泳装是 1。");
    ImGui::SameLine();
    ImGui::BeginDisabled(!app.wet);
    ImGui::SliderFloat("湿度", &app.wet_amount, 0, 1);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!app.character.has_swimsuit_slip());
    if (ImGui::Checkbox("满破滑落", &app.swimsuit_slip))
        app.character.set_swimsuit_slip(app.swimsuit_slip);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("最外层的 COS_BREAK_DISP_TYPE。勾上显示值为 1 的节点和它的全部子节点，\n"
                          "藏起值为 0 的整棵子树。子节点自己的整数不再另开一组。\n"
                          "KAS_OWN_tk_02_a 勾上是 WGT_body_zbreak 和 WGT_mizugi1。没有值为 1 的衣服不能勾。\n"
                          "衣服上没有这个整数时，改用 COS_BURST_DISP_TYPE。");
    ImGui::Checkbox("出汗", &app.sweat);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("游戏渲染的皮肤出汗。喷水壶那帧把 gSkinSweatParameter 的 xy 写成 (1, 0)，\n"
                          "法线层 z、w 保持抓帧。湿光用皮肤材质行里的方向和颜色。");
    if (ImGui::Checkbox("脸红", &app.blush))
        app.character.blush(app.blush);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("游戏渲染里的皮肤脸红。时间线图案 2：5 帧淡到这个角色的满色，\n"
                          "关掉是图案 3：同样 5 帧淡回。遮罩是参数图的 alpha，汗湿材质的 w 为 0 的那一层不红。");
    if (ImGui::Checkbox("眨眼", &app.blink))
        app.character.set_blink(app.blink);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("上眼皮自动眨眼。闭 4 帧，合拢停到第 7 帧，再睁 4 帧，\n"
                          "然后在 80～300 帧里随机等下一次。默认关着，方便看静止的渲染。");
    ImGui::Checkbox("摄影模式", &v.photo);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("人物看向画面中心的四角方框。\n左键绕方框旋转，右键移动方框，滚轮缩放。");
    ImGui::Checkbox("垂直同步", &v.vsync);
    ImGui::SameLine();
    if (ImGui::Button("重置视角 (F)"))
        frame_camera(app);
    ImGui::TextDisabled("左键旋转  右键/中键平移  滚轮缩放");
    ImGui::SeparatorText("着色器");
    ImGui::TextDisabled("%s", app.renderer->shader_dir.string().c_str());
    if (ImGui::Button("重新编译 (F5)"))
        reload_all_shaders(app);
    if (!app.shader_log.empty())
        ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", app.shader_log.c_str());
    ImGui::SeparatorText("RenderDoc");
    if (app.renderdoc) {
        if (ImGui::Button("抓取一帧 (F11)"))
            app.renderdoc->TriggerCapture();
        ImGui::SameLine();
        ImGui::Text("已抓 %u 帧", app.renderdoc->GetNumCaptures());
    } else {
        ImGui::TextDisabled("未加载：用 RenderDoc 启动，或加 --renderdoc");
    }
    ImGui::End();
}

void simple_settings(AppState& app) {
    ViewSettings& v = app.view;
    const char* modes[] = {"光照", "底色（槽位 0）", "法线（含法线图）", "UV0", "贴图槽位", "顶点法线"};
    ImGui::Combo("视图", &v.debug_mode, modes, IM_ARRAYSIZE(modes));
    if (v.debug_mode == 4) {
        ImGui::SliderInt("槽位", &v.debug_slot, 0, 3);
        const char* channels[] = {"RGB", "R", "G", "B", "A"};
        ImGui::Combo("通道", &v.debug_channel, channels, IM_ARRAYSIZE(channels));
    }
    ImGui::Checkbox("线框", &v.wireframe);
    ImGui::SameLine();
    ImGui::Checkbox("骨骼", &v.skeleton);
    ImGui::SameLine();
    ImGui::Checkbox("法线图", &v.normal_maps);
    ImGui::SeparatorText("灯光");
    ImGui::SliderAngle("方位", &v.light_yaw, -180, 180);
    ImGui::SliderAngle("仰角", &v.light_pitch, -89, 89);
    ImGui::SliderFloat("强度", &v.light_intensity, 0, 6);
    ImGui::ColorEdit3("光色", v.light_color);
    ImGui::SliderFloat("环境光", &v.ambient, 0, 2);
    ImGui::ColorEdit3("天空", v.sky);
    ImGui::ColorEdit3("地面", v.ground);
    ImGui::SliderFloat("曝光", &v.exposure, 0.1f, 3);
    ImGui::ColorEdit3("背景", v.background);
}

void game_settings(AppState& app) {
    GameView& g = app.game_view;
    GameScene& s = app.scene;
    const char* views[] = {"最终画面", "G-buffer 底色", "G-buffer 法线", "G-buffer 高光遮罩", "G-buffer 光泽",
                           "材质 id", "HDR（不含 bloom）", "皮肤光照（模糊前）", "皮肤底色", "皮肤高光",
                           "bloom", "模板（皮肤/其他）"};
    static_assert(IM_ARRAYSIZE(views) == GameDebugCount);
    ImGui::Combo("视图", &g.debug_view, views, IM_ARRAYSIZE(views));
    ImGui::Checkbox("法线图", &g.normal_maps);
    ImGui::SameLine();
    ImGui::Checkbox("SSS", &g.sss);
    ImGui::SameLine();
    ImGui::Checkbox("bloom", &g.bloom);
    ImGui::SameLine();
    ImGui::Checkbox("色调曲线", &g.tone_curve);
    ImGui::Checkbox("骨骼", &app.view.skeleton);
    ImGui::SeparatorText("灯光（角色空间，指向光源）");
    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        char label[32];
        std::snprintf(label, sizeof(label), "方向 %d", i);
        ImGui::DragFloat3(label, s.lights[i].dir, 0.01f, -1, 1);
        std::snprintf(label, sizeof(label), "颜色 %d", i);
        ImGui::ColorEdit3(label, s.lights[i].color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        std::snprintf(label, sizeof(label), "高光/透光 %d", i);
        ImGui::SliderFloat(label, &s.lights[i].color[3], 0, 2);
        ImGui::PopID();
    }
    ImGui::ColorEdit3("半球 天空", s.hemi_sky, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
    ImGui::DragFloat3("半球 地面", s.hemi_ground, 0.005f, -1, 1);
    ImGui::SliderFloat("IBL 强度", &s.ibl_strength, 0, 3);
    ImGui::SliderFloat("曝光", &s.exposure, 0.1f, 3);
    ImGui::SliderFloat("bloom 强度", &s.bloom_scale, 0, 6);
    if (ImGui::Button("恢复抓帧灯光")) {
        s.reset_lights();
        s.ibl_strength = 1;
    }
    ImGui::ColorEdit3("背景", app.view.background);
    ImGui::TextDisabled("%s", s.dir.string().c_str());
    ImGui::TextDisabled("未移植：阴影、点光/聚光、SSAO、景深、LUT、雾");
}

void game_material(AppState& app, Part& part, int index) {
    GameScene& s = app.scene;
    const ModelMaterial& mat = part.model->materials[size_t(index)];
    GameMaterial& gm = s.material(part, index);
    ImGui::SeparatorText("游戏渲染");
    ImGui::TextWrapped("%s", gm.source.c_str());
    ImGui::Checkbox("隐藏", &gm.hidden);
    int family = int(gm.family);
    const char* families[int(GameFamily::Count)];
    for (int f = 0; f < int(GameFamily::Count); ++f)
        families[f] = family_name(GameFamily(f));
    if (ImGui::Combo("着色器族", &family, families, IM_ARRAYSIZE(families)))
        s.set_family(gm, GameFamily(family), mat, part.role == PartRole::Face);
    const char* current = gm.pbs >= 0 ? s.pbs[size_t(gm.pbs)].name.c_str() : "抓帧常量";
    if (ImGui::BeginCombo("PBS 类型", current)) {
        if (ImGui::Selectable("原值", gm.pbs == gm.original_pbs && gm.passes.size() == gm.original.size()))
            s.set_pbs(gm, -1);
        for (int i = 0; i < int(s.pbs.size()); ++i) {
            char label[96];
            std::snprintf(label, sizeof(label), "%s  #%d", s.pbs[size_t(i)].name.c_str(), s.pbs[size_t(i)].id);
            if (ImGui::Selectable(label, i == gm.pbs))
                s.set_pbs(gm, i);
        }
        ImGui::EndCombo();
    }
    for (auto& p : gm.passes) {
        const char* depth = gm.depth_from_submesh && p.blend ? "看 +0x70" : (p.depth_write ? "是" : "否");
        ImGui::TextDisabled("%s  深度写 %s  %s  事件 %d", p.blend ? "混合" : "不透明", depth,
                            p.cull_back ? "剔除背面" : "双面", p.event);
    }
}

void model_panel(AppState& app) {
    ImGui::SetNextWindowPos(ImVec2(1250, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(420, 900), ImGuiCond_FirstUseEver);
    ImGui::Begin("模型");
    auto& parts = app.character.parts();
    if (parts.empty()) {
        ImGui::TextDisabled("先选角色和服装");
        ImGui::End();
        return;
    }
    const auto& body_scale = app.character.body_scale();
    if (body_scale.empty()) {
        ImGui::TextDisabled("这个角色没有体型缩放（chr_data scale）");
    } else {
        ImGui::Checkbox("角色体型（chr_data scale）", &app.character.use_body_scale);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted("只缩放服装骨架，脸和头发不缩放；物理骨骼 OPT_ywrk_* 去掉缩放");
            for (auto& [name, s] : body_scale)
                ImGui::Text("%-22s %.3f %.3f %.3f", name.c_str(), s.x, s.y, s.z);
            ImGui::EndTooltip();
        }
    }
    app.inspect_part = std::clamp(app.inspect_part, 0, int(parts.size()) - 1);
    if (ImGui::BeginTabBar("parts")) {
        for (int i = 0; i < int(parts.size()); ++i)
            if (ImGui::BeginTabItem(role_name(parts[i].role))) {
                if (app.inspect_part != i) {
                    app.inspect_material = -1;
                    app.preview_slot = -1;
                }
                app.inspect_part = i;
                ImGui::EndTabItem();
            }
        ImGui::EndTabBar();
    }
    Part& part = parts[app.inspect_part];
    GltfModel& model = *part.model;
    ImGui::TextWrapped("%s", part.glb.c_str());
    ImGui::Text("节点 %d  蒙皮 %d  图元 %d  材质 %d  贴图 %d", int(model.nodes.size()), int(model.skins.size()),
                int(model.primitives.size()), int(model.materials.size()), int(model.images.size()));
    if (std::any_of(part.body_skin.begin(), part.body_skin.end(), [](char c) { return c != 0; })) {
        ImGui::TextUnformatted(part.body_base ? "身体底色：角色 bodybase" : "身体底色：服装自带");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("游戏用角色自己的 bodybase 换掉服装身体皮肤的底色贴图；\n"
                              "服装的 UV 布局（KAS_/MAR_ 一种，HON_ 一种）和角色不同时不换");
    }

    if (part.color_sets.size() >= 2) {
        if (part.color_set >= int(part.color_sets.size()))
            part.color_set = -1;
        const char* current = part.color_set < 0 ? "原来的" : part.color_sets[size_t(part.color_set)].name.c_str();
        if (ImGui::BeginCombo("配色", current)) {
            if (ImGui::Selectable("原来的", part.color_set < 0))
                part.color_set = -1;
            for (int s = 0; s < int(part.color_sets.size()); ++s)
                if (ImGui::Selectable(part.color_sets[size_t(s)].name.c_str(), s == part.color_set))
                    part.color_set = s;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("原来的是不套 ColorLis 的样子。\n"
                              "KAS_OWN_za_63_a 的 _02 是抓帧里的浅色蕾丝，_01 是白底黑蕾丝。");
    }

    if (!part.variants.empty()) {
        const std::string& current = model.mesh_names[part.variants[part.variant]];
        if (ImGui::BeginCombo("款式", current.c_str())) {
            for (int v = 0; v < int(part.variants.size()); ++v)
                if (ImGui::Selectable(model.mesh_names[part.variants[v]].c_str(), v == part.variant))
                    show_variant(part, v);
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("同一套服装的几种样子，游戏只显示其中一种");
    }

    if (ImGui::CollapsingHeader("网格", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (int m = 0; m < int(model.mesh_names.size()); ++m) {
            bool visible = false, any = false;
            for (size_t p = 0; p < model.primitives.size(); ++p)
                if (model.primitives[p].mesh == m) {
                    any = true;
                    visible |= !part.hidden[p];
                }
            if (!any)
                continue;
            ImGui::PushID(m);
            if (ImGui::Checkbox(model.mesh_names[m].c_str(), &visible))
                for (size_t p = 0; p < model.primitives.size(); ++p)
                    if (model.primitives[p].mesh == m)
                        part.hidden[p] = !visible;
            ImGui::PopID();
        }
    }

    if (ImGui::CollapsingHeader("材质", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginChild("materials", ImVec2(0, 150), ImGuiChildFlags_Borders);
        for (int i = 0; i < int(model.materials.size()); ++i) {
            const ModelMaterial& mat = model.materials[i];
            std::string meshes;
            for (auto& p : model.primitives)
                if (p.material == i && meshes.find(model.mesh_names[p.mesh]) == std::string::npos)
                    meshes += model.mesh_names[p.mesh] + " ";
            char label[200];
            static const char* alpha[] = {"", " [mask]", " [blend]"};
            std::snprintf(label, sizeof(label), "%s  MtrCol %d%s  %s", mat.name.c_str(), mat.tmc_material,
                          alpha[mat.alpha_mode], meshes.c_str());
            if (ImGui::Selectable(label, i == app.inspect_material)) {
                app.inspect_material = i == app.inspect_material ? -1 : i;
                app.preview_slot = -1;
            }
        }
        ImGui::EndChild();
        ImGui::TextDisabled("选中的材质在画面里以橙色高亮");
    }

    if (app.inspect_material >= 0 && app.inspect_material < int(model.materials.size())) {
        const ModelMaterial& mat = model.materials[app.inspect_material];
        if (app.render == RenderMode::Game && app.scene.loaded())
            game_material(app, part, app.inspect_material);
        ImGui::SeparatorText("贴图");
        for (int t = 0; t < int(mat.textures.size()); ++t) {
            const TextureRef& ref = mat.textures[t];
            char label[200];
            std::string file = ref.image >= 0 ? model.images[ref.image].path.filename().string() : "(未导出)";
            bool normal = ref.image >= 0 && model.images[ref.image].normal_map;
            std::snprintf(label, sizeof(label), "槽位 %d  uv %d  TMCL #%d  %s%s", ref.slot, ref.uv, ref.tmcl_texture,
                          file.c_str(), normal ? "  [法线]" : "");
            if (ImGui::Selectable(label, app.preview_slot == t))
                app.preview_slot = t;
        }
        if (app.preview_slot >= 0 && app.preview_slot < int(mat.textures.size())) {
            const TextureRef& ref = mat.textures[app.preview_slot];
            const Texture* tex = model.texture(ref.image, *app.renderer);
            if (tex) {
                const char* channels[] = {"RGB", "R", "G", "B", "A", "RGBA"};
                for (int c = 0; c < 6; ++c) {
                    if (c)
                        ImGui::SameLine();
                    ImGui::RadioButton(channels[c], &app.preview_channel, c);
                }
                ImGui::Text("%d x %d", tex->width, tex->height);
                if (ID3D11ShaderResourceView* srv = app.renderer->preview(tex, app.preview_channel, false))
                    ImGui::Image(ImTextureID(reinterpret_cast<intptr_t>(srv)), ImVec2(380, 380));
            }
        }
        if (ImGui::TreeNode("MtrCol 原始数值")) {
            for (size_t r = 0; r < mat.mtrcol.size(); ++r) {
                std::string line;
                char num[32];
                for (float v : mat.mtrcol[r]) {
                    std::snprintf(num, sizeof(num), "%.4g ", v);
                    line += num;
                }
                ImGui::Text("%2d: %s", int(r), line.c_str());
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("子网格头 submesh_raw")) {
            for (auto& p : model.primitives) {
                if (p.material != app.inspect_material)
                    continue;
                std::string line;
                char num[16];
                for (size_t k = 0; k < p.submesh_raw.size(); ++k) {
                    std::snprintf(num, sizeof(num), "%x%s", p.submesh_raw[k], k % 9 == 8 ? "\n" : " ");
                    line += num;
                }
                ImGui::Text("%s #%d", model.mesh_names[p.mesh].c_str(), p.submesh);
                ImGui::TextWrapped("%s", line.c_str());
            }
            ImGui::TreePop();
        }
    }
    ImGui::End();
}

}  // namespace

void reload_all_shaders(AppState& app) {
    bool ok = app.renderer->reload_shaders(app.shader_log);
    std::string log;
    if (!app.game.reload(*app.renderer, log))
        app.shader_log += log.empty() ? "游戏着色器编译失败\n" : log;
    else if (ok)
        app.shader_log.clear();
}

void select_character(AppState& app, int index) {
    if (index < 0 || index >= int(app.catalog.characters.size()))
        return;
    app.character_index = index;
    const CharacterEntry& ch = app.catalog.characters[index];
    auto& list = app.catalog.costumes[ch.row];
    auto first = [&](const char* kind) {
        // a costume with the character's own code reads better as the default than an OWN one
        std::string own = "_" + ch.code + "_";
        for (char& c : own)
            c = char(std::toupper(static_cast<unsigned char>(c)));
        const CostumeEntry* pick = nullptr;
        for (auto& e : list)
            if (e.kind == kind && (!pick || (e.tmc_name.find(own) != std::string::npos &&
                                             pick->tmc_name.find(own) == std::string::npos)))
                pick = &e;
        return pick ? pick->glb : std::string();
    };
    app.costume_glb = first("cos");
    app.hair_glb = first("hair");
    app.status.clear();
    app.character.set_bust_character(ch.char_id, ch.colliders);
    auto scale = app.catalog.body_scales.find(ch.char_id);
    app.character.set_body_scale(scale != app.catalog.body_scales.end() ? scale->second
                                                                        : std::map<int, std::array<float, 3>>{});
    app.character.set_body_base(ch.body_base.empty() ? std::filesystem::path() : app.catalog.resolve(ch.body_base),
                                ch.body_layout, *app.renderer);
    app.character.set_eye_limits(ch.eye);
    app.character.reset_look();
    app.character.set_blush_color(ch.flush);
    app.character.reset_blush();
    if (app.blush)
        app.character.blush(true);
    if (app.scene.loaded())
        app.scene.set_skin(ch.skin, ch.skin_sss, *app.renderer);
    load_part(app, PartRole::Costume, app.costume_glb);
    load_part(app, PartRole::Hair, app.hair_glb);
    load_part(app, PartRole::Face, ch.face_glb);
    select_motion(app, -1);
    frame_camera(app);
}

void frame_camera(AppState& app) {
    // bone positions of all parts: vertex bounds of the face and hair are in their own space.
    // The bind pose has the hips at the origin; motions stand the character on y = 0.
    pose_character(app);
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (auto& s : app.character.skeleton())
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min({lo[c], s.from[c], s.to[c]});
            hi[c] = std::max({hi[c], s.from[c], s.to[c]});
        }
    float height = hi[1] - lo[1];
    if (height <= 0)
        return;
    hi[1] += height * 0.08f;  // top of the head is past the last head bone
    for (int c = 0; c < 3; ++c)
        app.camera.target[c] = (lo[c] + hi[c]) * 0.5f;
    float extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});  // lying and sitting poses
    app.camera.distance = extent * 0.58f / std::tan(app.camera.fov * 0.5f);
    app.camera.yaw = 0;
    app.camera.pitch = 0.05f;
}

void draw_ui(AppState& app) {
    character_panel(app);
    motion_panel(app);
    view_panel(app);
    model_panel(app);
    app.scroll_to_selection = false;
    if (!app.status.empty()) {
        ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->Size.x * 0.5f, vp->Size.y - 10), ImGuiCond_Always, ImVec2(0.5f, 1));
        ImGui::Begin("状态", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar);
        ImGui::TextUnformatted(app.status.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x"))
            app.status.clear();
        ImGui::End();
    }
}
