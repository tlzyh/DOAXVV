// G-buffer pixel shaders of the deferred character materials:
// ps_cloth = ps_55b76df67077 (+ ps_e627c091ff75), ps_cloth_flat = ps_d0fb033099aa, ps_wet_cloth = ps_524852116c9f,
// ps_skin = ps_c89ae5936261. The game writes view-space normals, these write world space.
// RT0 albedo (sRGB), RT1 normal, RT2 specular mask + gloss, RT3 material id, RT4 sweat normal.
#define GAME_MESH
#include "game_common.hlsli"

struct GBuffer
{
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
    float4 specular : SV_Target2;
    float4 id : SV_Target3;
    float4 sweat : SV_Target4;
};

GBuffer gbuffer(float3 albedo, float3 n, float4 spec)
{
    GBuffer o;
    o.albedo = float4(highlight(albedo), 1);
    o.normal = float4(flip_normal(n), 1);
    o.specular = spec;
    o.id = float4(id_fresnel.xyw, mul_color.w);
    o.sweat = 0;
    return o;
}

float3 material_color(float3 c) { return c * mul_color.rgb + add_color.rgb; }

// ps_e627c091ff75 is ps_cloth with this test; the plain cloth passes have gHDRRate.x = 0
float4 alpha_tested(float4 texel)
{
    clip(texel.a - hdr_rate.x);
    return texel;
}

GBuffer ps_cloth(PSIn p, bool front : SV_IsFrontFace)
{
    Frame f = surface_frame(p, front);
    float3 albedo = material_color(alpha_tested(sample_slot(tex0, p, 0)).rgb) * p.color;
    float3 n = apply_normal_map(f, sample_slot(tex1, p, 1).xyz);
    return gbuffer(albedo, n, sample_slot(tex2, p, 2));
}

// ps_f206f4f40ef4 (scene cards) sharpens the alpha when gMaterialParam.z != 0. Cloth-flat
// materials from the character captures leave z at 0, and then this is the plain test.
float scene_alpha(PSIn p, float alpha)
{
    if (material_param.z == 0)
        return alpha;
    float2 uv = pick_uv(p, uv_set[0]);
    float2 dx = ddx_coarse(uv), dy = ddy_coarse(uv);
    float s = max(log(max(max(dot(dx, dx), dot(dy, dy)), 1e-8)) * 0.5, 0);
    s = s * 0.25 + 1;
    float scaled = alpha * s;
    float a = (scaled - material_param.w) / max(abs(ddx_coarse(scaled)) + abs(ddy_coarse(scaled)), 0.0001);
    return a + 0.5;
}

GBuffer ps_cloth_flat(PSIn p, bool front : SV_IsFrontFace)
{
    Frame f = surface_frame(p, front);
    float4 texel = sample_slot(tex0, p, 0);
    clip(scene_alpha(p, texel.a) - hdr_rate.x);
    float3 albedo = material_color(texel.rgb) * p.color;
    return gbuffer(albedo, f.n, sample_slot(tex1, p, 1));
}

// Depth-only sun shadow. Opaque cloth has gHDRRate.x = 0, so the test keeps the whole triangle;
// masked cards discard the same texels the G-buffer does.
void ps_shadow(PSIn p)
{
    float4 texel = sample_slot(tex0, p, 0);
    clip(scene_alpha(p, texel.a) - hdr_rate.x);
}

// The 2-slice normal volumes are two 2D textures here (tex2 slice 0, tex5 slice 1); slice z of the
// volume (centres at 0.25 and 0.75, linear filtering) is their mix.
float3 sample_volume(PSIn p, float z)
{
    return lerp(sample_slot(tex2, p, 2).xyz, sample_slot(tex5, p, 2).xyz, saturate((z - 0.25) * 2));
}

// params[0] = gWetClothAbsParameter: x wet, y dry weight, slice z = x * w + z (0.25 dry, 0.625 at x 0.75).
// No alpha test (ps_524852116c9f only discards when gHDRRate.x > 1).
GBuffer ps_wet_cloth(PSIn p, bool front : SV_IsFrontFace)
{
    Frame f = surface_frame(p, front);
    float4 wet = params[0];
    float4 dry_tex = sample_slot(tex0, p, 0), wet_tex = sample_slot(tex1, p, 1);
    float3 albedo = material_color(wet_tex.rgb * wet.x + dry_tex.rgb * wet.y);
    float3 n = apply_normal_map(f, sample_volume(p, wet.x * wet.w + wet.z));
    float4 spec = float4(wet_tex.aaa, 1) * wet.x + float4(dry_tex.aaa, 1) * wet.y;
    return gbuffer(albedo, n, spec);
}

// params: 0 gSkinSweatParameter, 1 gSkinSweatDropSpecularColor, 3 gSkinSweatMaterialParameter,
// 4 gSkinSuntanColor, 8 gSkinFlushParam. t4 is the suntan mask, read with the uv of slot 3.
GBuffer ps_skin(PSIn p, bool front : SV_IsFrontFace)
{
    Frame f = surface_frame(p, front);
    float4 sweat = params[0], drop = params[1], smat = params[3], tan_color = params[4], flush = params[8];
    float2 uv3 = pick_uv(p, uv_set[3]);
    float tan = suntan_map.Sample(wrap_sampler, uv3).x * smat.z;
    float4 color = sample_slot(tex0, p, 0);
    float4 sweat_mask = sample_slot(tex1, p, 1);
    float4 detail = tex3.Sample(wrap_sampler, uv3);

    float3 c = color.rgb * (1 - (1 - sweat_mask.rgb) * (sweat.x * drop.z));
    c = pow(max(c * (1 - tan_color.rgb * tan), 0), 1 + 0.5 * tan_color.rgb * tan);
    c *= 1 + detail.a * flush.rgb * smat.w;
    float3 albedo = material_color(c);

    // sweat.z picks the slice of the RT1 normal, sweat.w the one of the sweat normal (0.25 / 0.75)
    float3 n = apply_normal_map(f, sample_volume(p, sweat.z));
    GBuffer o = gbuffer(albedo, n, float4(detail.rgb, color.a));
    o.sweat = float4(apply_normal_map(f, sample_volume(p, sweat.w)), sweat_mask.a * sweat.x);
    return o;
}
