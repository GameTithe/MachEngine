#include "viewport_scene.hpp"

#include <numbers>

namespace maha::studio {
using namespace viewport_detail;

namespace {

constexpr std::array<Vec3, 3> axes{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
constexpr std::array<ImU32, 3> colors{
    IM_COL32(255, 101, 106, 255), IM_COL32(116, 222, 135, 255), IM_COL32(82, 163, 255, 255)};
constexpr std::array<const char*, 4> names{"x", "y", "z", "center"};
constexpr ImU32 shadow = IM_COL32(8, 18, 29, 188);
constexpr ImU32 accent = IM_COL32(67, 239, 212, 255);
constexpr ImU32 hot = IM_COL32(255, 224, 122, 255);
constexpr double min_distance = 0.12, max_distance = 2000;
constexpr double vertical_fov = 48 * std::numbers::pi / 180;
constexpr double tau = 2 * std::numbers::pi;
constexpr double near_m = 0.025, far_m = 4096;

float dot2(ImVec2 a, ImVec2 b) { return a.x * b.x + a.y * b.y; }
float length(ImVec2 a) { return std::hypot(a.x, a.y); }
ImVec2 unit2(ImVec2 v) { return v / std::max(0.001f, length(v)); }

struct View {
    ImVec2 origin{}, size{960, 540};
    Vec3 target{0, 0, 0.85};
    double yaw{118}, pitch{30}, distance{9};
    double speed{4};
    bool flying{};
    bool positive_x_right{};
    double fov{vertical_fov};
    camera::CameraView camera;
    Vec3 right{}, up{}, forward{};

    double aspect() const { return size.x / size.y; }
    double meters_per_pixel(double depth) const { return 2 * depth * std::tan(fov * 0.5) / size.y; }

    void update(contracts::RenderSnapshot& frame)
    {
        const double y = kernel::radians_from_degrees(yaw), p = kernel::radians_from_degrees(pitch);
        forward = camera::forward_from_angles(y, p);
        right = {-std::sin(y), std::cos(y), 0};
        up = cross(forward, right);
        const auto eye = target - forward * distance;
        camera = checked(camera::make_perspective_view(eye, y, p, {fov, near_m, far_m},
            std::nullopt, 1, static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)));
        // Some games place positive world X on the right when looking north. Keep picking in the same basis.
        if (positive_x_right) {
            for (auto& row : camera.sample.unjittered_view_projection.rows) row[0] *= -1;
            right = right * -1.0;
        }
        frame.view_projection = camera.sample.unjittered_view_projection;
        frame.reflected_view = positive_x_right;
        frame.lighting.eye_m = eye;
    }

    void frame_bounds(const Bounds& bounds, double occupancy)
    {
        target = bounds.center();
        distance = 0.5;
        for (const auto p : bounds.corners(Mat4::identity())) {
            const auto v = p - target;
            const double extent = std::max(std::abs(dot(v, right)) / aspect(), std::abs(dot(v, up)));
            distance = std::max(distance, extent / (occupancy * std::tan(fov * 0.5)) - dot(v, forward));
        }
        distance = std::min(distance, max_distance);
    }

    bool inside(ImVec2 pixel) const
    {
        const auto p = pixel - origin;
        return p.x >= 0 && p.y >= 0 && p.x < size.x && p.y < size.y;
    }

    std::optional<ImVec2> screen(Vec3 world) const
    {
        const auto p = Vec4{world.x, world.y, world.z, 1} * camera.sample.unjittered_view_projection;
        if (p.w < near_m || p.w > far_m) return {};
        return origin + ImVec2{static_cast<float>(0.5 + p.x / (2 * p.w)) * size.x,
                               static_cast<float>(0.5 - p.y / (2 * p.w)) * size.y};
    }

    // Clip in world space before projection so crossing the near plane cannot mirror the grid.
    void line(ImDrawList& draw, Vec3 a, Vec3 b, ImU32 color, float thickness = 1.0f) const
    {
        const double za = dot(a - camera.description.position_m, forward);
        const double zb = dot(b - camera.description.position_m, forward);
        constexpr double clip = near_m * 1.01;
        if (za < clip && zb < clip) return;
        if (za < clip) a = a + (b - a) * ((clip - za) / (zb - za));
        else if (zb < clip) b = b + (a - b) * ((clip - zb) / (za - zb));
        const auto p = screen(a), q = screen(b);
        if (p && q) draw.AddLine(*p, *q, color, thickness);
    }

    Json state() const
    {
        return {{"target", array(target)}, {"yaw_deg", yaw}, {"pitch_deg", pitch}, {"distance_m", distance}};
    }

    void set(const Json& input)
    {
        if (!input.is_object() || input.empty())
            throw ValidationError("E_CAMERA_VIEW", "/camera", "Expected camera properties");
        for (const auto& [key, value] : input.items()) {
            if (key == "target") target = vector3(value);
            else if (key == "yaw_deg") yaw = std::remainder(number(value), 360);
            else if (key == "pitch_deg") pitch = number(value);
            else if (key == "distance_m") distance = number(value);
            else throw ValidationError("E_CAMERA_VIEW", "/camera/" + key, "Unknown camera property");
        }
        if (std::abs(pitch) > 90 || distance < min_distance || distance > max_distance ||
            std::max({std::abs(target.x), std::abs(target.y), std::abs(target.z)}) > 1e7)
            throw ValidationError("E_CAMERA_VIEW", "/camera", "Camera outside editor navigation range");
    }
};

void bounds_lines(ImDrawList& draw, const View& view, const Scene& scene, std::size_t i, bool selected)
{
    const auto corners = scene.items[i].bounds.corners(scene.world[i]);
    const auto color = selected ? IM_COL32(79, 247, 220, 195) : IM_COL32(198, 235, 255, 135);
    for (int j = 0; j < 8; ++j) {
        for (int bit : {1, 2, 4}) {
            if (j & bit) continue;
            const auto a = corners[j], b = corners[j | bit];
            if (selected) view.line(draw, a, b, IM_COL32(10, 45, 52, 140), 2.5f);
            view.line(draw, a, b, color, 1.1f);
            if (!selected) continue;
            view.line(draw, a, a + (b - a) * 0.15, accent, 2.0f);
            view.line(draw, b, b + (a - b) * 0.15, accent, 2.0f);
        }
    }
}

void triad(ImDrawList& draw, const View& view)
{
    if (view.size.x < 110 || view.size.y < 110) return;
    const ImVec2 center = view.origin + ImVec2{view.size.x - 50, 49};
    draw.AddCircleFilled(center, 41, IM_COL32(12, 22, 33, 108), 48);
    draw.AddCircle(center, 41, IM_COL32(218, 249, 255, 37), 48);
    constexpr std::array<const char*, 3> labels{"X", "Y", "Z"};
    for (int i = 0; i < 3; ++i) {
        const ImVec2 v{static_cast<float>(dot(axes[i], view.right)), -static_cast<float>(dot(axes[i], view.up))};
        const auto end = center + v * 28;
        draw.AddLine(center, center - v * 18, IM_COL32(240, 246, 255, 100));
        draw.AddLine(center, end, colors[i], 2.5f);
        draw.AddCircleFilled(end, 8.5f, colors[i], 20);
        const auto font = ImGui::GetFont();
        const auto bounds = font->CalcTextSizeA(12, 100, 0, labels[i]);
        draw.AddText(font, 12, end - bounds * 0.5f, IM_COL32(9, 22, 37, 255), labels[i]);
    }
    draw.AddCircleFilled(center, 3.0f, IM_COL32(216, 238, 246, 255));
}

// Project the oriented object bounds onto the floor to avoid painting the editor grid across meshes.
using Shadow = std::array<Vec3, 8>;

std::vector<Shadow> floor_shadows(const Scene& scene, Vec3 eye)
{
    std::vector<Shadow> result;
    if (eye.z <= 0.01) return result;
    for (std::size_t i = 0; i < scene.items.size(); ++i) {
        if (scene.items[i].indices.empty()) continue;
        auto corners = scene.items[i].bounds.corners(scene.world[i]);
        if (std::ranges::none_of(corners, [](Vec3 v) { return v.z > 0.001; })) continue;
        if (std::ranges::all_of(corners, [&](Vec3 v) { return v.z >= eye.z; })) continue;
        for (auto& p : corners) {
            p.z = std::clamp(p.z, 0.0, eye.z * 0.999);
            p = eye + (p - eye) * (eye.z / (eye.z - p.z));
        }
        result.push_back(corners);
    }
    return result;
}

void floor_grid(ImDrawList& draw, const View& view, const Scene& scene)
{
    const double step = std::pow(10.0, std::floor(std::log10(view.distance * 0.28)));
    const auto shadows = floor_shadows(scene, view.camera.description.position_m);
    std::vector<std::pair<double, double>> gaps;
    for (int dimension = 0; dimension < 2; ++dimension) {
        const auto along = axes[dimension], across = axes[1 - dimension];
        const auto center = dot(view.target, along);
        const auto offset = std::round(dot(view.target, across) / step);
        const double span = view.distance * std::max(2.0, view.aspect());
        const auto count = std::min(65, static_cast<int>(std::ceil(span / step)));
        for (int j = -count; j <= count; ++j) {
            const auto coordinate = (offset + j) * step;
            const auto base = across * coordinate;
            const auto color = coordinate == 0
                ? (dimension ? IM_COL32(135, 246, 180, 85) : IM_COL32(255, 153, 148, 85))
                : IM_COL32(193, 230, 249, std::fmod(offset + j, 5) == 0 ? 56 : 28);
            gaps.clear();
            for (const auto& corners : shadows) {
                double from = center + span, to = center - span;
                for (int k = 0; k < 8; ++k) {
                    for (int bit : {1, 2, 4}) {
                        if (k & bit) continue;
                        const auto a = corners[k], b = corners[k | bit];
                        const auto da = dot(a - base, across), db = dot(b - base, across);
                        if ((da < 0) == (db < 0)) continue;
                        const auto x = dot(a + (b - a) * (da / (da - db)), along);
                        from = std::min(from, x);
                        to = std::max(to, x);
                    }
                }
                if (from < to) gaps.emplace_back(from, to);
            }
            std::ranges::sort(gaps);
            double start = center - span;
            const auto segment = [&](double end) {
                if (end > start) view.line(draw, base + along * start, base + along * end, color);
            };
            for (const auto& [a, b] : gaps) {
                segment(a);
                start = std::max(start, b);
            }
            segment(center + span);
        }
    }
}

constexpr int segments = 64;
constexpr int center_axis = 3;

struct Handle {
    int axis{};
    ImVec2 start{}, end{}, pixels_per_meter{};
    std::array<ImVec2, segments + 1> ring{};
    bool circular{};

    float distance(ImVec2 point, ImVec2* direction = nullptr) const
    {
        if (axis == center_axis) return length(point - start);
        float nearest = std::numeric_limits<float>::max();
        const auto segment = [&](ImVec2 a, ImVec2 b) {
            const auto v = b - a;
            const auto t = std::clamp(dot2(point - a, v) / std::max(0.001f, dot2(v, v)), 0.0f, 1.0f);
            const auto d = length(point - (a + v * t));
            if (d < nearest) {
                nearest = d;
                if (direction) *direction = unit2(v);
            }
        };
        if (circular) {
            for (int j = 0; j < segments; ++j) segment(ring[j], ring[j + 1]);
        } else segment(start, end);
        return nearest;
    }
};

std::vector<Handle> handles(const Scene& scene, const View& view, std::string_view selected, std::string_view tool)
{
    const auto index = scene.find(selected);
    if (!index || (tool != "move" && tool != "scale" && tool != "rotate")) return {};
    const auto& matrix = scene.world[*index];
    const auto pivot = transform({}, matrix);
    const auto center = view.screen(pivot);
    if (!center || !view.inside(*center)) return {};
    const auto depth = dot(pivot - view.camera.description.position_m, view.forward);
    const auto meters = view.meters_per_pixel(depth);
    const float radius = std::clamp(view.size.y * 0.145f, 46.0f, 82.0f);
    std::vector<Handle> result;
    result.reserve(4);
    for (int axis = 0; axis < 3; ++axis) {
        if (scene.items[*index].ground && ((tool == "move" && axis == 2) || (tool == "rotate" && axis != 2))) continue;
        Handle h;
        h.axis = axis;
        h.start = *center;
        if (tool == "rotate") {
            h.circular = true;
            const auto normal = unit(transform(axes[axis], matrix, 0));
            const auto u = unit(cross(normal, transform(axes[(axis + 2) % 3], matrix, 0)));
            const auto v = cross(normal, u);
            bool complete = true;
            for (int j = 0; j <= segments; ++j) {
                const double a = tau * j / segments;
                const auto p = view.screen(pivot + (u * std::cos(a) + v * std::sin(a)) * (radius * meters * 0.82));
                if (!p) {
                    complete = false;
                    break;
                }
                h.ring[j] = *p;
            }
            if (!complete) continue;
        } else {
            const auto direction = tool == "move" ? axes[axis] : unit(transform(axes[axis], matrix, 0));
            const auto p = view.screen(pivot + direction * meters);
            if (!p) continue;
            h.pixels_per_meter = (*p - *center) / static_cast<float>(meters);
            const auto factor = length(*p - *center);
            if (factor < 0.025f) continue;
            h.end = *center + unit2(*p - *center) * (radius * std::clamp(factor, 0.56f, 1.03f));
            h.start += unit2(h.end - *center) * 9;
        }
        result.push_back(h);
    }
    if (tool != "rotate") result.push_back({center_axis, *center, *center});
    return result;
}

const Handle* closest(const std::vector<Handle>& handles, ImVec2 p)
{
    float best = 8;
    const Handle* result = nullptr;
    for (const auto& h : handles) {
        if (h.axis == center_axis && length(p - h.start) <= 8) return &h;
        const auto distance = h.distance(p);
        if (distance < best) {
            result = &h;
            best = distance;
        }
    }
    return result;
}

// A projected center can be empty space, behind a wall, or covered by a gizmo. Verify click targets
// with the viewport's real picking path only when an external observer asks for them.
Json pick_screen(const View& view, const Scene& scene, std::size_t index, const std::vector<Handle>& handles)
{
    const auto& item = scene.items[index];
    if (item.indices.empty()) return nullptr;
    const auto& box = item.bounds;
    const auto c = box.center();
    const auto d = (box.hi - box.lo) * 0.3;
    const std::array points{c, Vec3{0, 0, c.z}, Vec3{c.x, c.y, c.z + d.z}, Vec3{c.x, c.y, c.z - d.z},
        Vec3{c.x + d.x, c.y, c.z}, Vec3{c.x - d.x, c.y, c.z},
        Vec3{c.x, c.y + d.y, c.z}, Vec3{c.x, c.y - d.y, c.z}};
    for (const auto p : points) {
        const auto projected = view.screen(transform(p, scene.world[index]));
        if (!projected) continue;
        const ImVec2 pixel{std::round(projected->x), std::round(projected->y)};
        if (!view.inside(pixel) || closest(handles, pixel)) continue;
        const auto local = pixel - view.origin;
        const auto ray = camera::view_ray(view.camera.sample, {local.x, local.y});
        if (ray && scene.pick(*ray, far_m) == index) return array(pixel);
    }
    return nullptr;
}

Json handle_state(const std::vector<Handle>& all, const View& view)
{
    Json result = Json::array();
    for (const auto& h : all) {
        auto point = h.start + (h.end - h.start) * 0.85f;
        if (h.circular) {
            float best = -1;
            for (int j = 0; j < segments; j += 2) {
                if (!view.inside(h.ring[j])) continue;
                float margin = 100;
                for (const auto& other : all)
                    if (other.axis != h.axis) margin = std::min(margin, other.distance(h.ring[j]));
                if (margin > best) {
                    best = margin;
                    point = h.ring[j];
                }
            }
        }
        ImVec2 direction{};
        h.distance(point, &direction);
        result.push_back({{"axis", names[h.axis]}, {"screen", array(point)}, {"direction", array(direction)},
            {"visible", view.inside(point) && closest(all, point) == &h}});
    }
    return result;
}

void paint_handles(ImDrawList& draw, const std::vector<Handle>& all, std::string_view tool, int active)
{
    for (const auto& h : all) {
        const bool highlight = h.axis == active;
        const auto color = highlight ? hot : h.axis == center_axis ? IM_COL32(235, 249, 255, 255) : colors[h.axis];
        if (h.circular) {
            draw.AddPolyline(h.ring.data(), segments + 1, shadow, 4.5f);
            draw.AddPolyline(h.ring.data(), segments + 1, color, highlight ? 3.5f : 2.0f);
        } else if (h.axis == center_axis) {
            draw.AddCircleFilled(h.start, 8, shadow, 24);
            draw.AddCircle(h.start, 6, color, 24, 2.0f);
            draw.AddCircleFilled(h.start, 2, color, 16);
        } else {
            const auto direction = unit2(h.end - h.start);
            const auto point = h.end - direction * 8;
            draw.AddLine(h.start, point, shadow, 5);
            draw.AddLine(h.start, point, color, highlight ? 3.5f : 2.5f);
            if (tool == "scale") {
                const ImVec2 pad{5, 5};
                draw.AddRectFilled(point - pad, point + pad, color, 1.4f);
                draw.AddRect(point - pad, point + pad, shadow, 1.4f);
            } else {
                const auto normal = ImVec2{-direction.y, direction.x} * 5.0f;
                const auto base = point - direction * 5;
                draw.AddTriangleFilled(h.end, base + normal, base - normal, color);
                draw.AddTriangle(h.end, base + normal, base - normal, shadow);
            }
        }
    }
}

struct Drag {
    int axis{};
    std::size_t index{};
    ImVec2 mouse{}, direction{};
    float rate{};
    double meters_per_pixel{};

    ViewportEvent update(const Scene& scene, const View& view, std::string_view tool, ImVec2 cursor, bool snap) const
    {
        const auto& node = scene.nodes[index];
        const auto& original = node.local;
        const auto offset = cursor - mouse;
        const auto quantize = [&](double n, double step) { return snap ? std::round(n / step) * step : n; };
        const double motion = dot2(offset, direction);
        ViewportEvent event;
        event.entity = scene.items[index].id;
        if (tool == "move") {
            Vec3 shift;
            if (axis == center_axis) {
                shift = (view.right * offset.x - view.up * offset.y) * meters_per_pixel;
                if (scene.items[index].ground) {
                    if (std::abs(view.forward.z) > 0.1) shift = shift - view.forward * (shift.z / view.forward.z);
                    shift.z = 0;
                }
                shift = {quantize(shift.x, 0.5), quantize(shift.y, 0.5), quantize(shift.z, 0.5)};
            } else {
                shift = axes[axis] * quantize(motion / rate, 0.5);
            }
            if (node.parent) shift = transform(shift, scene.inverse[*node.parent], 0);
            if (dot(shift, shift) < 1e-18) return {};
            event.field = "translation";
            event.value = array(original.translation + shift);
        } else if (tool == "scale") {
            const double delta = quantize((axis == center_axis ? offset.x - offset.y : motion) / 80, 0.1);
            if (delta == 0) return {};
            const double multiplier = std::max(0.01, 1 + delta);
            auto scale = original.scale;
            if (const auto limits = scene.ground_limits(index)) {
                const double n = std::clamp(scale.x * multiplier, limits->min_scale, limits->max_scale);
                scale = {n,n,n};
            } else {
                if (axis == 0 || axis == center_axis) scale.x *= multiplier;
                if (axis == 1 || axis == center_axis) scale.y *= multiplier;
                if (axis == 2 || axis == center_axis) scale.z *= multiplier;
            }
            event.field = "scale";
            event.value = array(scale);
        } else {
            const double angle = quantize(motion / rate, tau / 24);
            if (angle == 0) return {};
            const auto q = original.rotation;
            const Vec3 v{q.x, q.y, q.z};
            const auto n = axes[axis] * std::sin(angle * 0.5);
            const double c = std::cos(angle * 0.5);
            const auto xyz = v * c + n * q.w + cross(v, n);
            const double w = q.w * c - dot(v, n);
            const double norm = std::sqrt(dot(xyz, xyz) + w * w);
            event.field = "rotation";
            event.value = {xyz.x / norm, xyz.y / norm, xyz.z / norm, w / norm};
        }
        return event;
    }
};

}
struct Viewport::Impl {
    Scene scene;
    View view;
    std::optional<View> authored_view;
    bool home{true}, editable{true}, visible{};
    std::string selected, tool;
    std::optional<Drag> drag;
    std::optional<std::size_t> hovered;

    void frame(std::optional<std::size_t> object)
    {
        if (!object && authored_view) {
            const auto origin = view.origin, size = view.size;
            view = *authored_view;
            view.origin = origin;
            view.size = size;
            view.update(scene.frame);
            return;
        }
        Bounds box;
        std::size_t included = 0;
        for (std::size_t i = 0; i < scene.items.size(); ++i) {
            if (object ? *object != i : !scene.items[i].actor) continue;
            for (const auto p : scene.items[i].bounds.corners(scene.world[i])) box.include(p);
            ++included;
        }
        if (box.empty) {
            for (std::size_t i = 0; i < scene.items.size(); ++i) {
                if (scene.items[i].indices.empty()) continue;
                for (const auto p : scene.items[i].bounds.corners(scene.world[i])) box.include(p);
            }
        }
        if (!box.empty) {
            view.frame_bounds(box, object ? 0.65 : 0.74);
            if (!object && included > 1) view.distance = std::max(8.4, view.distance);
        }
        view.update(scene.frame);
    }

    void navigate(bool over, bool active)
    {
        const auto& io = ImGui::GetIO();
        view.flying = active && !drag && !io.AppFocusLost && ImGui::IsMouseDown(ImGuiMouseButton_Right);
        if (drag || io.AppFocusLost || !ImGui::IsMousePosValid()) return;
        if (view.flying) {
            view.speed = std::clamp(view.speed * std::exp2(io.MouseWheel / 3.0), 0.125, 128.0);
            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
        } else if (over && io.MouseWheel != 0) {
            view.distance = std::clamp(view.distance * std::exp(-0.15 * io.MouseWheel), min_distance, max_distance);
            home = false;
        }
        if (!active) return;
        const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        const bool orbit = io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (!view.flying && !middle && !orbit) return;
        const auto button = view.flying ? ImGuiMouseButton_Right : middle ? ImGuiMouseButton_Middle : ImGuiMouseButton_Left;
        const auto delta = ImGui::IsMouseClicked(button) ? ImVec2{} : io.MouseDelta;
        home = false;
        if (middle && !view.flying) {
            view.target = view.target + (view.up * delta.y - view.right * delta.x) * view.meters_per_pixel(view.distance);
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            return;
        }
        view.yaw = std::remainder(view.yaw + delta.x * (view.positive_x_right ? -0.32 : 0.32), 360);
        view.pitch = std::clamp(view.pitch + delta.y * 0.32, -90.0, 90.0);
        if (!view.flying) return;

        // Move the orbit pivot so free look rotates around the eye.
        const auto yaw = kernel::radians_from_degrees(view.yaw);
        const auto forward = camera::forward_from_angles(yaw, kernel::radians_from_degrees(view.pitch));
        const Vec3 right = Vec3{-std::sin(yaw), std::cos(yaw), 0} * (view.positive_x_right ? -1.0 : 1.0);
        view.target = view.target + (forward - view.forward) * view.distance;
        const auto axis = [](ImGuiKey positive, ImGuiKey negative) {
            return double(ImGui::IsKeyDown(positive)) - double(ImGui::IsKeyDown(negative));
        };
        const auto direction = forward * axis(ImGuiKey_W, ImGuiKey_S) +
            right * axis(ImGuiKey_D, ImGuiKey_A) + Vec3{0, 0, axis(ImGuiKey_E, ImGuiKey_Q)};
        const double step = view.speed * (io.KeyShift ? 4.0 : 1.0) * std::min(io.DeltaTime, 0.1f);
        view.target = view.target + direction * (step / std::max(1.0, std::sqrt(dot(direction, direction))));
    }

    void begin_drag(const Handle& handle, ImVec2 mouse)
    {
        const auto i = scene.index(selected);
        const auto pivot = transform({}, scene.world[i]);
        const auto depth = dot(pivot - view.camera.description.position_m, view.forward);
        ImVec2 direction;
        handle.distance(mouse, &direction);
        const auto rate = handle.circular ? std::clamp(view.size.y * 0.145f, 46.0f, 82.0f) * 0.82f
                                          : length(handle.pixels_per_meter);
        drag = Drag{handle.axis, i, mouse, direction, rate, view.meters_per_pixel(depth)};
    }
};

Viewport::Viewport() : impl_(std::make_unique<Impl>()) { impl_->view.update(impl_->scene.frame); }
Viewport::~Viewport() = default;
Viewport::Viewport(Viewport&&) noexcept = default;
Viewport& Viewport::operator=(Viewport&&) noexcept = default;

void Viewport::load(const std::filesystem::path& project, const Json& inspected)
{
    Scene scene;
    scene.load(project, inspected, impl_->scene);
    const bool opened = project != impl_->scene.project;
    impl_->scene = std::move(scene);
    impl_->drag.reset();
    impl_->hovered.reset();
    if (opened) {
        impl_->selected.clear();
        impl_->authored_view.reset();
        const auto& settings = inspected.at("settings");
        if (settings.contains("project_sections") && settings.at("project_sections").contains("studio.game") &&
            inspected.at("scene").contains("camera")) {
            const auto& game = settings.at("project_sections").at("studio.game").at("data");
            const auto& camera = inspected.at("scene").at("camera");
            const auto eye = vector3(camera.at("eye")), aim = vector3(camera.at("direction"));
            const auto distance = std::hypot(aim.x, aim.y, aim.z);
            if (distance >= min_distance && distance <= max_distance) {
                auto& first = impl_->authored_view.emplace();
                first.positive_x_right = game.value("positive_x_right", false);
                first.fov = kernel::radians_from_degrees(camera.value("fov_degrees", 48.0));
                first.target = eye + aim;
                first.distance = distance;
                first.yaw = std::atan2(aim.y, aim.x) * 180 / std::numbers::pi;
                first.pitch = std::atan2(-aim.z, std::hypot(aim.x, aim.y)) * 180 / std::numbers::pi;
            }
        }
        reset();
    } else impl_->view.update(impl_->scene.frame);
}

const render::SceneStyleShaders& Viewport::shaders() const { return impl_->scene.shaders; }
const contracts::RenderSnapshot& Viewport::snapshot() const { return impl_->scene.frame; }

void Viewport::preview(std::string_view id, std::string_view field, const Json& value)
{
    impl_->scene.apply({{}, std::string(id), std::string(field), value});
    impl_->drag.reset();
}

void Viewport::cancel_preview()
{
    impl_->drag.reset();
    if (!impl_->scene.preview.field.empty()) impl_->scene.apply({});
}

void Viewport::set_camera(const Json& camera)
{
    auto next = impl_->view;
    next.set(camera);
    next.update(impl_->scene.frame);
    if (impl_->drag) cancel_preview();
    impl_->view = next;
    impl_->home = false;
}

void Viewport::focus(std::string_view id)
{
    const auto i = impl_->scene.index(id);
    if (impl_->drag) cancel_preview();
    impl_->home = false;
    impl_->frame(i);
}

void Viewport::reset()
{
    if (impl_->drag) cancel_preview();
    auto& view = impl_->view;
    view = View{view.origin, view.size};
    view.update(impl_->scene.frame);
    impl_->home = true;
    impl_->frame({});
}

void Viewport::sync(std::string_view selected, std::string_view tool, bool editable, bool visible)
{
    auto& ui = *impl_;
    if (ui.drag && (selected != ui.selected || tool != ui.tool || !editable || !visible)) cancel_preview();
    if (!visible) { ui.hovered.reset(); ui.view.flying = false; }
    ui.selected = selected;
    ui.tool = tool;
    ui.editable = editable;
    ui.visible = visible;
}

Json Viewport::state(bool inspect_picks) const
{
    const auto& [scene, view, authored_view, home, editable, visible, selected, tool, drag, hovered] = *impl_;
    const auto controls = editable && visible ? handles(scene, view, selected, tool) : std::vector<Handle>{};
    Json items = Json::array();
    for (std::size_t i = 0; i < scene.items.size(); ++i) {
        const auto& item = scene.items[i];
        const auto pixel = visible ? view.screen(transform(item.bounds.center(), scene.world[i])) : std::nullopt;
        items.push_back({{"id", item.id}, {"position", array(transform({}, scene.world[i]))},
            {"center", pixel ? array(*pixel) : Json(nullptr)}, {"visible", pixel && view.inside(*pixel)},
            {"renderable", !item.indices.empty()}});
        if (inspect_picks) items.back()["pick_screen"] = visible ? pick_screen(view, scene, i, controls) : Json(nullptr);
    }
    Json preview;
    if (!scene.preview.field.empty()) preview = {{"entity", scene.preview.entity},
        {"field", scene.preview.field}, {"value", scene.preview.value}};
    return {{"camera", view.state()}, {"flying", view.flying}, {"fly_speed_mps", view.speed}, {"bounds", {view.origin.x, view.origin.y, view.size.x, view.size.y}},
        {"grid", grid}, {"snap", snap}, {"tool", tool}, {"selected", selected}, {"editable", editable},
        {"items", std::move(items)}, {"hovered", hovered ? Json(scene.items[*hovered].id) : Json(nullptr)},
        {"visible", visible}, {"handles", handle_state(controls, view)},
        {"drag_axis", drag ? Json(names[drag->axis]) : Json(nullptr)}, {"preview", std::move(preview)}};
}

std::optional<GroundLimits> Viewport::ground_limits(std::string_view id) const
{
    const auto i = impl_->scene.find(id);
    return i ? impl_->scene.ground_limits(*i) : std::nullopt;
}

std::optional<Json> Viewport::ground_position(ImVec2 cursor) const
{
    const auto& view = impl_->view;
    if (!view.inside(cursor)) return std::nullopt;
    const auto pixel = cursor - view.origin;
    const auto ray = camera::view_ray(view.camera.sample, {pixel.x, pixel.y});
    if (!ray || std::abs(ray->unit_direction.z) < 1e-6) return std::nullopt;
    const auto t = -ray->origin_m.z / ray->unit_direction.z;
    if (t < near_m || t > far_m) return std::nullopt;
    const auto p = ray->origin_m + ray->unit_direction * t;
    const auto grid_value = [this](double x) { return snap ? std::round(x * 2.0) / 2.0 : x; };
    return Json::array({grid_value(p.x), grid_value(p.y), 0.0});
}

ViewportEvent Viewport::draw(ImTextureID texture, ImVec2 size, std::string_view selected,
                             std::string_view tool, bool editable)
{
    auto& ui = *impl_;
    auto& scene = ui.scene;
    auto& view = ui.view;
    const auto& io = ImGui::GetIO();
    const auto mouse = io.MousePos;
    ViewportEvent event;
    sync(selected, tool, editable, true);
    if (ui.drag && (io.AppFocusLost ||
        !ImGui::IsMousePosValid() || ImGui::IsKeyPressed(ImGuiKey_Escape))) cancel_preview();

    size = {std::max(1.f, std::floor(size.x)), std::max(1.f, std::floor(size.y))};
    ImGui::InvisibleButton("##scene_image", size, ImGuiButtonFlags_MouseButtonLeft |
        ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
    const bool over = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const bool resized = size.x != view.size.x || size.y != view.size.y;
    view.origin = ImGui::GetItemRectMin();
    view.size = size;
    if (ui.home && resized) ui.frame({});
    ui.navigate(over, active);
    view.update(scene.frame);

    auto controls = editable ? handles(scene, view, selected, tool) : std::vector<Handle>{};
    const auto* handle = over ? closest(controls, mouse) : nullptr;
    int highlight = handle ? handle->axis : -1;
    ui.hovered.reset();
    if (over && !ui.drag && !handle && view.inside(mouse)) {
        const auto pixel = mouse - view.origin;
        if (const auto ray = camera::view_ray(view.camera.sample, {pixel.x, pixel.y}))
            ui.hovered = scene.pick(*ray, far_m);
    }
    if (over && !io.KeyAlt && !view.flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ui.drag) {
        if (handle) {
            ui.begin_drag(*handle, mouse);
        } else {
            event.selection = ui.hovered ? scene.items[*ui.hovered].id : std::string{};
            ui.selected = *event.selection;
            if (ui.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) focus(ui.selected);
            if (editable) controls = handles(scene, view, ui.selected, tool);
        }
    }
    if (ui.drag) {
        highlight = ui.drag->axis;
        const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        if (!active && !released) {
            cancel_preview();
        } else {
            if (length(mouse - ui.drag->mouse) >= 1.5f || !scene.preview.field.empty()) {
                const auto next = ui.drag->update(scene, view, tool, mouse, snap || io.KeyShift);
                scene.apply(next);
                controls = handles(scene, view, selected, tool);
            }
            if (released) {
                event = scene.preview;
                ui.drag.reset();
            }
        }
    }
    if (view.flying) event.flight_speed = view.speed * (io.KeyShift ? 4.0 : 1.0);
    if (!view.flying && highlight >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    auto& draw = *ImGui::GetWindowDrawList();
    const auto end = view.origin + view.size;
    draw.PushClipRect(view.origin, end, true);
    draw.AddImage(texture, view.origin, end);
    if (grid) floor_grid(draw, view, scene);
    if (ui.hovered && scene.items[*ui.hovered].id != ui.selected)
        bounds_lines(draw, view, scene, *ui.hovered, false);
    if (const auto i = scene.find(ui.selected)) bounds_lines(draw, view, scene, *i, true);
    paint_handles(draw, controls, tool, highlight);
    triad(draw, view);
    draw.PopClipRect();
    return event;
}

}
