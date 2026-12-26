#pragma once

#include <string_view>

namespace maha::render {

inline constexpr std::string_view vfx_shader = R"hlsl(
struct LocalLight {
    float3 position;
    float radius;
    float3 radiance;
    float pad;
    float3 direction;
    float cone_cos;
};
cbuffer Camera : register(b0) {
    row_major float4x4 world_to_clip;
    row_major float4x4 clip_to_world;
    float3 eye;
    uint light_count;
    float4 sun;
    LocalLight lights[8];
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
    uint lit;
};
Texture2D<float4> sprite : register(t0);
Texture2D<float4> noise_tex : register(t1);
Texture2D<float> opaque_depth : register(t2);
SamplerState bilinear : register(s0);
SamplerState screen_filter : register(s1);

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

float3 surface_position(float2 pixel, float depth) {
    uint w, h;
    opaque_depth.GetDimensions(w, h);
    float2 ndc = (pixel / float2(w, h)) * float2(2, -2) + float2(-1, 1);
    float4 surface = mul(float4(ndc, depth, 1), clip_to_world);
    return surface.xyz / max(abs(surface.w), 1e-8);
}

float surface_fade(Fragment p) {
    float d = opaque_depth.Load(int3(int2(p.clip.xy), 0));
    if (d >= 1) return 1;
    return saturate(length(surface_position(p.clip.xy, d) - p.world) / fade_distance);
}

float3 unit(float3 value) {
    return value * rsqrt(max(1e-16, dot(value, value)));
}

float diffuse(float ndl, bool puff) {
    return puff ? saturate((ndl + 0.35) / 1.35) + 0.35 * saturate(-ndl) : saturate(ndl);
}

float3 local_lighting(float3 world, float3 normal, bool puff) {
    float3 result = 0;
    [loop] for (uint i = 0; i < light_count; ++i) {
        LocalLight light = lights[i];
        float3 to_light = light.position - world;
        float d2 = dot(to_light, to_light);
        float r2 = light.radius * light.radius;
        if (d2 >= r2) continue;
        float3 l = unit(to_light);
        float falloff = radial((d2 / r2) * (d2 / r2)) / (1 + d2);
        if (light.cone_cos > -1) {
            float inner = max(light.cone_cos + 1e-5, lerp(light.cone_cos, 1, 0.35));
            falloff *= smoothstep(light.cone_cos, inner, dot(-l, unit(light.direction)));
        }
        result += light.radiance * (falloff * diffuse(dot(normal, l), puff));
    }
    return max(result, 0);
}

struct Screen {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
};

Screen screen_vertex(uint index : SV_VertexID) {
    Screen s;
    s.uv = float2(index == 2 ? 2 : 0, index == 1 ? 2 : 0);
    s.clip = float4(s.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return s;
}

// Depth reconstruction also works on primitive frames that have no normal buffer.
float4 light_pixel(Screen s) : SV_Target {
    float d = opaque_depth.Load(int3(int2(s.clip.xy), 0));
    float3 world = surface_position(s.clip.xy, d);
    float3 normal = unit(cross(ddx(world), ddy(world)));
    if (d >= 1) return 0;
    if (dot(normal, eye - world) < 0) normal = -normal;
    float3 irradiance = local_lighting(world, normal, false);
    return float4(0.65 * irradiance / (8 + irradiance), 0);
}

float3 shade_particle(Fragment p, float2 disc, float3 rgb) {
    float3 normal = unit(p.normal);
    bool puff = dot(p.normal, p.normal) < 1e-8;
    if (puff) {
        float3 right = unit(float3(world_to_clip[0][0], world_to_clip[1][0], world_to_clip[2][0]));
        float3 up = unit(float3(world_to_clip[0][1], world_to_clip[1][1], world_to_clip[2][1]));
        float z = sqrt(saturate(1 - dot(disc, disc)));
        normal = unit(right * disc.x - up * disc.y - cross(right, up) * z);
    }
    float3 shade = (puff ? 0.25 : 0.15) + local_lighting(p.world, normal, puff);
    shade += sun.w * diffuse(dot(normal, unit(sun.xyz)), puff);
    // Preserve highlights above the diffuse range in precombined emissive vertex colours.
    return rgb + min(rgb, 1) * (shade - 1);
}

float4 vfx_pixel(Fragment p) : SV_Target {
    float4 texel = textured != 0 ? sprite.Sample(bilinear, p.uv) : 1;
    float3 rgb = p.color.rgb * texel.rgb;
    float alpha = p.color.a;
    float mask = texel.a;
    float2 disc = 2 * p.uv - 1;
    if (lit != 0) rgb = shade_particle(p, disc, rgb);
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

struct GlowOutput {
    float4 color : SV_Target0;
    float4 highlights : SV_Target1;
};

GlowOutput vfx_glow_pixel(Fragment p) {
    GlowOutput o;
    o.color = vfx_pixel(p);
    float peak = max(o.color.r, max(o.color.g, o.color.b));
    // Keep the hue of the bright fringe and limit a single firefly's contribution.
    float scale = clamp(peak - 1, 0, 8) / max(1, peak);
    o.highlights = float4(o.color.rgb * scale, o.color.a);
    return o;
}

float3 tap(float2 uv) {
    return sprite.SampleLevel(screen_filter, uv, 0).rgb;
}

float4 downsample(Screen s) : SV_Target {
    uint w, h;
    sprite.GetDimensions(w, h);
    float2 d = 1.0 / float2(w, h);
    float3 rgb = 4 * tap(s.uv) + tap(s.uv + d) + tap(s.uv - d);
    d.y *= -1;
    return float4((rgb + tap(s.uv + d) + tap(s.uv - d)) / 8, 0);
}

float4 composite_glow(Screen s) : SV_Target {
    uint w, h;
    sprite.GetDimensions(w, h);
    float2 d = 1.0 / float2(w, h);
    float2 x = float2(d.x, 0), y = float2(0, d.y);
    float3 rgb = 4 * tap(s.uv) + 2 * (tap(s.uv - x) + tap(s.uv + x) + tap(s.uv - y) + tap(s.uv + y));
    rgb += tap(s.uv + d) + tap(s.uv - d) + tap(s.uv + x - y) + tap(s.uv - x + y);
    return float4(0.18 * min(rgb / 16, 4), 0);
}
)hlsl";

}
