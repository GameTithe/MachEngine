#pragma once

#include "viewport.hpp"

#include "apps/player/asset_render_session.hpp"
#include "engine/camera/view.hpp"
#include "engine/contracts/animation_pose.hpp"
#include "engine/contracts/primitive_mesh.hpp"
#include "engine/world/world.hpp"
#include "modules/maha.render.pbr/pbr.hpp"
#include "modules/maha.render.toon/toon.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_danimation();
}

namespace maha::studio::viewport_detail {

using kernel::Mat4;
using kernel::Vec3;
using kernel::Vec4;
using modules::Json;
using modules::ValidationError;

template<class T>
T checked(kernel::Result<T> result)
{
    if (!result) throw ValidationError(result.error().code, result.error().path, result.error().message);
    return std::move(*result);
}

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double n) { return {a.x * n, a.y * n, a.z * n}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Vec3 unit(Vec3 v) { return v * (1 / std::max(1e-12, std::hypot(v.x, v.y, v.z))); }
inline Vec3 transform(Vec3 v, const Mat4& m, double w = 1)
{
    const auto p = Vec4{v.x, v.y, v.z, w} * m;
    return {p.x, p.y, p.z};
}
inline Json array(Vec3 v) { return {v.x, v.y, v.z}; }
inline Json array(ImVec2 v) { return {v.x, v.y}; }

inline double number(const Json& value)
{
    if (!value.is_number() || !std::isfinite(value.get<double>()))
        throw ValidationError("E_VIEWPORT", "/value", "Expected a finite number");
    return value.get<double>();
}

inline void tuple_size(const Json& value, std::size_t count)
{
    if (!value.is_array() || value.size() != count)
        throw ValidationError("E_VIEWPORT", "/value", "Unexpected vector dimension");
}

inline Vec3 vector3(const Json& v)
{
    tuple_size(v, 3);
    return {number(v[0]), number(v[1]), number(v[2])};
}

inline kernel::Quat quaternion(const Json& v)
{
    tuple_size(v, 4);
    return {number(v[0]), number(v[1]), number(v[2]), number(v[3])};
}

struct Bounds {
    Vec3 lo{}, hi{};
    bool empty{true};

    void include(Vec3 v)
    {
        if (empty) lo = hi = v;
        empty = false;
        lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
        hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
    }

    Vec3 center() const { return (lo + hi) * 0.5; }

    std::array<Vec3, 8> corners(const Mat4& world) const
    {
        std::array<Vec3, 8> points;
        for (int i = 0; i < 8; ++i)
            points[i] = transform({(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z}, world);
        return points;
    }

    bool intersects(Vec3 o, Vec3 d, double limit) const
    {
        double near_t = 0;
        const auto slab = [&](double a, double b, double p, double v) {
            if (std::abs(v) < 1e-12) return p >= a && p <= b;
            double t0 = (a - p) / v, t1 = (b - p) / v;
            if (t1 < t0) std::swap(t0, t1);
            near_t = std::max(near_t, t0);
            limit = std::min(limit, t1);
            return near_t <= limit;
        };
        return slab(lo.x, hi.x, o.x, d.x) && slab(lo.y, hi.y, o.y, d.y) && slab(lo.z, hi.z, o.z, d.z);
    }
};

struct Item {
    std::string id;
    bool actor{};
    Bounds bounds;
    std::vector<Vec3> vertices;
    std::vector<std::size_t> indices;
    std::optional<GroundLimits> ground;

    void append(Vec3 p)
    {
        bounds.include(p);
        vertices.push_back(p);
    }

    void fallback_bounds(const Json& components)
    {
        if (!bounds.empty) return;
        Vec3 half{0.12, 0.12, 0.12}, center{};
        if (components.contains("collider")) {
            const auto& c = components.at("collider");
            center = vector3(c.at("local_offset"));
            if (c.at("shape") == "box") half = vector3(c.at("half_extents"));
            else {
                const auto r = number(c.at("radius"));
                half = {r, r, c.value("total_height", 2 * r) * 0.5};
            }
        }
        bounds.include(center - half);
        bounds.include(center + half);
    }

    // Keep the local ray unnormalised so its distance stays comparable across non-uniformly scaled nodes.
    bool hit(const contracts::AimRay& ray, const Mat4& inverse, double& nearest) const
    {
        const auto o = transform(ray.origin_m, inverse);
        const auto d = transform(ray.unit_direction, inverse, 0);
        if (!bounds.intersects(o, d, nearest)) return false;
        bool found = false;
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            const auto a = vertices[indices[i]];
            const auto e1 = vertices[indices[i + 1]] - a, e2 = vertices[indices[i + 2]] - a;
            const auto p = cross(d, e2);
            const double det = dot(e1, p);
            if (std::abs(det) < 1e-12) continue;
            const auto s = o - a;
            const double u = dot(s, p) / det;
            if (u < 0 || u > 1) continue;
            const auto q = cross(s, e1);
            const double v = dot(d, q) / det;
            if (v < 0 || u + v > 1) continue;
            const double t = dot(e2, q) / det;
            if (t >= 0 && t < nearest) {
                nearest = t;
                found = true;
            }
        }
        return found;
    }
};

struct Scene {
    std::filesystem::path project;
    runtime::AssetRenderSession::Cache meshes;
    render::SceneStyleShaders shaders;
    contracts::RenderSnapshot authored, frame;
    std::map<std::string, std::size_t, std::less<>> lookup;
    std::vector<Item> items;
    std::vector<kernel::TransformNode> nodes;
    std::vector<Mat4> world, inverse;
    std::vector<Mat4> part_local;
    ViewportEvent preview;

    std::optional<std::size_t> find(std::string_view id) const
    {
        const auto it = lookup.find(id);
        if (it == lookup.end()) return std::nullopt;
        return it->second;
    }

    std::size_t index(std::string_view id) const
    {
        if (const auto i = find(id)) return *i;
        throw ValidationError("E_ENTITY", std::string(id), "Unknown viewport entity");
    }

    std::optional<GroundLimits> ground_limits(std::size_t i) const
    {
        auto limits = items[i].ground;
        if (limits && nodes[i].parent) {
            const auto basis = transform({1,0,0}, world[*nodes[i].parent], 0);
            const double scale = std::max(1e-9, std::hypot(basis.x, basis.y, basis.z));
            limits->min_scale /= scale;
            limits->max_scale /= scale;
        }
        return limits;
    }

    void update_world(const std::vector<kernel::TransformNode>& edited)
    {
        auto matrices = checked(kernel::world_matrices(edited));
        std::vector<Mat4> inverses;
        inverses.reserve(matrices.size());
        for (const auto& matrix : matrices) inverses.push_back(checked(kernel::inverse(matrix)));
        world = std::move(matrices);
        inverse = std::move(inverses);
    }

    void load(const std::filesystem::path& root, const Json& inspected, const Scene& previous)
    {
        project = root;
        const std::array definitions{modules::RegisterModule_maha_dassets(), modules::RegisterModule_maha_danimation()};
        modules::ModuleHost host(definitions);
        const std::array<std::string, 2> order{"maha.assets", "maha.animation"};
        if (!host.start(order)) throw ValidationError("E_VIEWPORT", "/modules", "Cannot start viewport asset services");
        runtime::AssetRenderSession assets(root, host);
        const runtime::AssetRenderSession::Cache empty;
        const auto& cached = root == previous.project ? previous.meshes : empty;
        const auto source = checked(world::AuthoringWorld::from_json(inspected.at("scene"),
            [&](kernel::Uuid id) { return assets.ensure_loaded(id, &cached); }));
        authored = checked(source.create_play_world()->capture(0, inspected.at("revision").get<std::uint64_t>(), 1.0));
        assets.append_mesh_draws(authored);
        meshes = std::move(assets).release_assets();

        const auto& style = inspected.at("bindings").at("render.style").get_ref<const std::string&>();
        const auto& settings = inspected.at("settings");
        if (style == toon::module_id) {
            shaders = toon::shader_sources();
            authored.lighting = checked(toon::configure(settings));
        } else if (style == pbr::pbr_module) {
            shaders = {pbr::pbr_shader_source(), {}, true, false};
            authored.lighting = checked(pbr::configure(settings, root)).lighting;
        } else {
            throw ValidationError("E_VIEWPORT_STYLE", "/bindings/render.style", "Unsupported viewport render style");
        }

        const auto document = source.to_json();
        const auto& entities = document.at("entities");
        for (const auto& e : entities) lookup.emplace(e.at("id").get<std::string>(), lookup.size());
        for (const auto& e : entities) {
            const auto& c = e.at("components");
            const auto& t = c.at("transform");
            kernel::TransformNode node;
            node.local = {vector3(t.at("translation")), quaternion(t.at("rotation")), vector3(t.at("scale"))};
            if (!e.at("parent").is_null()) node.parent = index(e.at("parent").get_ref<const std::string&>());
            nodes.push_back(node);
            items.push_back({e.at("id").get<std::string>(), c.contains("character_motor")});
        }
        if (settings.contains("project_sections") && settings.at("project_sections").contains("studio.game")) {
            const auto& game = settings.at("project_sections").at("studio.game").at("data");
            for (const auto& binding : game.at("roles")) {
                if (!binding.contains("ground")) continue;
                if (const auto i = find(binding.at("entity").get_ref<const std::string&>())) {
                    const auto& limits = binding.at("ground");
                    items[*i].ground = GroundLimits{limits.at("min_scale").get<double>(), limits.at("max_scale").get<double>()};
                }
            }
        }
        update_world(nodes);
        for (const auto& draw : authored.draws) {
            auto& item = items[index(draw.entity.value().str())];
            const auto mesh = contracts::primitive_mesh(draw.mesh).value();
            for (const auto v : mesh.vertices) item.append({v.x, v.y, v.z});
            item.indices.assign(mesh.indices.begin(), mesh.indices.end());
        }

        // Build the pick geometry once from the same bind pose and node matrices as the player.
        for (const auto& draw : authored.mesh_draws) {
            const auto i = index(draw.entity.value().str());
            auto& item = items[i];
            const auto local = draw.world * inverse[i];
            part_local.push_back(local);
            const auto& mesh = draw.asset->primitives.at(draw.primitive);
            const auto base = item.vertices.size();
            for (const auto& v : mesh.vertices) {
                Vec3 p{v.position[0], v.position[1], v.position[2]};
                if (mesh.skinned && draw.pose) {
                    animation::SkinInfluences influences;
                    std::ranges::copy(v.joints, influences.joints.begin());
                    std::ranges::copy(v.weights, influences.weights.begin());
                    p = checked(animation::skin_position(p, influences, draw.pose->joint_palette));
                }
                item.append(transform(p, local));
            }
            for (const auto vertex : mesh.indices) item.indices.push_back(base + vertex);
        }
        for (std::size_t i = 0; i < items.size(); ++i) items[i].fallback_bounds(entities[i].at("components"));
        frame = authored;
    }

    void apply(const ViewportEvent& event)
    {
        auto edits = nodes;
        std::optional<std::array<float, 4>> color;
        if (!event.field.empty()) {
            const auto i = index(event.entity);
            auto& t = edits[i].local;
            if (event.field == "translation") t.translation = vector3(event.value);
            else if (event.field == "scale") t.scale = vector3(event.value);
            else if (event.field == "rotation") t.rotation = quaternion(event.value);
            else if (event.field == "color" && !items[i].indices.empty()) {
                tuple_size(event.value, 4);
                color.emplace();
                for (std::size_t k = 0; k < 4; ++k) {
                    const auto component = number(event.value[k]);
                    if (component < 0 || component > 1)
                        throw ValidationError("E_VIEWPORT", "/color", "Color must be between zero and one");
                    (*color)[k] = static_cast<float>(component);
                }
            } else throw ValidationError("E_VIEWPORT", "/field", "Unsupported preview field");
        }
        update_world(edits);
        frame.draws = authored.draws;
        frame.mesh_draws = authored.mesh_draws;
        for (auto& draw : frame.draws) {
            const auto id = draw.entity.value().str();
            draw.world = world[index(id)];
            if (color && id == event.entity) draw.color = *color;
        }
        for (std::size_t j = 0; j < frame.mesh_draws.size(); ++j) {
            auto& draw = frame.mesh_draws[j];
            const auto id = draw.entity.value().str();
            draw.world = part_local[j] * world[index(id)];
            if (color && id == event.entity) draw.tint = *color;
        }
        preview = event;
    }

    std::optional<std::size_t> pick(const contracts::AimRay& ray, double far_m) const
    {
        std::optional<std::size_t> result;
        for (std::size_t i = 0; i < items.size(); ++i)
            if (!items[i].indices.empty() && items[i].hit(ray, inverse[i], far_m)) result = i;
        return result;
    }
};

}
