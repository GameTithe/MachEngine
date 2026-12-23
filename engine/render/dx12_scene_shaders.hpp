#pragma once

#include <string_view>

namespace maha::render {

inline constexpr std::string_view scene_shader = R"hlsl(
cbuffer DrawParameters : register(b0) {
    row_major float4x4 world_to_clip;
    row_major float4x4 world_to_light;
    row_major float4x4 normal_transform;
    row_major float4x4 object_to_world;
    float4 base_color;
    float4 tint;
    float4 emission_and_cutoff;
    float4 surface;
    uint4 uv_sets;
    uint4 material_flags;
    float4 auxiliary;
    float4 camera_exposure;
    float4 light_direction_lux;
    float4 toon_thresholds0;
    float4 toon_thresholds1;
    float4 toon_shadow;
    float4 object_and_style;
};
Texture2D<float4> base_map : register(t0);
Texture2D<float4> normal_map : register(t1);
Texture2D<float4> emission_map : register(t2);
Texture2D<float4> surface_map : register(t3);
Texture2D<float4> occlusion_map : register(t4);
Texture2D<float> shadow_map : register(t5);
TextureCube<float4> irradiance_map : register(t6);
TextureCube<float4> prefiltered_map : register(t7);
Texture2D<float2> brdf_map : register(t8);
SamplerState base_sampler : register(s0);
SamplerState normal_sampler : register(s1);
SamplerState emission_sampler : register(s2);
SamplerState surface_sampler : register(s3);
SamplerState occlusion_sampler : register(s4);
SamplerState ibl_sampler : register(s5);

struct Vertex {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
    float4 color : COLOR0;
};

struct Pixel {
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 shadow : TEXCOORD2;
    float3 world_position : TEXCOORD3;
    float face : TEXCOORD4;
    float4 color : COLOR0;
};

Pixel geometry_vertex(Vertex input) {
    Pixel result;
    float4 p = float4(input.position, 1);
    result.position = mul(p, world_to_clip);
    result.shadow = mul(p, world_to_light);
    result.world_position = mul(p, object_to_world).xyz;
    result.normal = mul(float4(input.normal, 0), normal_transform).xyz;
    result.tangent = float4(mul(float4(input.tangent.xyz, 0), object_to_world).xyz, input.tangent.w * surface.w);
    result.uv0 = input.uv0;
    result.uv1 = input.uv1;
    // Negative selects a split head mesh, positive selects a one-based palette entry.
    float head = object_and_style.w;
    result.face = head < 0 ? 1 : 0;
    if (head > 0) {
        [unroll] for (uint i = 0; i < 4; ++i)
            if (input.joints[i] + 1 == (uint)head) result.face += input.weights[i];
    }
    result.color = input.color;
    return result;
}

struct ShadowPixel {
    float4 position : SV_Position;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR0;
};

ShadowPixel shadow_vertex(Vertex input) {
    ShadowPixel result;
    result.position = mul(float4(input.position, 1), world_to_light);
    result.uv0 = input.uv0;
    result.uv1 = input.uv1;
    result.color = input.color;
    return result;
}

float2 uv(uint index, float2 uv0, float2 uv1) { return index == 0 ? uv0 : uv1; }
bool has_map(uint slot) { return (material_flags.x & (1u << slot)) != 0; }

float4 albedo(float2 uv0, float2 uv1, float4 vertex_color) {
    float4 value = base_color * tint * vertex_color;
    if (has_map(0)) value *= base_map.Sample(base_sampler, uv(uv_sets.x, uv0, uv1));
    if (material_flags.y != 0) clip(value.a - emission_and_cutoff.w);
    return value;
}

void shadow_pixel(ShadowPixel input) {
    albedo(input.uv0, input.uv1, input.color);
}

struct SceneOutput {
    float4 hdr : SV_Target0;
    float4 normal : SV_Target1;
#ifdef MAHA_OBJECT_MASK
    uint2 mask : SV_Target2;
#endif
};

struct SurfaceInfo {
    float3 albedo;
    float3 normal;
    float3 emission;
    float3 world_position;
    float roughness;
    float metallic;
    float occlusion;
    float shadow;
    float face;
};

// MAHA_SURFACE_START
float3 shade_surface(SurfaceInfo info) {
    float light = max(0, dot(info.normal, normalize(light_direction_lux.xyz))) * info.shadow;
    return info.albedo * (0.25 * info.occlusion + light * (0.65 - 0.1 * info.metallic + 0.15 * info.roughness)) + info.emission;
}
// MAHA_SURFACE_END

float shadow_visibility(float4 light_position) {
    float3 clip_position = light_position.xyz / light_position.w;
    float2 shadow_uv = clip_position.xy * float2(0.5, -0.5) + 0.5;
    if (any(shadow_uv < 0) || any(shadow_uv >= 1) || clip_position.z < 0 || clip_position.z > 1) return 1.0;
    uint width, height;
    shadow_map.GetDimensions(width, height);
    float depth = shadow_map.Load(int3(shadow_uv * float2(width, height), 0));
    return clip_position.z - 0.001 <= depth ? 1.0 : 0.2;
}

SceneOutput geometry_pixel(Pixel input, bool front : SV_IsFrontFace) {
    float4 color = albedo(input.uv0, input.uv1, input.color);
    float3 normal = normalize(input.normal);
    if (has_map(1)) {
        float3 tangent = normalize(input.tangent.xyz - normal * dot(input.tangent.xyz, normal));
        float3 bitangent = cross(normal, tangent) * input.tangent.w;
        float3 sample_normal = normal_map.Sample(normal_sampler, uv(uv_sets.y, input.uv0, input.uv1)).xyz * 2 - 1;
        sample_normal.xy *= surface.z;
        normal = normalize(sample_normal.x * tangent + sample_normal.y * bitangent + sample_normal.z * normal);
    }
    if (!front) normal = -normal;
    float3 emission = emission_and_cutoff.xyz;
    if (has_map(2)) emission *= emission_map.Sample(emission_sampler, uv(uv_sets.z, input.uv0, input.uv1)).rgb;
    float metallic = surface.x;
    float roughness = surface.y;
    if (has_map(3)) {
        float2 sample_surface = surface_map.Sample(surface_sampler, uv(uv_sets.w, input.uv0, input.uv1)).gb;
        roughness *= sample_surface.x;
        metallic *= sample_surface.y;
    }
    float occlusion = has_map(4) ? lerp(1, occlusion_map.Sample(occlusion_sampler,
        uv(material_flags.w, input.uv0, input.uv1)).r, auxiliary.x) : 1;
    float visibility = material_flags.z == 0 ? 1 : shadow_visibility(input.shadow);
    SurfaceInfo info = {color.rgb, normal, emission, input.world_position, roughness, metallic, occlusion, visibility, saturate(input.face)};
    SceneOutput result;
    result.hdr = float4(shade_surface(info), color.a);
    result.normal = float4(normal, 1);
#ifdef MAHA_OBJECT_MASK
    result.mask = uint2((uint)object_and_style.x, (uint)round(object_and_style.y * 16));
#endif
    return result;
}
)hlsl";

inline constexpr std::string_view scene_skin_shader = R"hlsl(
struct Vertex {
    float3 position;
    float3 normal;
    float4 tangent;
    float2 uv0;
    float2 uv1;
    uint4 joints;
    float4 weights;
    float4 color;
};
struct Joint { row_major float4x4 transform; };
StructuredBuffer<Vertex> source : register(t0);
StructuredBuffer<Joint> palette : register(t1);
RWStructuredBuffer<Vertex> destination : register(u0);
cbuffer SkinParameters : register(b0) { uint vertex_count; };

float3 unit_or(float3 value, float3 fallback) {
    float squared_length = dot(value, value);
    return squared_length > 1e-12 && isfinite(squared_length) ? value * rsqrt(squared_length) : fallback;
}

float3 tangent_in_plane(float3 value, float3 normal, float3 fallback) {
    return unit_or(value - normal * dot(value, normal), fallback);
}

void deform_frame(inout Vertex vertex, row_major float3x3 linear_transform) {
    float3 column_extent = max(max(abs(linear_transform[0]), abs(linear_transform[1])), abs(linear_transform[2]));
    float extent = max(max(column_extent.x, column_extent.y), column_extent.z);
    if (isfinite(extent) && extent > 0) linear_transform /= extent;
    else linear_transform = 0;

    row_major float3x3 cofactors = float3x3(cross(linear_transform[1], linear_transform[2]),
        cross(linear_transform[2], linear_transform[0]), cross(linear_transform[0], linear_transform[1]));
    float det = dot(linear_transform[0], cofactors[0]);
    float handedness = det < 0 ? -1.0 : 1.0;
    // Cofactors preserve the area normal even when a singular transform has no inverse.
    float3 fallback_normal = unit_or(vertex.normal, float3(0, 0, 1));
    vertex.normal = unit_or(mul(vertex.normal, cofactors) * handedness, fallback_normal);
    float3 axis = abs(vertex.normal.z) < 0.9 ? float3(0, 0, 1) : float3(0, 1, 0);
    float3 fallback_tangent = tangent_in_plane(vertex.tangent.xyz, vertex.normal, normalize(cross(axis, vertex.normal)));
    vertex.tangent.xyz = tangent_in_plane(mul(vertex.tangent.xyz, linear_transform), vertex.normal, fallback_tangent);
    vertex.tangent.w *= handedness;
}

[numthreads(64, 1, 1)]
void skin(uint3 thread_id : SV_DispatchThreadID) {
    if (thread_id.x >= vertex_count) return;
    Vertex vertex = source[thread_id.x];
    float3 position = 0;
    row_major float3x3 linear_transform = 0;
    [unroll] for (uint index = 0; index < 4; ++index) {
        row_major float4x4 joint = palette[vertex.joints[index]].transform;
        position += vertex.weights[index] * mul(float4(vertex.position, 1), joint).xyz;
        linear_transform += vertex.weights[index] * (float3x3)joint;
    }
    vertex.position = position;
    deform_frame(vertex, linear_transform);
    destination[thread_id.x] = vertex;
}
)hlsl";

inline constexpr std::string_view scene_resolve_shader = R"hlsl(
Texture2D<float4> hdr : register(t0);
Texture2D<float4> normals : register(t1);
Texture2D<float> depth : register(t2);
Texture2D<uint2> object_mask : register(t3);
cbuffer ResolveParameters : register(b0) { float4 resolve_settings; };
float4 resolve_vertex(uint index : SV_VertexID) : SV_Position {
    return float4(index == 2 ? 3 : -1, index == 1 ? -3 : 1, 0, 1);
}
float4 tone_map(float4 color) {
    float3 mapped = max(color.rgb, 0) * exp2(resolve_settings.x);
    mapped /= 1 + mapped;
    return float4(lerp(12.92 * mapped, 1.055 * pow(mapped, 1.0 / 2.4) - 0.055, step(0.0031308, mapped)), color.a);
}
// MAHA_RESOLVE_START
float4 resolve_style(int2 pixel) { return hdr.Load(int3(pixel, 0)); }
// MAHA_RESOLVE_END
float4 resolve_pixel(float4 position : SV_Position) : SV_Target {
    return tone_map(resolve_style(int2(position.xy)));
}
)hlsl";

}
