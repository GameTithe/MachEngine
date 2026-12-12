static const float pbr_pi = 3.14159265358979323846;
static const float pbr_minimum_roughness = 0.045;

float3 pbr_unit_or(float3 v, float3 fallback) {
    float magnitude = dot(v, v);
    return magnitude > 1e-12 && isfinite(magnitude) ? v * rsqrt(magnitude) : fallback;
}

float pbr_ggx(float nh, float alpha2) {
    float denominator = (1 - nh * nh) + nh * nh * alpha2;
    return alpha2 / (pbr_pi * denominator * denominator);
}

float pbr_smith(float nv, float nl, float alpha2) {
    float term_v = nl * sqrt(lerp(alpha2, 1, nv * nv));
    float term_l = nv * sqrt(lerp(alpha2, 1, nl * nl));
    return 0.5 / max(term_v + term_l, 1e-8);
}

float3 pbr_schlick(float3 f0, float cosine) {
    float a = 1 - cosine;
    return f0 + (1 - f0) * (a * a * a * a * a);
}

float3 shade_surface(SurfaceInfo info) {
    float3 n = pbr_unit_or(info.normal, float3(0, 0, 1));
    float3 v = pbr_unit_or(camera_exposure.xyz - info.world_position, n);
    float3 l = pbr_unit_or(light_direction_lux.xyz, n);
    float3 h = pbr_unit_or(v + l, n);
    float nv = max(saturate(dot(n, v)), 1e-4);
    float nl = saturate(dot(n, l));
    float roughness = clamp(info.roughness, pbr_minimum_roughness, 1);
    float alpha2 = roughness * roughness;
    alpha2 *= alpha2;
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), info.albedo, info.metallic);
    float3 diffuse = info.albedo * (1 - info.metallic);
    float3 f = pbr_schlick(f0, saturate(dot(l, h)));
    float3 direct = ((1 - f) * diffuse / pbr_pi + pbr_ggx(saturate(dot(n, h)), alpha2) * pbr_smith(nv, nl, alpha2) * f)
        * (light_direction_lux.w * nl * info.shadow);

    uint width, height, mip_count;
    prefiltered_map.GetDimensions(0, width, height, mip_count);
    float3 irradiance = irradiance_map.SampleLevel(ibl_sampler, n, 0).rgb;
    float3 reflection = prefiltered_map.SampleLevel(ibl_sampler, reflect(-v, n), roughness * (mip_count - 1)).rgb;
    float2 dfg = brdf_map.SampleLevel(ibl_sampler, float2(nv, roughness), 0);
    float3 reflected_fraction = saturate(f0 * dfg.x + dfg.y);
    float3 ibl = (irradiance * diffuse * (1 - reflected_fraction) + reflection * reflected_fraction) * info.occlusion;
    return min(direct + ibl + info.emission, 65504);
}
