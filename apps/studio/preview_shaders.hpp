#pragma once

namespace maha::studio::preview {
constexpr char shaders[] = R"hlsl(
cbuffer Scene : register(b0) {
    float4 center;       // w = reciprocal radius
    float4 eye;          // w = display mode
    float4 rightAxis;    // w = toon
    float4 upAxis;       // w = exposure
    float4 scalePan;
    float4 sun;
    float4 baseColor;
    float4 emissionMetal;
    float4 surface;      // roughness, normal scale, alpha threshold, occlusion strength
    float4 uvSets;
    float4 extra;
};
Texture2D albedoMap : register(t0);
Texture2D normalMap : register(t1);
Texture2D metalMap : register(t2);
Texture2D emissionMap : register(t3);
Texture2D occlusionMap : register(t4);
SamplerState albedoSampler : register(s0);
SamplerState normalSampler : register(s1);
SamplerState metalSampler : register(s2);
SamplerState emissionSampler : register(s3);
SamplerState occlusionSampler : register(s4);

struct Vertex {
    float3 p : POSITION;
    float3 n : NORMAL;
    float4 t : TANGENT;
    float4 color : COLOR;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
};
struct Raster {
    float4 p : SV_Position;
    float3 n : NORMAL;
    float4 t : TANGENT;
    float4 color : COLOR;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
};

Raster VS(Vertex v) {
    Raster o;
    float3 delta = (v.p - center.xyz) * center.w;
    float2 xy = float2(dot(delta, rightAxis.xyz), dot(delta, upAxis.xyz));
    if (eye.w == 4) xy = ((uvSets.x == 2 ? v.uv1 : v.uv0) - 0.5) * float2(2, -2);
    o.p = float4(xy * scalePan.xy + scalePan.zw, 0.5 - 0.4 * dot(delta, eye.xyz), 1);
    o.n = v.n;
    o.t = v.t;
    o.color = v.color;
    o.uv0 = v.uv0;
    o.uv1 = v.uv1;
    return o;
}

float2 uv(Raster v, float index) {
    return index == 2 ? v.uv1 : v.uv0;
}
float3 srgb(float3 x) {
    x = saturate(x);
    return lerp(x * 12.92, 1.055 * pow(x, 1.0 / 2.4) - 0.055, step(0.0031308, x));
}
float3 pbr(float3 base, float metal, float rough, float3 n, float3 l) {
    const float pi = 3.14159265;
    float3 v = eye.xyz;
    float3 h = normalize(l + v + 1e-6);
    float nl = saturate(dot(n, l)), nv = max(0.01, dot(n, v)), nh = saturate(dot(n, h));
    float3 f0 = lerp(0.04, base, metal);
    float3 F = f0 + (1 - f0) * pow(1 - saturate(dot(v, h)), 5);
    float a = max(rough * rough, 0.0064);
    float d = nh * nh * (a * a - 1) + 1;
    float D = a * a / max(pi * d * d, 1e-7);
    float k = (rough + 1) * (rough + 1) / 8;
    float G = nl * nv / ((nl * (1 - k) + k) * (nv * (1 - k) + k));
    float3 direct = (1 - F) * (1 - metal) * base / pi + D * F * G / max(4 * nl * nv, 0.001);
    float3 fill = lerp(float3(0.17,0.145,0.14), float3(0.36,0.42,0.5), saturate(n.z * 0.5 + 0.5));
    return direct * (nl * 2.8) + (base * (1 - metal) + f0) * fill;
}
float4 PS(Raster v) : SV_Target {
    if (eye.w == 1 || eye.w == 4) return float4(sun.w > 0.5 ? float3(0.04,0.28,0.33) : float3(0.28,0.91,0.82),1);
    float4 base = baseColor * v.color * albedoMap.Sample(albedoSampler, uv(v, uvSets.x));
    clip(base.a - surface.z);
    if (eye.w == 3) return float4(srgb(base.rgb), 1);
    float3 n = normalize(v.n);
    if (uvSets.y != 0) {
        float3 t = normalize(v.t.xyz - n * dot(v.t.xyz, n));
        float3 b = cross(n, t) * v.t.w;
        float3 m = normalMap.Sample(normalSampler, uv(v, uvSets.y)).xyz * 2 - 1;
        n = normalize(m.x * t * surface.y + m.y * b * surface.y + m.z * n);
    }
    if (eye.w == 2) return float4(n * 0.5 + 0.5, 1);
    if (eye.w == 5) return float4(float3(0.14,0.18,0.22) + 0.18 * saturate(dot(n, sun.xyz)), 1);
    float2 rm = metalMap.Sample(metalSampler, uv(v, uvSets.z)).gb;
    float3 emission = emissionMap.Sample(emissionSampler, uv(v, uvSets.w)).rgb * emissionMetal.rgb;
    float ao = lerp(1, occlusionMap.Sample(occlusionSampler, uv(v, extra.x)).r, surface.w);
    float diffuse = dot(n, sun.xyz);
    float3 toon = base.rgb * (0.48 + 0.34 * smoothstep(-0.06, 0.02, diffuse) + 0.18 * smoothstep(0.52, 0.6, diffuse));
    float3 lit = rightAxis.w == 1 ? toon : pbr(base.rgb, emissionMetal.a * rm.y, surface.x * rm.x, n, sun.xyz);
    return float4(srgb((lit * ao + emission) * upAxis.w), 1);
}
)hlsl";
}
