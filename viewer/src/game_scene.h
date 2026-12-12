// Lighting, IBL, post-processing parameters and per-material draw setup of one RenderDoc capture,
// written by tools\rdc_scene.py into out\renderdoc\<name>\scene (阶段总结.md 14).
#pragma once

#include "character.h"
#include "json.h"
#include "renderer.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

enum class GameFamily { Cloth, ClothFlat, WetCloth, Skin, Hair, Pbs, Count };
const char* family_name(GameFamily family);
inline bool is_deferred(GameFamily f) { return f <= GameFamily::Skin; }

enum GameDrawFlags : uint32_t {
    GameNormalMap = 1,
    GameSpecMap = 2,
    GameSpecAlbedo = 4,
    GameReflectionMap = 8,
    GameDiffuseOnly = 16,
    GameHighlight = 32,
};

enum GameFrameFlags : uint32_t { GameUseNormalMaps = 1, GameToneCurve = 2, GameBloom = 4, GameSss = 8 };

// 0 final, then the views of ps_tonemap in shaders/game_post.hlsl
enum GameDebugView : uint32_t {
    GameFinal, GameAlbedo, GameNormal, GameSpecular, GameGloss, GameMaterialId, GameNoBloom, GameSkinLight,
    GameSkinAlbedo, GameSkinSpecular, GameBloomOnly, GameStencil, GameDebugCount
};

// Mirrors cbuffer GameFrame in shaders/game_common.hlsli.
struct GameFrameConstants {
    XMFLOAT4X4 view_proj, inv_view_proj;
    XMFLOAT4 camera_pos, camera_forward;
    XMFLOAT4 light_dir[3], light_color[3];
    XMFLOAT4 hemi_dir, hemi_sky, hemi_ground;
    XMFLOAT4 env_rot[3];
    XMFLOAT4 screen;
    XMFLOAT4 depth_param;  // near, far, view depth -> SSS depth, ibl strength
    XMFLOAT4 sss_rate, sss_blur[4], sss_kernel[20];
    XMFLOAT4 bloom_offset, bloom_scale, bloom_weights[2];
    XMFLOAT4 tone;  // exposure, bloom scale, blur step
    // ps_b4bf46237b69: fog, aerial scatter, point and spot diffuse.
    // local_counts: x point count, y spot count, z character origin y (height fog is game-world y).
    XMFLOAT4 fog_middle, fog_far, fog_distance, fog_density;
    XMFLOAT4 height_fog_middle, height_fog_far, height_fog_distance, height_fog_density;
    XMFLOAT4 scatter_sun_color, scatter_sun_dir, scatter_out, scatter_ray, scatter_mie, scatter_high;
    XMFLOAT4 point_pos[8], point_color[8];          // pos.w range, color.w attenuation
    XMFLOAT4 spot_pos[8], spot_dir[8], spot_color[8], spot_cone[8];  // cone.x threshold, cone.y scale
    XMFLOAT4 local_counts;
    float tone_curve[256];
    uint32_t debug_view = 0, flags = 0, pad[2] = {};
};

// Mirrors cbuffer GameDraw in shaders/game_common.hlsli; names follow the game constants.
struct GameDrawConstants {
    uint32_t joint_offset = 0, flags = 0, pad[2] = {};
    uint32_t uv_set[4] = {};
    XMFLOAT4 mul_color{1, 1, 1, 0}, add_color{0, 0, 0, 1};
    XMFLOAT4 material_param{1, 1, 0, 0}, material_param2{};
    XMFLOAT4 hdr_rate{0, 0, 1, 0};
    XMFLOAT4 id_fresnel{};
    XMFLOAT4 specular{}, ibl_diffuse{}, ibl_specular{};
    XMFLOAT4 velvety_rim{1, 0, -10000, 0}, velvety{}, rim{};
    XMFLOAT4 spec_visibility{0, 1, 0, 0}, reflection_color{}, reflection_visibility{0, 1, 0, 0};
    XMFLOAT4 ambient[2]{};
    XMFLOAT4 params[9]{};
};

// one 144-byte row of gMaterialParameterList
struct MaterialRow {
    XMFLOAT4 base_color, specular, ibl_diffuse, ibl_specular, rim, velvety, velvety_rim, ambient;
    float emissive, scatter_rate, scatter_depth_offset;
    uint32_t flags;
};
static_assert(sizeof(MaterialRow) == 144);

struct PbsType {
    std::string name;
    int id = 0;  // row of the material table, written to the G-buffer by deferred draws
    MaterialRow row{};
};

// one captured draw of a material: render state + constants
struct GamePass {
    bool blend = false, depth_write = true, cull_back = false;
    int event = 0;  // capture order, sorts the blended draws
    int stencil = 0;  // 5 skin, 4 other deferred, 0 forward
    bool srgb[4] = {true, false, false, false};
    GameDrawConstants constants;
};

struct GameMaterial {
    GameFamily family = GameFamily::Cloth;
    std::vector<GamePass> passes, original;  // original: before a PBS type was picked
    int original_pbs = -1;
    int pbs = -1;  // index into GameScene::pbs; -1: forward constants of the capture
    bool captured = false;
    bool hidden = false;  // the glb is in the capture but this material was not drawn there
    // Guessed blend PBS: each submesh's +0x70 (submesh_raw[28]) chooses depth write. The shared
    // material cannot, because one material covers both values (Tsukushi bubble cards).
    bool depth_from_submesh = false;
    int slot_map[4] = {0, 1, 2, 3};  // glb texture slot read by shader slot t0..t3
    std::string source;  // where the setup came from, shown in the UI
};

struct GameLight {
    float dir[3];    // character space, towards the light
    float color[4];  // w: specular (cloth) / translucency (skin) scale
};

class GameScene {
public:
    bool load(const std::filesystem::path& dir, Renderer& renderer, std::string& error);
    bool loaded() const { return loaded_; }

    // draw setup of a glb material; materials missing from the capture get a template of
    // their family, guessed from the part role, the material name and the alpha mode
    GameMaterial& material(const Part& part, int material_index, int submesh_blend = -1);
    void set_family(GameMaterial& m, GameFamily family, const ModelMaterial& source, bool face = false,
                    int submesh_blend = -1);
    void set_pbs(GameMaterial& m, int pbs);
    void reset_lights();
    void fill_frame(GameFrameConstants& frame) const;
    void load_atmosphere(const std::filesystem::path& path);
    // the character's ChrMisc Skin (5 floats) and SkinSss (2 floats) into every skin parameter row;
    // empty restores the captured rows
    void set_skin(const std::vector<float>& skin, const std::vector<float>& sss, Renderer& renderer);

    std::filesystem::path dir;
    float yaw = 0;  // game world = rot_y(yaw) * character + origin
    GameLight lights[3]{}, captured_lights[3]{};
    float hemi_dir[3]{}, hemi_sky[3]{}, hemi_ground[3]{};
    float exposure = 1, bloom_scale = 2, ibl_strength = 1;
    std::vector<PbsType> pbs;

    ComPtr<ID3D11ShaderResourceView> material_table, skin_table, ibl_diffuse, ibl_specular;
    std::shared_ptr<Texture> suntan;

private:
    GameMaterial parse_material(const Json& m) const;
    GamePass parse_pass(const Json& p, GameFamily family, uint32_t flags) const;
    const GameMaterial* match_face(const Part& part, const ModelMaterial& mat, std::string& from);

    bool loaded_ = false;
    float tone_curve_[256]{};
    XMFLOAT4 bloom_offset_{}, bloom_scale_{}, sss_rate_{}, sss_blur_[4]{}, sss_kernel_[20]{};
    XMFLOAT4 captured_sss_blur_[4]{};
    std::string captured_skin_rows_;  // skin_materials.bin
    float bloom_weights_[8]{}, bloom_step_ = 1;
    XMFLOAT4 fog_middle_{}, fog_far_{}, fog_distance_{}, fog_density_{};
    XMFLOAT4 height_fog_middle_{}, height_fog_far_{}, height_fog_distance_{}, height_fog_density_{};
    XMFLOAT4 scatter_sun_color_{}, scatter_sun_dir_{}, scatter_out_{}, scatter_ray_{}, scatter_mie_{}, scatter_high_{};
    XMFLOAT4 point_pos_[8]{}, point_color_[8]{};
    XMFLOAT4 spot_pos_[8]{}, spot_dir_[8]{}, spot_color_[8]{}, spot_cone_[8]{};
    float origin_y_ = 0, point_count_ = 0, spot_count_ = 0;
    std::map<std::string, std::map<std::string, GameMaterial>> captured_;  // glb -> material name
    GameMaterial templates_[int(GameFamily::Count)];
    GameMaterial hair_blended_;  // hair template without the opaque pass
    std::map<std::string, GameMaterial> cache_;  // glb|material
    std::map<std::string, GltfModel> face_refs_;  // materials of the captured faces, read on first use
};
