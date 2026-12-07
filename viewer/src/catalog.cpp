#include "catalog.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

int CsvTable::column(const std::string& name) const {
    auto it = std::find(header.begin(), header.end(), name);
    return it == header.end() ? -1 : int(it - header.begin());
}

static std::vector<std::string> split_line(const std::string& line) {
    std::vector<std::string> out;
    std::string field;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                field += '"';
                ++i;
            } else if (c == '"') {
                quoted = false;
            } else {
                field += c;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            out.push_back(field);
            field.clear();
        } else if (c != '\r') {
            field += c;
        }
    }
    out.push_back(field);
    return out;
}

bool read_csv(const std::filesystem::path& path, CsvTable& table, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path.string();
        return false;
    }
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
            line.erase(0, 3);
        auto fields = split_line(line);
        if (first) {
            table.header = fields;
            first = false;
        } else if (!line.empty()) {
            fields.resize(table.header.size());
            table.rows.push_back(std::move(fields));
        }
    }
    return true;
}

static int to_int(const std::string& text) {
    try {
        return std::stoi(text);
    } catch (...) {
        return 0;
    }
}

bool Catalog::load(const std::filesystem::path& dir, std::string& error) {
    out_dir = dir;
    auto catalog = dir / "catalog";
    CsvTable chars, cos, sets, mots;
    if (!read_csv(catalog / "characters.csv", chars, error) || !read_csv(catalog / "char_costumes.csv", cos, error) ||
        !read_csv(catalog / "motion_sets.csv", sets, error))
        return false;
    if (!read_csv(catalog / "motions.csv", mots, error))
        mots = {};  // optional: run tools\export_motion.py

    int c_row = chars.column("row"), c_id = chars.column("char_id"), c_code = chars.column("code"),
        c_face = chars.column("face_glb"), c_effect = chars.column("effect_glb");
    for (auto& r : chars.rows) {
        if (r[c_face].empty())
            continue;  // the default chrall row has no face
        characters.push_back({to_int(r[c_row]), c_id >= 0 ? to_int(r[c_id]) : 0, r[c_code], r[c_face],
                              c_effect >= 0 ? r[c_effect] : ""});
    }

    // optional: run tools\export_bodybase.py
    CsvTable bases;
    std::string base_error;
    if (read_csv(catalog / "bodybase.csv", bases, base_error)) {
        int b_row = bases.column("row"), b_layout = bases.column("layout"), b_png = bases.column("png"),
            b_skin = bases.column("skin"), b_sss = bases.column("skin_sss"), b_eye = bases.column("eye"),
            b_flush = bases.column("flush");
        auto floats = [](const std::string& text) {
            std::vector<float> out;
            std::istringstream in(text);
            for (float v; in >> v;)
                out.push_back(v);
            return out;
        };
        for (auto& r : bases.rows)
            for (auto& ch : characters)
                if (b_row >= 0 && ch.row == to_int(r[b_row])) {
                    ch.body_base = r[b_png];
                    ch.body_layout = r[b_layout];
                    if (b_skin >= 0 && b_sss >= 0) {
                        ch.skin = floats(r[b_skin]);
                        ch.skin_sss = floats(r[b_sss]);
                    }
                    if (b_eye >= 0)
                        ch.eye = floats(r[b_eye]);
                    if (b_flush >= 0)
                        ch.flush = floats(r[b_flush]);
                }
    }

    // optional: run tools\export_ywcl.py
    CsvTable cols;
    std::string col_error;
    if (read_csv(catalog / "body_colliders.csv", cols, col_error)) {
        int l_row = cols.column("row"), l_bone = cols.column("bone"), l_shape = cols.column("shape"),
            l_bits = cols.column("bits"), l_pos = cols.column("pos"), l_quat = cols.column("quat"),
            l_size = cols.column("size"), l_axis = cols.column("axis");
        auto values = [](const std::string& text, float* out, int n) {
            std::istringstream in(text);
            for (int i = 0; i < n && in >> out[i]; ++i) {
            }
        };
        if (l_row >= 0 && l_bone >= 0 && l_shape >= 0 && l_bits >= 0 && l_pos >= 0 && l_quat >= 0 && l_size >= 0 &&
            l_axis >= 0)
            for (auto& r : cols.rows) {
                BodyCollider c;
                c.bone = r[l_bone];
                c.shape = r[l_shape] == "box" ? BodyCollider::Box
                          : r[l_shape] == "capsule" ? BodyCollider::Capsule : BodyCollider::Sphere;
                c.bits = uint32_t(std::stoul(r[l_bits], nullptr, 16));
                values(r[l_pos], c.pos.data(), 3);
                values(r[l_quat], c.quat.data(), 4);
                values(r[l_size], c.size.data(), 3);
                values(r[l_axis], c.axis.data(), 3);
                for (auto& ch : characters)
                    if (ch.row == to_int(r[l_row]))
                        ch.colliders.push_back(c);
            }
    }

    // optional (tools\chr_data.py): id = (body part << 16) | character, then three float bit patterns
    CsvTable scales;
    std::string scale_error;
    if (read_csv(dir / "chr_data" / "scale.csv", scales, scale_error)) {
        int s_id = scales.column("id"), s_w = scales.column("w1");
        for (auto& r : scales.rows) {
            if (s_id < 0 || s_w < 0 || s_w + 2 >= int(r.size()))
                break;
            uint32_t id = uint32_t(std::stoul(r[s_id], nullptr, 16));
            std::array<float, 3> s;
            for (int k = 0; k < 3; ++k) {
                uint32_t bits = uint32_t(std::stoul(r[s_w + k], nullptr, 16));
                std::memcpy(&s[k], &bits, 4);
            }
            body_scales[int(id & 0xffff)][int(id >> 16)] = s;
        }
    }

    int k_char = cos.column("char"), k_kind = cos.column("kind"), k_number = cos.column("number"),
        k_name = cos.column("tmc_name"), k_glb = cos.column("glb");
    std::map<int, std::set<std::string>> seen;
    for (auto& r : cos.rows) {
        int ch = to_int(r[k_char]);
        if (r[k_glb].empty() || !seen[ch].insert(r[k_kind] + r[k_glb]).second)
            continue;  // one entry per model; several cos rows can point at the same costume
        costumes[ch].push_back({r[k_kind], to_int(r[k_number]), r[k_name], r[k_glb]});
    }
    for (auto& [ch, list] : costumes)
        std::stable_sort(list.begin(), list.end(),
                         [](const CostumeEntry& a, const CostumeEntry& b) { return a.tmc_name < b.tmc_name; });

    int m_hash = mots.column("hash"), m_file = mots.column("file");
    for (auto& r : mots.rows)
        motion_files[r[m_hash]] = r[m_file];

    // optional: run tools\motion_clips.py
    CsvTable keys, clips;
    std::string clip_error;
    if (read_csv(catalog / "clip_keys.csv", keys, clip_error)) {
        int c_hash = keys.column("hash"), c_bank = keys.column("bank"), c_keys = keys.column("keys");
        for (auto& r : keys.rows) {
            ClipKeys& file = clip_keys[r[c_hash]];
            size_t bank = size_t(to_int(r[c_bank]));
            if (file.size() <= bank)
                file.resize(bank + 1);
            std::istringstream in(r[c_keys]);
            for (std::string pair; in >> pair;) {
                size_t colon = pair.find(':');
                if (colon != std::string::npos)
                    file[bank][uint32_t(std::stoul(pair.substr(0, colon)))] = to_int(pair.substr(colon + 1));
            }
        }
    }
    std::map<std::string, const std::vector<std::string>*> clip_of;
    if (read_csv(catalog / "motion_clips.csv", clips, clip_error)) {
        int m_id = clips.column("id");
        for (auto& r : clips.rows)
            clip_of[r[m_id]] = &r;
    }
    int c_clip = clips.column("clip"), c_next = clips.column("next"), c_found = clips.column("found"),
        c_program = clips.column("program"), c_loop = clips.column("loop"), c_faces = clips.column("faces");

    int s_char = sets.column("char"), s_row = sets.column("row"), s_id = sets.column("id"),
        s_banks = sets.column("banks"), s_kinds = sets.column("kinds");
    for (auto& r : sets.rows) {
        MotionSet set;
        set.row = to_int(r[s_row]);
        set.id = r[s_id];
        std::istringstream hashes(r[s_banks]), kinds(r[s_kinds]);
        std::string hash, kind;
        while (hashes >> hash) {
            if (!(kinds >> kind))
                kind = "?";
            set.banks.push_back({hash, kind});
        }
        auto clip = clip_of.find(set.id);
        if (clip != clip_of.end()) {
            const auto& c = *clip->second;
            set.clip = to_int(c[c_clip]);
            set.next = c[c_next].empty() ? -1 : to_int(c[c_next]);
            set.clip_missing = c[c_found] == "no";
            set.program = c[c_program];
            set.loop = c_loop >= 0 && c[c_loop] == "1";
            if (c_faces >= 0) {
                std::istringstream in(c[c_faces]);
                for (std::string pair; in >> pair;) {
                    size_t colon = pair.find(':');
                    if (colon != std::string::npos)
                        set.faces.push_back({to_int(pair.substr(0, colon)), to_int(pair.substr(colon + 1))});
                }
            }
        }
        motion_sets[to_int(r[s_char])].push_back(std::move(set));
    }

    // optional: run tools\pose_cards.py
    CsvTable cards;
    std::string card_error;
    if (read_csv(catalog / "pose_cards.csv", cards, card_error)) {
        int p_item = cards.column("item"), p_name = cards.column("name"), p_clip = cards.column("clip"),
            p_face = cards.column("face"), p_bank = cards.column("bank"), p_source = cards.column("source"),
            p_left = cards.column("hand_left"), p_right = cards.column("hand_right"),
            p_hand_bank = cards.column("hand_bank");
        for (auto& r : cards.rows) {
            if (r[p_clip].empty())
                continue;
            pose_bank = r[p_bank];
            PoseCard card{to_int(r[p_item]), r[p_name], to_int(r[p_clip]), r[p_face].empty() ? -1 : to_int(r[p_face])};
            if (p_hand_bank >= 0 && !r[p_hand_bank].empty()) {
                hand_bank = r[p_hand_bank];
                card.hands[0] = to_int(r[p_left]);
                card.hands[1] = to_int(r[p_right]);
            }
            card.source = r[p_source];
            pose_cards.push_back(std::move(card));
        }
        pose_card_count = int(cards.rows.size());
    }
    return true;
}
