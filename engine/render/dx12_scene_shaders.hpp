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
};
Texture2D<float4> base_map : register(t0);
Texture2D<float4> normal_map : register(t1);
Texture2D<float4> emission_map : register(t2);
Texture2D<float4> surface_map : register(t3);
Texture2D<float4> occlusion_map : register(t4);
Texture2D<float> shadow_map : register(t5);
SamplerState base_sampler : register(s0);
SamplerState normal_sampler : register(s1);
SamplerState emission_sampler : register(s2);
SamplerState surface_sampler : register(s3);
SamplerState occlusion_sampler : register(s4);

struct Vertex {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR0;
};

struct Pixel {
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 shadow : TEXCOORD2;
    float4 color : COLOR0;
};

Pixel geometry_vertex(Vertex input) {
    Pixel result;
    float4 p = float4(input.position, 1);
    result.position = mul(p, world_to_clip);
    result.shadow = mul(p, world_to_light);
    result.normal = mul(float4(input.normal, 0), normal_transform).xyz;
    result.tangent = float4(mul(float4(input.tangent.xyz, 0), object_to_world).xyz, input.tangent.w * surface.w);
    result.uv0 = input.uv0;
    result.uv1 = input.uv1;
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
};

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
    float light = max(0, dot(normal, normalize(float3(-0.4, -0.3, 1))));
    if (material_flags.z != 0) light *= shadow_visibility(input.shadow);
    SceneOutput result;
    result.hdr = float4(color.rgb * (0.25 * occlusion + light * (0.65 - 0.1 * metallic + 0.15 * roughness)) + emission, color.a);
    result.normal = float4(normal, 1);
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
float4 resolve_vertex(uint index : SV_VertexID) : SV_Position {
    return float4(index == 2 ? 3 : -1, index == 1 ? -3 : 1, 0, 1);
}
float4 resolve_pixel(float4 position : SV_Position) : SV_Target {
    float4 color = hdr.Load(int3(position.xy, 0));
    float3 mapped = max(color.rgb, 0);
    mapped /= 1 + mapped;
    return float4(lerp(12.92 * mapped, 1.055 * pow(mapped, 1.0 / 2.4) - 0.055, step(0.0031308, mapped)), color.a);
}
)hlsl";

}
