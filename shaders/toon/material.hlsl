float3 shade_surface(SurfaceInfo info) {
    float signal = saturate(dot(info.normal, light_direction_lux.xyz) * info.shadow * light_direction_lux.w);
    uint cuts = (uint)object_and_style.z;
    float band = 0;
    float width = auxiliary.w;
    [unroll] for (uint i = 0; i < 7; ++i) {
        float threshold = (i < 4 ? toon_thresholds0 : toon_thresholds1)[i % 4];
        if (i < cuts) {
            if (width > 0) band += smoothstep(threshold - width, threshold + width, signal);
            else band += step(threshold, signal);
        }
    }
    float shade = band / max(1u, cuts);
    float darkness = (1 - shade) * (1 - auxiliary.y) * auxiliary.z * (1 - info.face * toon_shadow.w);
    float3 tint = lerp(float3(1, 1, 1), toon_shadow.rgb, darkness);
    return info.albedo * tint * info.occlusion + info.emission;
}
