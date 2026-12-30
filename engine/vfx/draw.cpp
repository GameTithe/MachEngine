#include "engine/vfx/resources.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace maha::vfx {
namespace {

using V = kernel::Vec3;
using Color = std::array<float, 4>;
using UV = std::array<float, 2>;
using Vertex = contracts::RenderVfxVertex;
using Batch = contracts::RenderVfxBatch;
using Blend = contracts::RenderVfxBlend;
using Shape = contracts::RenderVfxShape;

V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, double b) { return {a.x * b, a.y * b, a.z * b}; }
V cross(V a, V b) { return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }
double dot(V a, V b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
V unit(V a, V fallback = {})
{
    const auto length = std::sqrt(dot(a, a));
    return length > 1e-9 ? a * (1. / length) : fallback;
}
V xyz(const float* p) { return {p[0], p[1], p[2]}; }
std::array<float, 3> pack(V v) { return {float(v.x), float(v.y), float(v.z)}; }

V rotate(const float* q, V v)
{
    const auto axis = xyz(q);
    const auto t = cross(axis, v) * 2.;
    return v + t * q[3] + cross(axis, t);
}

void turn(V& right, V& up, double radians)
{
    const double c = std::cos(radians), s = std::sin(radians);
    const V r = right;
    right = r * c + up * s;
    up = up * c - r * s;
}

struct Surface {
    Batch batch;
    const Texture* sprite{};
    const aetherfx_material* material{};

    Color shade(const float* color, float alpha, float emission) const
    {
        if (material) alpha *= material->opacity;
        Color result{0, 0, 0, alpha};
        for (int i = 0; i < 3; ++i) {
            const auto tint = material ? material->base_color[i] : 1.f;
            const auto glow = material ? material->emissive_color[i] * (emission + material->emissive_intensity) : emission;
            result[i] = color[i] * tint * (1.f + glow);
            if (batch.blend == Blend::premultiplied) result[i] *= alpha;
        }
        return result;
    }
};

struct Rect { float left{}, top{}, right{1}, bottom{1}; };

// Frames run horizontally. Each frame may contain its own grid of sprite cells.
Rect sprite_uv(const Texture& texture, const struct aetherfx_particle_system_info& info, float seconds, float life)
{
    const auto index = [&](int count) {
        return info.sprite_fps > 0 ? int(std::fmod(std::floor(double(seconds) * info.sprite_fps), count))
                                   : std::clamp(int(life * count), 0, count - 1);
    };
    const auto frame = index(texture.frames);
    const auto columns = std::max(1, info.sprite_columns);
    const auto rows = std::max(1, info.sprite_rows);
    const int cell = index(rows * columns);
    const float w = 1.f / (columns * texture.frames), h = 1.f / rows;
    const float x = (frame * columns + cell % columns) * w, y = (cell / columns) * h;
    const float dx = .5f / texture.image->width, dy = .5f / texture.image->height;
    // In AetherFX +V points along the billboard up axis, including within flipbook cells.
    return {x + dx, y + h - dy, x + w - dx, y + dy};
}

// AetherFX feathers untextured trails across their width. Share one mask between all frames.
const std::shared_ptr<const contracts::RenderTextureMip>& trail_mask()
{
    static const std::shared_ptr<const contracts::RenderTextureMip> mask = [] {
        auto image = std::make_shared<contracts::RenderTextureMip>();
        image->width = 1;
        image->height = 65;
        for (unsigned y = 0; y < image->height; ++y) {
            const float t = 1.f - std::abs(2.f * y / (image->height - 1) - 1.f);
            const auto alpha = static_cast<std::uint8_t>(255.f * t * t * (3.f - 2.f * t) + .5f);
            image->rgba.insert(image->rgba.end(), {255, 255, 255, alpha});
        }
        return image;
    }();
    return mask;
}

struct Painter {
    Frame& frame;
    const Resources& resources;
    const aetherfx_runtime* runtime;
    Transform transform;
    V right, up, forward;
    double cosine, sine;

    Painter(Frame& frame, const Resources& resources, const aetherfx_runtime* runtime, Transform transform)
        : frame(frame), resources(resources), runtime(runtime), transform(transform),
          cosine(std::cos(transform.yaw)), sine(std::sin(transform.yaw))
    {
        // The game uses row vectors. Normalize the first two columns to remove FOV and aspect.
        const auto& m = frame.snapshot.view_projection.rows;
        right = unit({m[0][0], m[1][0], m[2][0]});
        up = unit({m[0][1], m[1][1], m[2][1]});
        forward = cross(right, up);
    }

    V direction(V v) const
    {
        // AetherFX authors face -Z. In Mach the zero-yaw attack faces +X and height is Z.
        const V w{-v.z, v.x, v.y};
        return {w.x * cosine - w.y * sine, w.y * cosine + w.x * sine, w.z};
    }

    V world(V p) const { return transform.origin + direction(p) * transform.scale; }

    const Texture* texture(const char* id) const
    {
        if (!id || !*id) return nullptr;
        const int index = aetherfx_texture_index(resources.plan.get(), id);
        return index < 0 ? nullptr : &resources.textures.at(index);
    }

    Surface surface(const char* material_id, const char* sprite, int blend, Shape shape = Shape::solid) const
    {
        Surface out;
        auto& batch = out.batch;
        batch.shape = shape;
        if (material_id && *material_id) {
            const int index = aetherfx_material_index(resources.plan.get(), material_id);
            check_status(index, material_id);
            out.material = &resources.materials.at(index);
            const auto& m = *out.material;
            batch.lit = m.shading == AETHERFX_SHADING_LIT;
            blend = m.blend;
            if (!sprite || !*sprite) sprite = m.base_texture;
            if (const auto* noise = texture(m.noise_texture)) batch.noise = noise->image;
            batch.dissolve = m.dissolve;
            batch.erosion = m.erosion;
            batch.fresnel_power = m.fresnel_power;
            for (int i = 0; i < 3; ++i)
                batch.rim[i] = m.emissive_color[i] * std::max(m.emissive_intensity, .35f) * 2;
            if (m.soft_particle) batch.soft_distance = m.depth_fade * transform.scale;
        }
        out.sprite = texture(sprite);
        if (out.sprite) batch.texture = out.sprite->image;
        batch.blend = blend == AETHERFX_BLEND_ALPHA ? Blend::alpha :
            blend == AETHERFX_BLEND_PREMULTIPLIED ? Blend::premultiplied : Blend::additive;
        return out;
    }

    bool room(std::size_t count)
    {
        if (count > 1'200'000 - frame.vertices || frame.snapshot.vfx.size() >= 2048) {
            frame.truncated = true;
            return false;
        }
        frame.vertices += count;
        return true;
    }

    void finish(Surface& surface)
    {
        if (!surface.batch.vertices.empty()) frame.snapshot.vfx.push_back(std::move(surface.batch));
    }

    void quad(Batch& batch, V center, V x, V y, Color color, Rect uv = {}, float life = 0,
              float seed = 0, V normal = {})
    {
        if (!room(6)) return;
        auto vertex = [&](V p, UV tex) { return Vertex{pack(p), tex, color, life, seed, pack(normal)}; };
        const auto a = vertex(center - x + y, {uv.left, uv.top});
        const auto b = vertex(center + x + y, {uv.right, uv.top});
        const auto c = vertex(center + x - y, {uv.right, uv.bottom});
        const auto d = vertex(center - x - y, {uv.left, uv.bottom});
        batch.vertices.insert(batch.vertices.end(), {a, b, c, a, c, d});
    }

    struct Mesh {
        const float *positions{}, *normals{}, *uv{};
        const uint32_t* indices{};
        std::size_t count{};
    };

    Mesh mesh(std::string id, unsigned variant) const
    {
        if (variant) id += "#" + std::to_string(variant);
        auto* plan = resources.plan.get();
        const auto index = aetherfx_mesh_index(plan, id.c_str());
        check_status(index, id);
        struct aetherfx_mesh_info info{};
        check_status(aetherfx_mesh_info(plan, index, &info), id);
        return {aetherfx_mesh_positions(plan, index), aetherfx_mesh_normals(plan, index),
            aetherfx_mesh_uvs(plan, index), aetherfx_mesh_indices(plan, index), info.index_count};
    }

    void draw_mesh(Batch& batch, const Mesh& data, Color color, V center, V x, V y, V z, float life, float seed)
    {
        if (!room(data.count)) return;
        const auto nx = cross(y, z), ny = cross(z, x), nz = cross(x, y);
        const auto sign = dot(x, nx) < 0 ? -1. : 1.;
        for (std::size_t i = 0; i < data.count; ++i) {
            const auto k = data.indices[i];
            const auto p = xyz(data.positions + k*3);
            Vertex vertex{pack(world(center + x*p.x + y*p.y + z*p.z)), {}, color, life, seed};
            if (data.uv) vertex.uv = {data.uv[k*2], data.uv[k*2+1]};
            if (data.normals) {
                const auto n = xyz(data.normals + k*3);
                vertex.normal = pack(direction(unit(nx*n.x + ny*n.y + nz*n.z) * sign));
            }
            batch.vertices.push_back(vertex);
        }
    }

    void particles(int index)
    {
        struct aetherfx_particle_system_info info{};
        check_status(aetherfx_particle_system_info(runtime, index, &info), "particles");
        if (!info.count || info.render_mode == AETHERFX_RENDER_NONE || info.render_mode == AETHERFX_RENDER_RIBBON) return;
        auto s = surface(info.material_id, info.sprite_id, info.blend);
        auto& batch = s.batch;
        if (info.soft_particle_distance > 0) batch.soft_distance = info.soft_particle_distance * transform.scale;
        std::vector<Mesh> meshes;
        if (info.render_mode == AETHERFX_RENDER_MESH) {
            for (int i = 0; i < info.mesh_variants; ++i) meshes.push_back(mesh(info.mesh_id, i));
        } else {
            if (!s.sprite) batch.shape = Shape::soft_disc;
            batch.vertices.reserve(info.count * 6);
        }
        const auto* positions = aetherfx_particle_position(runtime, index);
        const auto* velocities = aetherfx_particle_velocity(runtime, index);
        const auto* colors = aetherfx_particle_color(runtime, index);
        const auto* opacity = aetherfx_particle_opacity(runtime, index);
        const auto* emission = aetherfx_particle_emissive(runtime, index);
        const auto* sizes = aetherfx_particle_size(runtime, index);
        const auto* angles = aetherfx_particle_rotation(runtime, index);
        const auto* lives = aetherfx_particle_custom0(runtime, index);
        const auto* ages = aetherfx_particle_age(runtime, index);
        const auto* seeds = aetherfx_particle_seed(runtime, index);
        const auto* orientations = aetherfx_particle_orientation(runtime, index);
        const auto* scales = aetherfx_particle_scale3(runtime, index);
        const auto* variants = aetherfx_particle_variant(runtime, index);
        for (std::size_t k = 0; k < info.count && !frame.truncated; ++k) {
            if (opacity[k] <= 0 || sizes[k] <= 0) continue;
            const auto p = xyz(positions + k*3);
            const auto color = s.shade(colors + k*4, opacity[k], emission[k]);
            const auto seed = float(seeds[k] >> 8) / 16777216.f;
            if (!meshes.empty()) {
                const auto* q = orientations + k*4;
                const auto scale = xyz(scales + k*3) * sizes[k];
                draw_mesh(batch, meshes.at(variants[k]), color, p, rotate(q, {scale.x, 0, 0}),
                    rotate(q, {0, scale.y, 0}), rotate(q, {0, 0, scale.z}), lives[k], seed);
                continue;
            }
            V x = right, y = up;
            if (info.align_to_velocity || info.render_mode == AETHERFX_RENDER_STRETCHED_BILLBOARD) {
                const auto v = direction(xyz(velocities + k*3));
                y = unit(v - forward*dot(forward, v), up);
                x = cross(y, forward);
                if (info.render_mode == AETHERFX_RENDER_STRETCHED_BILLBOARD)
                    y = y * (1 + info.velocity_stretch * std::sqrt(dot(v, v)));
            } else turn(x, y, angles[k]);
            const auto r = sizes[k] * .5f * transform.scale;
            const auto uv = s.sprite ? sprite_uv(*s.sprite, info, ages[k], lives[k]) : Rect{};
            quad(batch, world(p), x*r, y*r, color, uv, lives[k], seed);
        }
        finish(s);
    }

    struct Point {
        V position;
        float width, u;
        Color color;
        float age{};
    };

    template<class At>
    void ribbon(Batch& batch, std::size_t count, At at)
    {
        if (count < 2 || !room((count - 1) * 6)) return;
        Vertex previous_a, previous_b;
        V last_side = up;
        for (std::size_t i = 0; i < count; ++i) {
            const auto p = at(i);
            const auto tangent = at(std::min(i+1, count-1)).position - at(i ? i-1 : i).position;
            auto side = unit(cross(tangent, forward), last_side);
            if (i && dot(side, last_side) < 0) side = side * -1;
            last_side = side;
            side = side * (.5 * p.width * transform.scale);
            Vertex a{pack(p.position - side), {p.u, 0}, p.color, p.age};
            Vertex b{pack(p.position + side), {p.u, 1}, p.color, p.age};
            if (i) batch.vertices.insert(batch.vertices.end(), {previous_a, previous_b, b, previous_a, b, a});
            previous_a = a;
            previous_b = b;
        }
    }

    void trail(int index)
    {
        struct aetherfx_trail_info info{};
        check_status(aetherfx_trail_info(runtime, index, &info), "trail");
        auto s = surface(info.material_id, nullptr, info.blend);
        if (!s.batch.texture) s.batch.texture = trail_mask();
        for (std::size_t i = 0; i < info.ribbon_count && !frame.truncated; ++i) {
            const aetherfx_trail_vertex* vertices{};
            std::size_t count{};
            check_status(aetherfx_trail_ribbon(runtime, index, int(i), &vertices, &count), info.id);
            ribbon(s.batch, count, [&](std::size_t k) {
                const auto& v = vertices[k];
                return Point{world(xyz(v.position)), v.width, v.u,
                    s.shade(v.color, v.opacity, v.emissive), v.normalized_age};
            });
        }
        finish(s);
    }

    void beam(int index)
    {
        struct aetherfx_beam_info info{};
        struct aetherfx_beam_style style{};
        check_status(aetherfx_beam_info(runtime, index, &info), "beam");
        check_status(aetherfx_beam_style(runtime, index, &style), info.id);
        auto s = surface(info.material_id, nullptr, info.blend, Shape::beam);
        const float width = std::max({style.glow_width, style.core_width * 3, 1e-6f});
        s.batch.beam_core = style.core_width / width;
        for (std::size_t i = 0; i < style.path_count + style.ghost_count && !frame.truncated; ++i) {
            struct aetherfx_beam_path path{};
            check_status(i < style.path_count ? aetherfx_beam_path(runtime, index, int(i), &path) :
                aetherfx_beam_ghost(runtime, index, int(i - style.path_count), &path), info.id);
            ribbon(s.batch, path.vertex_count, [&](std::size_t k) {
                return Point{world(xyz(path.position + k*3)), path.width[k] * width,
                    float(k) / float(path.vertex_count - 1),
                    s.shade(info.color, path.intensity[k] * path.fade, info.emissive)};
            });
        }
        finish(s);
        if (!style.flare_count) return;
        auto flares = surface(nullptr, nullptr, AETHERFX_BLEND_ADDITIVE, Shape::soft_disc);
        for (std::size_t i = 0; i < style.flare_count; ++i) {
            struct aetherfx_beam_flare flare{};
            check_status(aetherfx_beam_flare(runtime, index, int(i), &flare), info.id);
            const float radius = flare.radius * transform.scale;
            quad(flares.batch, world(xyz(flare.position)), right*radius, up*radius,
                flares.shade(info.color, flare.intensity, info.emissive));
        }
        finish(flares);
    }

    void decal(int index)
    {
        struct aetherfx_decal_info info{};
        check_status(aetherfx_decal_info(runtime, index, &info), "decal");
        auto s = surface(info.material_id, info.texture_id, info.blend, info.circle ? Shape::soft_disc : Shape::solid);
        const auto n = unit(direction(xyz(info.normal)), {0, 0, 1});
        V x = unit(cross({0, 1, 0}, n), {1, 0, 0}), y = cross(n, x);
        turn(x, y, info.rotation_deg * std::numbers::pi / 180.);
        quad(s.batch, world(xyz(info.position)) + n * .003, x * (info.size[0] * .5 * transform.scale),
             y * (info.size[1] * .5 * transform.scale), s.shade(info.color, info.opacity, info.emissive), {}, 0, 0, n);
        finish(s);
    }

    void instance(int index)
    {
        struct aetherfx_mesh_instance_info info{};
        check_status(aetherfx_mesh_instance_info(runtime, index, &info), "mesh instance");
        if (!info.visible) return;
        auto s = surface(info.material_id, nullptr, AETHERFX_BLEND_ALPHA);
        const float* m = info.transform;
        draw_mesh(s.batch, mesh(info.mesh_id, 0), s.shade(info.color, info.color[3], info.emissive),
            xyz(m+12), xyz(m), xyz(m+4), xyz(m+8), 0, 0);
        finish(s);
    }

    void light(int index)
    {
        struct aetherfx_light_info info{};
        check_status(aetherfx_light_info(runtime, index, &info), "light");
        if (info.intensity <= 0 || info.radius <= 0) return;
        auto& lights = frame.snapshot.vfx_lights;
        if (lights.size() < contracts::max_vfx_lights) {
            contracts::RenderVfxLight light{pack(world(xyz(info.position))), info.radius * transform.scale,
                pack(xyz(info.color) * info.intensity)};
            if (info.type == AETHERFX_LIGHT_SPOT) {
                light.direction = pack(unit(direction(xyz(info.direction)), {0, 0, -1}));
                light.cone_cos = std::cos(info.cone_angle_deg * std::numbers::pi_v<float> / 180.f);
            }
            lights.push_back(light);
        }
        // Keep the source visible even when no opaque surface intersects the light.
        auto s = surface(nullptr, nullptr, AETHERFX_BLEND_ADDITIVE, Shape::soft_disc);
        const auto r = std::min(info.radius * .16f, 2.f) * transform.scale;
        quad(s.batch, world(xyz(info.position)), right * r, up * r,
             s.shade(info.color, std::min(.65f, std::log1p(info.intensity) * .07f), 0));
        finish(s);
    }
};

}

void draw(Frame& frame, const Resources& resources, const aetherfx_runtime* runtime, Transform transform)
{
    Painter painter(frame, resources, runtime, transform);
    auto visit = [&](int count, auto fn) {
        check_status(count, "frame");
        for (int i = 0; i < count && !frame.truncated; ++i) (painter.*fn)(i);
    };
    visit(aetherfx_runtime_decal_count(runtime), &Painter::decal);
    visit(aetherfx_runtime_mesh_instance_count(runtime), &Painter::instance);
    visit(aetherfx_runtime_particle_system_count(runtime), &Painter::particles);
    visit(aetherfx_runtime_trail_count(runtime), &Painter::trail);
    visit(aetherfx_runtime_beam_count(runtime), &Painter::beam);
    visit(aetherfx_runtime_light_count(runtime), &Painter::light);
}

}
