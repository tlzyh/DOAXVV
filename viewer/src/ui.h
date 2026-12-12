// Application state and the ImGui panels.
#pragma once

#include "catalog.h"
#include "character.h"
#include "game_renderer.h"
#include "renderer.h"

#include <renderdoc_app.h>

#include <string>

struct ViewSettings {
    float light_yaw = 0.6f, light_pitch = 0.7f;
    float light_intensity = 2.2f;
    float light_color[3] = {1.0f, 0.97f, 0.92f};
    float ambient = 0.55f;
    float sky[3] = {0.75f, 0.82f, 1.0f};
    float ground[3] = {0.45f, 0.40f, 0.38f};
    float exposure = 1.0f;
    float background[3] = {0.18f, 0.19f, 0.22f};
    bool normal_maps = true;
    bool wireframe = false;
    bool skeleton = false;
    int debug_mode = 0;
    int debug_slot = 0;
    int debug_channel = 0;
    bool vsync = true;
    // 摄影模式: FUN_1421447c0 with DAT_143ce63b4. The character looks at the frame center.
    bool photo = false;
};

enum class RenderMode { Simple, Game };

// 手型: the motion's own hand banks, fixed shapes of the hand shape file, or the bind pose
enum class HandMode { Follow, Fixed, Bind };

// game render mode: lights and post-processing of a RenderDoc capture (阶段总结.md 14)
struct GameView {
    int debug_view = GameFinal;
    bool normal_maps = true, tone_curve = true, bloom = true, sss = true;
};

struct CameraState {
    float yaw = 0.0f, pitch = 0.1f, distance = 2.6f;
    float target[3] = {0.0f, 0.95f, 0.0f};
    float fov = 0.6f;
};

struct AppState {
    Renderer* renderer = nullptr;
    Catalog catalog;
    Character character;
    ViewSettings view;
    CameraState camera;
    RenderMode render = RenderMode::Game;
    GameScene scene;
    GameRenderer game;
    GameView game_view;
    std::string scene_error;

    int character_index = -1;
    std::string costume_glb, hair_glb;
    // 湿身: wet cloth only (story scenes use 0.75); off keeps the captured values
    bool wet = false;
    float wet_amount = 0.75f;
    // 出汗: skin gSkinSweatParameter.xy = (1, 0), the watering-can frame. z and w stay captured.
    bool sweat = false;
    // 满破滑落: COS_BREAK_DISP_TYPE 1 (and its children) instead of type 0, when the costume has a type 1 node.
    bool swimsuit_slip = false;
    // 脸红: FacialFlushPattern 2 on, pattern 3 off (FUN_14221a7dd / FUN_142619c60)
    bool blush = false;
    // 眨眼: FUN_142617a00. Off by default so a still frame stays on the expression.
    bool blink = false;
    char filter[64] = {};

    int motion_set = -1;
    int clip = 0;  // clip id (motion_clips.csv), each bank maps it to its own clip index
    float frame = 0;
    bool playing = true;
    bool animate = true;
    // 按游戏脚本: script expressions (df) and, for scripts that do not loop, going on with their next clip (d3)
    bool follow_script = true;
    int face_override = -1;  // fixed expression (face clip id) instead of the script's, -1 = none
    // 姿势库: the generic pose bank is loaded instead of a motion set (motion_set = -1)
    bool pose_library = false;
    bool pose_named_only = false;
    char pose_filter[64] = {};
    HandMode hand_mode = HandMode::Follow;
    int hands[2] = {0, 0};   // left, right fixed shape
    bool own_hands = false;  // the motion set has hand banks of its own (跟随动作)
    bool scroll_to_selection = false;  // a ◀ ▶ button changed a list's selection
    float speed = 1.0f;
    float fps = 60.0f;

    // 头发和布料物理: game frames at 60 per second of real time; wind approximates the home screen's
    bool physics = false;
    bool wind = true;
    bool bust = false;  // 身体晃动: BustControl on the costume's YWRKCLS chains
    float physics_time = 0, physics_carry = 0;

    int inspect_part = 0;
    int inspect_material = -1;
    int preview_slot = -1;
    int preview_channel = 5;

    std::string status;
    std::string shader_log;
    RENDERDOC_API_1_1_2* renderdoc = nullptr;
};

void select_character(AppState& app, int index);
// glb relative to the out folder, empty removes the part
void load_part(AppState& app, PartRole role, const std::string& glb);
// index into the character's motion_sets list, -1 = bind pose
void select_motion(AppState& app, int index);
const MotionSet* current_motion_set(const AppState& app);
// the script's expression at the current frame (face clip id, -1 = none) and the frame it started at
int script_face(const AppState& app, int* start = nullptr);
// poses the character at the current clip and frame, with the script's expression
void pose_character(AppState& app);
// with app.physics or app.bust: game frames for seconds of real time (fixed_steps >= 0 overrides the count)
void simulate_physics(AppState& app, float seconds, int fixed_steps = -1);
// 主页待机 (captured on Misaki, 阶段总结.md 10.6.1): body clip 11 looping and expression 7034.
// Characters whose body banks have no clip 11 (kas, aya, kok, htm, hel) play the long clip in their
// most-used body bank whose frame 0 is closest to Misaki's. False leaves the current motion alone.
bool home_idle(AppState& app);
// 姿势库: a clip of the generic pose bank (pose cards, 阶段总结.md 10.7) with the character's face bank,
// the card's expression if it was matched, else 7031; false without pose_cards.csv or a face bank
bool select_pose(AppState& app, int clip);
// passes hand_mode and hands on to the character
void apply_hands(AppState& app);
// fits the costume's bind-pose bounds into view
void frame_camera(AppState& app);
void draw_ui(AppState& app);
// simple + game mode shaders; errors go to app.shader_log
void reload_all_shaders(AppState& app);
