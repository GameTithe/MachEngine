#pragma once

#include <string_view>

namespace maha::render {

inline constexpr std::string_view vfx_shader = R"hlsl(
cbuffer Camera : register(b0) {
    row_major float4x4 world_to_clip;
    row_major float4x4 clip_to_world;
    float3 eye;
};
cbuffer Material : register(b1) {
    uint blend_mode;
    uint shape;
    uint textured;
    uint noise_map;
    float fade_distance;
    float beam_core;
    float dissolve;
    float erosion;
    float3 rim;
    float fresnel_power;
};
Texture2D<float4> sprite : register(t0);
Texture2D<float4> noise_tex : register(t1);
Texture2D<float> opaque_depth : register(t2);
SamplerState bilinear : register(s0);

struct Fragment {
    float4 clip : SV_Position;
    float3 world : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float2 life_seed : TEXCOORD1;
    float3 normal : NORMAL;
};

Fragment vfx_vertex(float3 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0,
                    float2 life_seed : TEXCOORD1, float3 normal : NORMAL) {
    Fragment o;
    o.clip = mul(float4(position, 1), world_to_clip);
    o.world = position;
    o.uv = uv;
    o.color = color;
    o.life_seed = life_seed;
    o.normal = normal;
    return o;
}

float radial(float r2) {
    float x = saturate(1 - r2);
    return x * x;
}

float hash(float2 p) {
    float3 v = frac(p.xyx * float3(0.1031, 0.1030, 0.0973));
    v += dot(v, v.yzx + 33.33);
    return frac((v.x + v.y) * v.z);
}

float value_noise(float2 uv) {
    float2 p = floor(uv), f = frac(uv);
    f *= f * (3 - 2 * f);
    return lerp(lerp(hash(p), hash(p + float2(1, 0)), f.x),
                lerp(hash(p + float2(0, 1)), hash(p + 1), f.x), f.y);
}

float surface_fade(Fragment p) {
    float d = opaque_depth.Load(int3(int2(p.clip.xy), 0));
    if (d >= 1) return 1;
    uint w, h;
    opaque_depth.GetDimensions(w, h);
    float2 ndc = (p.clip.xy / float2(w, h)) * float2(2, -2) + float2(-1, 1);
    float4 surface = mul(float4(ndc, d, 1), clip_to_world);
    return saturate(length(surface.xyz / max(abs(surface.w), 1e-8) - p.world) / fade_distance);
}

float4 vfx_pixel(Fragment p) : SV_Target {
    float4 texel = textured != 0 ? sprite.Sample(bilinear, p.uv) : 1;
    float3 rgb = p.color.rgb * texel.rgb;
    float alpha = p.color.a;
    float mask = texel.a;
    float2 disc = 2 * p.uv - 1;
    if (shape == 1) mask *= radial(dot(disc, disc));
    if (shape == 2) {
        float d2 = disc.y * disc.y;
        float k = d2 / max(beam_core * beam_core, 1e-8);
        float core = 2.20 * radial(k);
        float halo = 0.80 * radial(k / 9) + 0.28 * radial(d2);
        float white = max(rgb.r, max(rgb.g, rgb.b));
        rgb = lerp(rgb, white.xxx, 0.85) * core + rgb * halo;
        alpha *= core + halo;
    }
    if (fresnel_power > 0) {
        float3 eye_dir = eye - p.world;
        float norm = dot(p.normal, p.normal);
        // Billboards use a sphere silhouette when the source has no vertex normals.
        float facing = norm > 1e-8 ? abs(dot(p.normal, eye_dir)) * rsqrt(max(norm * dot(eye_dir, eye_dir), 1e-16))
                                   : sqrt(saturate(1 - dot(disc, disc)));
        float rim_strength = pow(saturate(1 - facing), fresnel_power);
        rgb += rim * rim_strength * (blend_mode == 2 ? saturate(alpha) : 1);
    }
    if (dissolve > 0 || erosion > 0) {
        float age = saturate(p.life_seed.x);
        float threshold = dissolve > 0 ? dissolve * (0.25 + 0.75 * age) : 0.5 * erosion * age;
        float edge = max(0.02, erosion);
        float2 uv = p.uv + frac(p.life_seed.y * float2(23.13, 87.91));
        float n = noise_map != 0 ? noise_tex.Sample(bilinear, uv).r : value_noise(uv * 9);
        mask *= smoothstep(threshold - edge, threshold + edge, n);
    }
    if (fade_distance > 0) mask *= surface_fade(p);
    float coverage = saturate(alpha) * mask;
    // ONE, INV_SRC_ALPHA handles all three modes when additive uses zero destination attenuation.
    rgb *= blend_mode == 2 ? mask : coverage;
    return float4(clamp(rgb, 0, 65504), blend_mode == 0 ? 0 : coverage);
}
)hlsl";

}
