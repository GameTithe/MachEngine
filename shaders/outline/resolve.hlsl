bool outline_edge(int2 center, int2 neighbor, uint tag, int2 image_size) {
    if (any(neighbor < 0) || any(neighbor >= image_size)) return false;
    uint adjacent = object_mask.Load(int3(neighbor, 0)).x;
    if (adjacent == 65535) return false;
    if (adjacent != tag) return true;
    float depth_gap = abs(depth.Load(int3(center, 0)) - depth.Load(int3(neighbor, 0)));
    float3 a = normals.Load(int3(center, 0)).xyz;
    float3 b = normals.Load(int3(neighbor, 0)).xyz;
    return depth_gap > 0.02 || dot(a, b) < 0.7;
}

float4 resolve_style(int2 pixel) {
    float4 color = hdr.Load(int3(pixel, 0));
    uint2 mask = object_mask.Load(int3(pixel, 0));
    if (mask.x == 0 || mask.x == 65535 || mask.y == 0) return color;
    uint width, height;
    object_mask.GetDimensions(width, height);
    int2 dimensions = int2(width, height);
    float radius = mask.y / 16.0;
    [loop] for (int distance = 1; distance <= ceil(radius); ++distance) {
        int2 horizontal = int2(distance, 0);
        int2 vertical = int2(0, distance);
        if (outline_edge(pixel, pixel - horizontal, mask.x, dimensions)
            || outline_edge(pixel, pixel + horizontal, mask.x, dimensions)
            || outline_edge(pixel, pixel - vertical, mask.x, dimensions)
            || outline_edge(pixel, pixel + vertical, mask.x, dimensions)) {
            float coverage = saturate(radius - distance + 1);
            return float4(lerp(color.rgb, resolve_settings.yzw, coverage), color.a);
        }
    }
    return color;
}
