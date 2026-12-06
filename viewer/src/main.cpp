// DOAXVV model viewer: costume + hair + face from out\models, official motion sets from out\motions.
#include "ui.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_sdl3.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

using namespace DirectX;
namespace fs = std::filesystem;

namespace {

// "section.key" -> value from paths.ini, then paths.local.ini, at the repository root (UTF-8)
std::map<std::string, std::string> read_paths() {
    std::map<std::string, std::string> values;
    auto trim = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    for (const char* name : {"paths.ini", "paths.local.ini"}) {
        std::ifstream in(fs::path(VIEWER_REPO_DIR) / name);
        std::string line, section;
        while (std::getline(in, line)) {
            if (line.rfind("\xEF\xBB\xBF", 0) == 0)
                line.erase(0, 3);
            line = trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#')
                continue;
            if (line.front() == '[' && line.back() == ']')
                section = trim(line.substr(1, line.size() - 2));
            else if (size_t eq = line.find('='); eq != std::string::npos)
                values[section + "." + trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
        }
    }
    return values;
}

// a configured path with %VAR% expanded; relative paths are relative to the repository root
fs::path configured_path(const std::map<std::string, std::string>& paths, const std::string& key,
                         const char* fallback) {
    auto it = paths.find(key);
    std::string value = it != paths.end() ? it->second : fallback;
    std::wstring raw = fs::path(reinterpret_cast<const char8_t*>(value.c_str())).wstring();
    std::wstring expanded(ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0), L'\0');
    ExpandEnvironmentStringsW(raw.c_str(), expanded.data(), DWORD(expanded.size()));
    expanded.resize(wcslen(expanded.c_str()));
    fs::path path(expanded);
    return path.is_absolute() ? path : fs::path(VIEWER_REPO_DIR) / path;
}

RENDERDOC_API_1_1_2* load_renderdoc(bool force, const fs::path& dll) {
    HMODULE module = GetModuleHandleA("renderdoc.dll");
    if (!module && force)
        module = LoadLibraryW(dll.c_str());
    if (!module)
        return nullptr;
    auto get_api = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
    RENDERDOC_API_1_1_2* api = nullptr;
    if (!get_api || !get_api(eRENDERDOC_API_Version_1_1_2, reinterpret_cast<void**>(&api)))
        return nullptr;
    return api;
}

XMVECTOR camera_eye(const CameraState& c) {
    XMVECTOR target = XMVectorSet(c.target[0], c.target[1], c.target[2], 1);
    XMVECTOR dir = XMVectorSet(std::cos(c.pitch) * std::sin(c.yaw), std::sin(c.pitch),
                               std::cos(c.pitch) * std::cos(c.yaw), 0);
    return XMVectorAdd(target, XMVectorScale(dir, c.distance));
}

void handle_camera(AppState& app, const SDL_Event& e) {
    CameraState& c = app.camera;
    if (e.type == SDL_EVENT_MOUSE_MOTION) {
        if (e.motion.state & SDL_BUTTON_LMASK) {
            c.yaw -= e.motion.xrel * 0.008f;
            c.pitch = std::clamp(c.pitch + e.motion.yrel * 0.008f, -1.5f, 1.5f);
        } else if (e.motion.state & (SDL_BUTTON_RMASK | SDL_BUTTON_MMASK)) {
            float scale = c.distance * 0.0015f;
            XMVECTOR eye = camera_eye(c);
            XMVECTOR target = XMVectorSet(c.target[0], c.target[1], c.target[2], 1);
            XMVECTOR forward = XMVector3Normalize(XMVectorSubtract(target, eye));
            XMVECTOR right = XMVector3Normalize(XMVector3Cross(forward, XMVectorSet(0, 1, 0, 0)));
            XMVECTOR up = XMVector3Cross(right, forward);
            target = XMVectorAdd(target, XMVectorScale(right, -e.motion.xrel * scale));
            target = XMVectorAdd(target, XMVectorScale(up, e.motion.yrel * scale));
            XMFLOAT3 t;
            XMStoreFloat3(&t, target);
            c.target[0] = t.x, c.target[1] = t.y, c.target[2] = t.z;
        }
    } else if (e.type == SDL_EVENT_MOUSE_WHEEL) {
        c.distance = std::clamp(c.distance * std::pow(0.9f, e.wheel.y), 0.05f, 50.0f);
    }
}

// The four corners at the middle of the photo view. The camera looks at CameraState::target,
// so that point is the center of the frame (camera slot +0x110).
void draw_photo_frame(float width, float height) {
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    float cx = width * 0.5f, cy = height * 0.5f;
    float s = 26.0f, arm = 10.0f;
    ImU32 col = IM_COL32(255, 255, 255, 220);
    ImVec2 corner[4] = {ImVec2(cx - s, cy - s), ImVec2(cx + s, cy - s), ImVec2(cx - s, cy + s), ImVec2(cx + s, cy + s)};
    ImVec2 hx[4] = {ImVec2(arm, 0), ImVec2(-arm, 0), ImVec2(arm, 0), ImVec2(-arm, 0)};
    ImVec2 hy[4] = {ImVec2(0, arm), ImVec2(0, arm), ImVec2(0, -arm), ImVec2(0, -arm)};
    for (int i = 0; i < 4; ++i) {
        draw->AddLine(corner[i], ImVec2(corner[i].x + hx[i].x, corner[i].y + hx[i].y), col, 1.5f);
        draw->AddLine(corner[i], ImVec2(corner[i].x + hy[i].x, corner[i].y + hy[i].y), col, 1.5f);
    }
}

void ensure_world(AppState& app) {
    if (app.beach_tried)
        return;
    app.beach_tried = true;
    fs::path dir = app.out_dir / "renderdoc" / "dmm_misaki_jianbang" / "scene";
    if (!app.beach.load(dir, *app.renderer, app.beach_error))
        return;
    app.stage.glb = "models/stage/VNK0/VNK0.glb";
    app.stage.role = PartRole::Extra;
    app.stage.model = std::make_shared<GltfModel>();
    fs::path glb = app.out_dir / fs::path(reinterpret_cast<const char8_t*>(app.stage.glb.c_str()));
    if (!app.stage.model->load(glb, *app.renderer, app.stage_error)) {
        if (app.stage_error.empty())
            app.stage_error = "打不开 " + glb.string();
        app.stage.model.reset();
        return;
    }
    app.stage_loaded = true;
}

void draw_skeleton(const AppState& app, const XMMATRIX& view_proj, float width, float height) {
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    auto project = [&](const float p[3], ImVec2& out) {
        XMVECTOR v = XMVector4Transform(XMVectorSet(p[0], p[1], p[2], 1), view_proj);
        float w = XMVectorGetW(v);
        if (w <= 0.001f)
            return false;
        out = ImVec2((XMVectorGetX(v) / w * 0.5f + 0.5f) * width, (0.5f - XMVectorGetY(v) / w * 0.5f) * height);
        return true;
    };
    for (auto& s : app.character.skeleton()) {
        ImVec2 a, b;
        if (project(s.from, a) && project(s.to, b)) {
            draw->AddLine(a, b, IM_COL32(80, 255, 120, 220), 1.5f);
            draw->AddCircleFilled(b, 2.0f, IM_COL32(255, 255, 255, 220));
        }
    }
}

void write_report(AppState& app, size_t draw_count, const std::vector<GameDrawItem>& game_items,
                  const fs::path& path) {
    FILE* f = _wfopen(path.wstring().c_str(), L"w");
    if (!f)
        return;
    std::fprintf(f, "status: %s\nshader: %s\n", app.status.c_str(), app.shader_log.c_str());
    const char* render_name = app.render == RenderMode::World ? "world" : app.render == RenderMode::Game ? "game" : "simple";
    const GameScene& shown = app.render == RenderMode::World ? app.beach : app.scene;
    std::fprintf(f, "render: %s, scene: %s\n", render_name,
                 shown.loaded() ? shown.dir.string().c_str() : app.scene_error.c_str());
    std::fprintf(f, "characters %d, motion files %d\n", int(app.catalog.characters.size()),
                 int(app.catalog.motion_files.size()));
    Character& character = app.character;
    for (auto& part : character.parts()) {
        int textured = 0;
        for (auto& img : part.model->images)
            textured += img.texture ? 1 : 0;
        const GltfModel& m = *part.model;
        std::fprintf(f, "part %s: nodes %d primitives %d materials %d images %d (loaded %d) bounds %.3f %.3f %.3f .. %.3f %.3f %.3f\n",
                     part.glb.c_str(), int(m.nodes.size()), int(m.primitives.size()), int(m.materials.size()),
                     int(m.images.size()), textured, m.bounds_min[0], m.bounds_min[1], m.bounds_min[2],
                     m.bounds_max[0], m.bounds_max[1], m.bounds_max[2]);
    }
    std::fprintf(f, "motion set %d, banks %d, clips %d, clip id %d frames %d, frame %.1f\n", app.motion_set,
                 int(character.banks().size()), int(character.clip_ids().size()), app.clip,
                 character.has_motion() ? character.clip_frames(app.clip) : 0, app.frame);
    int face = script_face(app);
    std::fprintf(f, "script face %d\n", face);
    for (auto& b : character.banks()) {
        bool scripted = b.kind == BankKind::Face && face >= 0 && b.keys && b.keys->count(uint32_t(face));
        const std::string& root = b.file->banks[b.bank].root;
        int shape = b.kind == BankKind::Hand ? character.hand_shapes[root.find("Right") != std::string::npos] : -1;
        std::fprintf(f, "bank %s %s: clip index %d\n", b.hash.substr(0, 12).c_str(), root.c_str(),
                     character.clip_index(b, shape >= 0 ? shape : scripted ? face : app.clip));
    }
    std::fprintf(f, "hand shapes %d %d\n", character.hand_shapes[0], character.hand_shapes[1]);
    if (Part* costume = character.part(PartRole::Costume))
        for (const char* name : {"MOT05_LeftHand", "MOT11_RightHand"}) {
            int node = costume->model->find_node(name);
            if (node >= 0 && size_t(node) < costume->world.size()) {
                const XMFLOAT4X4& w = costume->world[size_t(node)];
                std::fprintf(f, "%s at %.3f %.3f %.3f\n", name, w._41, w._42, w._43);
            }
        }
    std::fprintf(f, "body scale %s, %d bones:", character.use_body_scale ? "on" : "off",
                 int(character.body_scale().size()));
    for (auto& [name, s] : character.body_scale())
        std::fprintf(f, " %s %.3f %.3f %.3f;", name.c_str(), s.x, s.y, s.z);
    std::fprintf(f, "\n");
    if (app.bust)
        std::fprintf(f, "%s", character.bust().describe().c_str());
    std::fprintf(f, "draw items %d\n", int(draw_count));
    // one line per material of the game render mode: family, PBS type and where it came from
    std::vector<const GameMaterial*> listed;
    for (auto& item : game_items) {
        if (std::find(listed.begin(), listed.end(), item.material) != listed.end())
            continue;
        listed.push_back(item.material);
        const GameMaterial& m = *item.material;
        std::string where;
        for (auto& part : character.parts())
            for (auto& mat : part.model->materials)
                if (&app.scene.material(part, int(&mat - part.model->materials.data())) == item.material)
                    where = part.glb + " " + mat.name;
        std::fprintf(f, "game material %s: %s, pbs %s, passes %d, %s\n", where.c_str(), family_name(m.family),
                     m.pbs >= 0 ? app.scene.pbs[size_t(m.pbs)].name.c_str() : "-", int(m.passes.size()),
                     m.source.c_str());
    }
    float top[3] = {0, -1e9f, 0}, bottom[3] = {0, 1e9f, 0};
    for (auto& s : character.skeleton()) {
        if (s.to[1] > top[1])
            std::copy(s.to, s.to + 3, top);
        if (s.to[1] < bottom[1])
            std::copy(s.to, s.to + 3, bottom);
    }
    std::fprintf(f, "highest bone tip %.3f %.3f %.3f\n", top[0], top[1], top[2]);
    std::fprintf(f, "lowest bone tip %.3f %.3f %.3f\n", bottom[0], bottom[1], bottom[2]);
    std::fclose(f);
}

}  // namespace

int main(int argc, char** argv) {
    const auto paths = read_paths();
    fs::path out_dir = configured_path(paths, "paths.out", "out");
    fs::path shader_dir = VIEWER_SHADER_DIR;
    fs::path scene_dir;  // default: the Misaki capture under the out folder
    RenderMode render_mode = RenderMode::Game;
    int game_view = GameFinal;
    std::string start_costume, start_hair;  // glb relative to the out folder
    bool force_renderdoc = false;
    // --screenshot renders a few frames, writes the BMP plus a .txt report and exits (for scripted checks)
    fs::path screenshot;
    // --clip is a clip id; without it the motion set's own clip (motion_clips.csv) plays
    int start_row = 10, start_motion = -1, start_clip = -1, start_pose = -1, start_debug = 0, shot_frames = 20;
    float start_frame = 0, start_fov = 0, start_wet = -1;
    std::vector<std::string> hide_meshes;  // --hide-mesh, repeatable: mesh names hidden in every part
    bool show_ui = true, show_skeleton = false, camera_override = false, body_scale = true, start_home = false;
    bool start_physics = false;  // --physics: hair and cloth physics on (a screenshot then takes one step per frame)
    bool start_bust = false;     // --bust: body jiggle on, likewise
    CameraState camera;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        bool has_value = i + 1 < argc;
        if (arg == "--out" && has_value)
            out_dir = fs::path(reinterpret_cast<const char8_t*>(argv[++i]));
        else if (arg == "--shaders" && has_value)
            shader_dir = fs::path(reinterpret_cast<const char8_t*>(argv[++i]));
        else if (arg == "--scene" && has_value)
            scene_dir = fs::path(reinterpret_cast<const char8_t*>(argv[++i]));
        else if (arg == "--costume" && has_value)
            start_costume = argv[++i];
        else if (arg == "--hair" && has_value)
            start_hair = argv[++i];
        else if (arg == "--render" && has_value) {
            std::string mode = argv[++i];
            if (mode == "simple")
                render_mode = RenderMode::Simple;
            else if (mode == "world")
                render_mode = RenderMode::World;
            else
                render_mode = RenderMode::Game;
        }
        else if (arg == "--game-view" && has_value)
            game_view = std::atoi(argv[++i]);
        else if (arg == "--renderdoc")
            force_renderdoc = true;
        else if (arg == "--screenshot" && has_value)
            screenshot = fs::path(reinterpret_cast<const char8_t*>(argv[++i]));
        else if (arg == "--char" && has_value)
            start_row = std::atoi(argv[++i]);
        else if (arg == "--motion" && has_value)
            start_motion = std::atoi(argv[++i]);
        else if (arg == "--clip" && has_value)
            start_clip = std::atoi(argv[++i]);
        else if (arg == "--frame" && has_value)
            start_frame = float(std::atof(argv[++i]));
        else if (arg == "--debug" && has_value)
            start_debug = std::atoi(argv[++i]);
        else if (arg == "--camera" && i + 6 < argc) {
            camera_override = true;
            for (int k = 0; k < 3; ++k)
                camera.target[k] = float(std::atof(argv[++i]));
            camera.distance = float(std::atof(argv[++i]));
            camera.yaw = float(std::atof(argv[++i]));
            camera.pitch = float(std::atof(argv[++i]));
        } else if (arg == "--fov" && has_value)
            start_fov = float(std::atof(argv[++i]));
        else if (arg == "--wet" && has_value)
            start_wet = float(std::atof(argv[++i]));
        else if (arg == "--hide-mesh" && has_value)
            hide_meshes.push_back(argv[++i]);
        else if (arg == "--no-ui")
            show_ui = false;
        else if (arg == "--skeleton")
            show_skeleton = true;
        else if (arg == "--no-body-scale")
            body_scale = false;
        else if (arg == "--home")
            start_home = true;
        else if (arg == "--pose" && has_value)
            start_pose = std::atoi(argv[++i]);
        else if (arg == "--physics")
            start_physics = true;
        else if (arg == "--bust")
            start_bust = true;
        else if (arg == "--shot-frames" && has_value)
            shot_frames = std::max(1, std::atoi(argv[++i]));
    }
    if (scene_dir.empty())
        scene_dir = out_dir / "renderdoc" / "misaki" / "scene";

    AppState app;
    // RenderDoc has to hook D3D11 before the device is created
    app.renderdoc = load_renderdoc(
        force_renderdoc, configured_path(paths, "programs.renderdoc_dll", "C:\\Program Files\\RenderDoc\\renderdoc.dll"));
    if (app.renderdoc) {
        std::string capture = (out_dir / "captures" / "viewer").string();
        fs::create_directories(fs::path(capture).parent_path());
        app.renderdoc->SetCaptureFilePathTemplate(capture.c_str());
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "doaxvv_viewer", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("DOAXVV Viewer", 1680, 1000, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "doaxvv_viewer", SDL_GetError(), nullptr);
        return 1;
    }
    HWND hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);

    Renderer renderer;
    renderer.shader_dir = shader_dir;
    std::string error;
    if (!renderer.init(hwnd, width, height, error)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "doaxvv_viewer", error.c_str(), window);
        return 1;
    }
    app.renderer = &renderer;
    app.out_dir = out_dir;
    reload_all_shaders(app);
    app.render = render_mode;
    app.game_view.debug_view = std::clamp(game_view, 0, int(GameDebugCount) - 1);
    if (!app.scene.load(scene_dir, renderer, app.scene_error) && app.render == RenderMode::Game)
        app.render = RenderMode::Simple;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "doaxvv_viewer.ini";
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    float dpi = SDL_GetWindowDisplayScale(window);
    if (dpi <= 0)
        dpi = 1;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().ScaleAllSizes(dpi);
    ImGui::GetStyle().FontScaleDpi = dpi;
    if (fs::exists("C:\\Windows\\Fonts\\msyh.ttc"))
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 16.0f);
    ImGui_ImplSDL3_InitForD3D(window);
    ImGui_ImplDX11_Init(renderer.device(), renderer.context());

    app.character.bust().load_table(out_dir / "catalog" / "ywrk_chartab.bin");
    if (!app.catalog.load(out_dir, error))
        app.status = error;
    else if (!app.catalog.characters.empty()) {
        int start = 0;
        for (int i = 0; i < int(app.catalog.characters.size()); ++i)
            if (app.catalog.characters[i].row == start_row)
                start = i;
        select_character(app, start);
        if (!start_costume.empty())
            load_part(app, PartRole::Costume, start_costume);
        if (!start_hair.empty())
            load_part(app, PartRole::Hair, start_hair);
        if (start_motion >= 0)
            select_motion(app, start_motion);
        for (Part& part : app.character.parts())
            for (size_t p = 0; p < part.model->primitives.size(); ++p) {
                const std::string& mesh = part.model->mesh_names[size_t(part.model->primitives[p].mesh)];
                if (std::find(hide_meshes.begin(), hide_meshes.end(), mesh) != hide_meshes.end())
                    part.hidden[p] = 1;
            }
    }
    if (start_home && !home_idle(app))
        app.status = "--home: no motion set of this character has clip 11";
    if (start_pose >= 0 && !select_pose(app, start_pose))
        app.status = "--pose: no pose_cards.csv or no face bank with expression 7031";
    if (start_clip >= 0)
        app.clip = start_clip;
    app.frame = start_frame;
    if (start_motion >= 0 || start_home || start_pose >= 0)
        frame_camera(app);
    app.view.debug_mode = start_debug;
    app.view.skeleton = show_skeleton;
    app.character.use_body_scale = body_scale;
    if (camera_override)
        app.camera = camera;
    if (start_fov > 0)
        app.camera.fov = start_fov;
    if (start_wet >= 0) {
        app.wet = true;
        app.wet_amount = std::min(start_wet, 1.0f);
    }
    if (!screenshot.empty())
        app.playing = false;
    app.physics = start_physics;
    app.bust = start_bust;
    int frame_number = 0;

    std::vector<XMFLOAT4X4> joints;
    std::vector<DrawItem> items;
    std::vector<GameDrawItem> game_items;
    uint64_t last = SDL_GetTicksNS();
    uint64_t last_poll = last;
    bool running = true;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT ||
                (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(window)))
                running = false;
            else if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                width = e.window.data1, height = e.window.data2;
                renderer.resize(width, height);
            } else if (e.type == SDL_EVENT_KEY_DOWN && !io.WantCaptureKeyboard) {
                if (e.key.key == SDLK_F5)
                    reload_all_shaders(app);
                else if (e.key.key == SDLK_F11 && app.renderdoc)
                    app.renderdoc->TriggerCapture();
                else if (e.key.key == SDLK_SPACE)
                    app.playing = !app.playing;
                else if (e.key.key == SDLK_F)
                    frame_camera(app);
                else if (e.key.key == SDLK_TAB)
                    show_ui = !show_ui;
            }
            if ((e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_WHEEL) && !io.WantCaptureMouse)
                handle_camera(app, e);
        }
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(50);
            continue;
        }

        uint64_t now = SDL_GetTicksNS();
        float dt = float(double(now - last) * 1e-9);
        last = now;
        if (now - last_poll > 500'000'000ull) {
            last_poll = now;
            std::string log;
            if (renderer.poll_shaders(log))
                reload_all_shaders(app);
        }

        bool moving = app.character.has_motion();
        if (moving) {
            int frames = app.character.clip_frames(app.clip);
            if (app.playing && frames > 1) {
                app.frame += dt * app.fps * app.speed;
                const MotionSet* set = current_motion_set(app);
                if (app.frame >= float(frames - 1) && app.follow_script && set && app.clip == set->clip &&
                    !set->loop && set->next >= 0 && set->next != set->clip) {
                    app.clip = set->next;
                    app.frame = 0;
                } else {
                    app.frame = std::fmod(app.frame, float(frames - 1));
                }
            }
        }
        pose_character(app);
        const CameraState& cam = app.camera;
        XMVECTOR eye = camera_eye(cam);
        XMFLOAT3 eye3_look;
        XMStoreFloat3(&eye3_look, eye);
        // neck and head before physics, so hair is simulated on the turned head.
        // Photo mode is the game's free camera (FUN_1421447c0, DAT_143ce63b4): the character looks at the frame.
        app.character.look_at(eye3_look.x, eye3_look.y, eye3_look.z, app.view.photo);
        simulate_physics(app, dt, screenshot.empty() ? -1 : 1);
        if (app.render == RenderMode::World)
            ensure_world(app);
        XMMATRIX view = XMMatrixLookAtRH(eye, XMVectorSet(cam.target[0], cam.target[1], cam.target[2], 1),
                                         XMVectorSet(0, 1, 0, 0));
        float near_plane = app.render == RenderMode::World ? 0.05f : std::max(0.005f, cam.distance * 0.01f);
        float far_plane = app.render == RenderMode::World ? 8000.0f : 200.0f;
        XMMATRIX proj = XMMatrixPerspectiveFovRH(cam.fov, float(width) / float(std::max(height, 1)),
                                                 near_plane, far_plane);
        XMMATRIX view_proj = XMMatrixMultiply(view, proj);

        const ViewSettings& v = app.view;
        FrameConstants frame;
        XMStoreFloat4x4(&frame.view_proj, view_proj);
        XMFLOAT3 eye3;
        XMStoreFloat3(&eye3, eye);
        frame.camera_pos = XMFLOAT4(eye3.x, eye3.y, eye3.z, 1);
        // light direction is relative to the camera yaw so the lit side follows the orbit
        float yaw = cam.yaw + v.light_yaw;
        frame.light_dir = XMFLOAT4(std::cos(v.light_pitch) * std::sin(yaw), std::sin(v.light_pitch),
                                   std::cos(v.light_pitch) * std::cos(yaw), v.light_intensity);
        frame.light_color = XMFLOAT4(v.light_color[0], v.light_color[1], v.light_color[2], v.ambient);
        frame.sky_color = XMFLOAT4(v.sky[0], v.sky[1], v.sky[2], v.normal_maps ? 1.0f : 0.0f);
        frame.ground_color = XMFLOAT4(v.ground[0], v.ground[1], v.ground[2], v.exposure);
        frame.debug_mode = v.debug_mode;
        frame.debug_slot = v.debug_slot;
        frame.debug_channel = v.debug_channel;

        const ModelMaterial* highlight = nullptr;
        auto& parts = app.character.parts();
        if (app.inspect_part >= 0 && app.inspect_part < int(parts.size()) && app.inspect_material >= 0 &&
            app.inspect_material < int(parts[app.inspect_part].model->materials.size()))
            highlight = &parts[app.inspect_part].model->materials[app.inspect_material];

        joints.clear();
        items.clear();
        game_items.clear();
        float clear[4] = {v.background[0], v.background[1], v.background[2], 1};
        bool world = app.render == RenderMode::World && app.beach.loaded() && app.game.ready();
        bool game_mode = app.render == RenderMode::Game && app.scene.loaded() && app.game.ready();
        if (world || game_mode) {
            GameScene& shown = world ? app.beach : app.scene;
            app.game.gather(app.character, shown, renderer, view, joints, game_items, highlight,
                            app.wet ? app.wet_amount : -1);
            if (world && app.stage_loaded) {
                XMMATRIX place = XMMatrixTranslation(-shown.origin[0], -shown.origin[1], -shown.origin[2]) *
                                 XMMatrixRotationY(-shown.yaw);
                app.game.append_part(app.stage, shown, renderer, view, place, joints, game_items);
            }
            renderer.upload_joints(joints);
            GameFrameConstants game{};
            XMStoreFloat4x4(&game.view_proj, view_proj);
            XMStoreFloat4x4(&game.inv_view_proj, XMMatrixInverse(nullptr, view_proj));
            game.camera_pos = frame.camera_pos;
            XMFLOAT3 forward;
            XMStoreFloat3(&forward, XMVector3Normalize(XMVectorSubtract(
                                        XMVectorSet(cam.target[0], cam.target[1], cam.target[2], 1), eye)));
            game.camera_forward = XMFLOAT4(forward.x, forward.y, forward.z, 0);
            shown.fill_frame(game);
            if (world) {
                // Beach frame splits: gShadowCsScaleAndSplit[0..2].w = 5.8, 16, 131.1.
                // Full shadow keeps 0.38 of the sun (1 + gShadowDensityFactor.xyz).
                const float splits[4] = {0.3f, 5.8f, 16.0f, 131.1f};
                game.shadow_splits = {splits[1], splits[2], splits[3], 0};
                // Character branch uses density [0]; the stage sun uses [1]; the other two stage
                // lights use the dot-density. Values from this frame's gGlobalParam.
                game.shadow_character = {-0.83f, -0.90f, -0.92f, 1.f};
                game.shadow_sun = {-0.6208f, -0.6144f, -0.6208f, 1.f};
                game.shadow_fill = {-0.43456f, -0.43008f, -0.43456f, 1.f};
                XMVECTOR to_light = XMVector3Normalize(XMLoadFloat4(&game.env_light_dir[0]));
                if (XMVectorGetX(XMVector3LengthSq(to_light)) < 0.25f)
                    to_light = XMVectorSet(0.3f, 0.9f, 0.3f, 0);
                XMVECTOR up = std::fabs(XMVectorGetY(to_light)) > 0.85f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
                XMMATRIX inv_view = XMMatrixInverse(nullptr, view);
                float aspect = float(width) / float(std::max(height, 1));
                float tan_y = std::tan(cam.fov * 0.5f), tan_x = tan_y * aspect;
                for (int cascade = 0; cascade < 3; ++cascade) {
                    float n = splits[cascade], f = splits[cascade + 1];
                    XMVECTOR corners[8], center = XMVectorZero();
                    int k = 0;
                    for (float d : {n, f})
                        for (float sx : {-1.f, 1.f})
                            for (float sy : {-1.f, 1.f}) {
                                corners[k] = XMVector3TransformCoord(
                                    XMVectorSet(sx * tan_x * d, sy * tan_y * d, -d, 1), inv_view);
                                center = XMVectorAdd(center, corners[k]);
                                ++k;
                            }
                    center = XMVectorScale(center, 0.125f);
                    float radius = 0.5f;
                    for (auto corner : corners)
                        radius = std::max(radius, XMVectorGetX(XMVector3Length(XMVectorSubtract(corner, center))));
                    XMVECTOR light_center = XMVector3TransformCoord(center, XMMatrixLookAtRH(
                        XMVectorAdd(center, XMVectorScale(to_light, radius + 50)), center, up));
                    float texel = (2 * radius) / 2048.f;
                    float cx = std::floor(XMVectorGetX(light_center) / texel) * texel;
                    float cy = std::floor(XMVectorGetY(light_center) / texel) * texel;
                    XMMATRIX light_view = XMMatrixLookAtRH(XMVectorAdd(center, XMVectorScale(to_light, radius + 50)), center, up);
                    XMMATRIX light_proj = XMMatrixOrthographicOffCenterRH(
                        cx - radius, cx + radius, cy - radius, cy + radius, 1, radius * 2 + 100);
                    XMStoreFloat4x4(&game.shadow_vp[cascade], XMMatrixMultiply(light_view, light_proj));
                }
            }
            game.depth_param.x = near_plane;
            game.depth_param.y = far_plane;
            game.depth_param.z = 2 * std::tan(cam.fov * 0.5f);
            const GameView& g = app.game_view;
            game.debug_view = uint32_t(g.debug_view);
            game.flags = (g.normal_maps ? GameUseNormalMaps : 0) | (g.tone_curve ? GameToneCurve : 0) |
                         (g.bloom ? GameBloom : 0) | (g.sss ? GameSss : 0) | (world ? GameShadow : 0);
            app.game.render(renderer, shown, game_items, game, v.background);
        } else if (app.render == RenderMode::World) {
            renderer.begin_frame(clear);
        } else {
            app.character.gather(renderer, view, joints, items, v.debug_slot, highlight, app.wet ? app.wet_amount : 0);
            renderer.upload_joints(joints);
            renderer.begin_frame(clear);
            renderer.draw_scene(items, frame, v.wireframe);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        if (show_ui)
            draw_ui(app);
        if (app.view.skeleton)
            draw_skeleton(app, view_proj, io.DisplaySize.x, io.DisplaySize.y);
        if (app.view.photo)
            draw_photo_frame(io.DisplaySize.x, io.DisplaySize.y);
        ImGui::Render();
        renderer.begin_ui();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if (!screenshot.empty() && ++frame_number == shot_frames) {
            renderer.save_backbuffer(screenshot);
            write_report(app, items.size() + game_items.size(), game_items,
                         fs::path(screenshot).replace_extension(".txt"));
            running = false;
        }
        renderer.present(app.view.vsync);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    app.character = Character();
    renderer.shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
