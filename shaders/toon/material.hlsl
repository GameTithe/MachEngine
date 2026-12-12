float3 shade_surface(SurfaceInfo info) {
    float signal = saturate(dot(info.normal, light_direction_lux.xyz) * info.shadow);
    uint cuts = (uint)object_and_style.z;
    uint band = 0;
    [unroll] for (uint i = 0; i < 7; ++i) {
        float threshold = (i < 4 ? toon_thresholds0 : toon_thresholds1)[i % 4];
        if (i < cuts && signal >= threshold) ++band;
    }
    float shade = (float)band / max(1, cuts);
    return lerp(toon_shadow.xyz, info.albedo, shade) * info.occlusion + info.emission;
}
