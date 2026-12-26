#include "model_preview.hpp"
#include "preview_dx12.hpp"
#include "engine/modules/catalog.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <map>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace maha::studio {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using preview::Float2;
using preview::Float3;
using preview::Float4;

constexpr std::array modes{"lit", "wireframe", "normal", "texture", "uv", "skeleton"};
constexpr std::array styles{"toon", "pbr"};
constexpr std::array views{"front", "back", "left", "right", "top", "bottom", "reset"};
constexpr std::array backgrounds{"dark", "light", "blue"};
constexpr std::array colors{Float4{0.092f, 0.112f, 0.14f, 1}, Float4{0.93f, 0.93f, 0.93f, 1},
                            Float4{0.17f, 0.25f, 0.35f, 1}};
constexpr std::array angles{Float2{0, 0}, Float2{180, 0}, Float2{-90, 0}, Float2{90, 0},
                             Float2{0, 90}, Float2{0, -90}, Float2{0, 0}};

unsigned option(const Json& value, const auto& choices)
{
    const auto& s = value.get_ref<const std::string&>();
    const auto found = std::find(choices.begin(), choices.end(), s);
    if (found == choices.end()) throw std::invalid_argument("Unknown preview option");
    return static_cast<unsigned>(found - choices.begin());
}

float number(const Json& value, double low, double high)
{
    if (!value.is_number()) throw std::invalid_argument("Expected a number");
    const auto result = value.get<double>();
    if (!std::isfinite(result) || result < low || result > high)
        throw std::invalid_argument("Preview option out of range");
    return static_cast<float>(result);
}

struct Controls {
    unsigned mode{}, style{1}, background{};
    float yaw{}, pitch{}, zoom{1}, exposure{1}, light{32};
    Float2 pan{};
    bool autorotate{}, fullscreen{};
    bool operator==(const Controls&) const = default;

    void view(unsigned index)
    {
        yaw = angles[index][0];
        pitch = angles[index][1];
        autorotate = false;
        if (index == 6) {
            pan = {};
            zoom = 1;
        }
    }

    const char* current_view() const
    {
        for (unsigned i = 0; i < 6; ++i)
            if (angles[i] == Float2{yaw, pitch}) return views[i];
        return "custom";
    }

    void edit(const Json& changes)
    {
        if (!changes.is_object()) throw std::invalid_argument("Expected preview controls");
        if (changes.contains("view")) view(option(changes.at("view"), views));
        for (const auto& [key, item] : changes.items()) {
            if (key == "view") continue;
            if (key == "mode") mode = option(item, modes);
            else if (key == "style") style = option(item, styles);
            else if (key == "background") background = option(item, backgrounds);
            else if (key == "yaw") yaw = number(item, -360, 360);
            else if (key == "pitch") pitch = number(item, -90, 90);
            else if (key == "zoom") zoom = number(item, 0.2, 8);
            else if (key == "exposure") exposure = number(item, 0, 3);
            else if (key == "light") light = number(item, -360, 360);
            else if (key == "autorotate") autorotate = item.get<bool>();
            else if (key == "fullscreen") fullscreen = item.get<bool>();
            else if (key == "pan") {
                if (!item.is_array() || item.size() != 2) throw std::invalid_argument("Expected two pan coordinates");
                pan = {number(item.at(0), -2, 2), number(item.at(1), -2, 2)};
            } else throw std::invalid_argument("Unknown preview control");
        }
    }

    preview::Camera camera(unsigned width, unsigned height) const
    {
        constexpr float rad = std::numbers::pi_v<float> / 180;
        const auto a = std::cos(yaw * rad), b = std::sin(yaw * rad);
        const auto c = std::cos(pitch * rad), d = std::sin(pitch * rad);
        const auto fit = 0.907f * zoom * std::min(width, height);
        return {{a * c, -b * c, d}, {-b, -a, 0}, {-a * d, b * d, c},
                {fit / width, fit / height}, pan, exposure, light * rad, mode, style == 0, colors[background]};
    }
};

using Key = std::pair<fs::path, unsigned>;
Key key(const fs::path& path, unsigned size) { return {path, std::clamp(size, 32u, 1536u)}; }

struct Thumbnail {
    std::future<std::optional<preview::Image>> pending;
    preview::Stamp stamp;
    preview::Surface surface;
    ImVec2 size{};
    Clock::time_point check{};
    std::uint64_t touched{};
    std::size_t bytes{};
};

struct Images {
    std::map<Key, Thumbnail> entries;
    std::uint64_t frame{};
    std::size_t resident{};

    ImTextureID request(preview::Renderer& renderer, const Key& file)
    {
        if (file.first.empty() || (entries.size() >= 128 && !entries.contains(file))) return 0;
        auto& item = entries[file];
        item.touched = frame;
        return renderer.sample(item.surface);
    }

    void tick(preview::Renderer& renderer, Clock::time_point now, bool reduced)
    {
        const std::size_t budget = reduced ? (12u << 20) : (48u << 20);
        unsigned active{};
        resident = 0;
        std::erase_if(entries, [&](const auto& entry) {
            return !entry.second.pending.valid() && entry.second.touched + 120 < frame;
        });
        for (const auto& [file, item] : entries) resident += item.bytes;
        auto evict = [&] {
            auto oldest = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                const auto& image = it->second;
                if (image.pending.valid() || image.touched == frame) continue;
                if (oldest == entries.end() || image.touched < oldest->second.touched) oldest = it;
            }
            if (oldest == entries.end()) return false;
            resident -= oldest->second.bytes;
            entries.erase(oldest);
            return true;
        };
        while ((resident > budget || entries.size() > 64) && evict()) {}
        for (auto& [file, item] : entries) {
            if (!item.pending.valid()) continue;
            if (item.pending.wait_for(0s) != std::future_status::ready) {
                ++active;
                continue;
            }
            item.check = now + 1s;
            try {
                auto decoded = item.pending.get();
                if (!decoded || item.touched != frame) continue;
                const auto& mip = decoded->pixels.mips.at(0);
                const auto bytes = ((mip.rgba.size() + 65535) / 65536) * 65536;
                while (resident - item.bytes + bytes > budget && evict()) {}
                if (resident - item.bytes + bytes > budget) continue;
                item.surface = renderer.upload(decoded->pixels);
                item.stamp = std::move(decoded->source);
                item.size = {static_cast<float>(mip.width), static_cast<float>(mip.height)};
                resident = resident - item.bytes + bytes;
                item.bytes = bytes;
            } catch (const std::exception&) {
                resident -= item.bytes;
                item = {};
                item.touched = frame;
                item.check = now + 1s;
            }
        }
        for (auto& [file, item] : entries) {
            if (active >= 2) break;
            if (item.touched != frame || item.pending.valid() || now < item.check) continue;
            item.check = now + 1s;
            item.pending = std::async(std::launch::async, [file, stamp = item.stamp]() -> std::optional<preview::Image> {
                if (!stamp.file.empty() && !stamp.changed()) return {};
                return preview::load_image(file.first, file.second);
            });
            ++active;
        }
        ++frame;
    }
};

void toolbar(Controls& c)
{
    constexpr std::array display{"기본", "와이어", "노멀", "텍스처", "UV", "스켈레톤"};
    constexpr std::array sides{"앞", "뒤", "왼쪽", "오른쪽", "위", "아래", "초기화"};
    constexpr std::array background{"어두움", "밝음", "청회색"};
    const auto scale = ImGui::GetFontSize() / 16.0f;
    const auto right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{5, 5} * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{6, 5} * scale);
    auto next = [&](float required) {
        if (ImGui::GetItemRectMax().x + (5 + required) * scale <= right)
            ImGui::SameLine();
    };
    ImGui::SetNextItemWidth(105 * scale);
    if (ImGui::BeginCombo("##mode", display[c.mode])) {
        for (unsigned i = 0; i < display.size(); ++i)
            if (ImGui::Selectable(display[i], i == c.mode)) c.mode = i;
        ImGui::EndCombo();
    }
    next(47);
    if (ImGui::Button("시점")) ImGui::OpenPopup("##camera");
    if (ImGui::BeginPopup("##camera")) {
        for (unsigned i = 0; i < sides.size(); ++i)
            if (ImGui::Selectable(sides[i], views[i] == std::string_view(c.current_view()))) c.view(i);
        ImGui::EndPopup();
    }
    next(72);
    ImGui::SetNextItemWidth(72 * scale);
    ImGui::SetNextWindowSizeConstraints(ImVec2{242, 0} * scale, ImVec2{300, 300} * scale);
    if (ImGui::BeginCombo("##lighting", c.style ? "PBR" : "툰")) {
        ImGui::PushItemWidth(150 * scale);
        if (ImGui::RadioButton("툰", !c.style)) c.style = 0;
        ImGui::SameLine();
        if (ImGui::RadioButton("PBR", c.style != 0)) c.style = 1;
        ImGui::SliderFloat("밝기", &c.exposure, 0, 3, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("광원 방향", &c.light, -180, 180, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::BeginCombo("배경", background[c.background])) {
            for (unsigned i = 0; i < background.size(); ++i)
                if (ImGui::Selectable(background[i], i == c.background)) c.background = i;
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("셰이딩 · 조명 · 배경");
    next(66);
    ImGui::Checkbox("회전", &c.autorotate);
    next(47);
    if (ImGui::Button(c.fullscreen ? "축소" : "전체")) c.fullscreen = !c.fullscreen;
    ImGui::PopStyleVar(2);
}

void manipulate(Controls& c, ImVec2 size)
{
    auto& io = ImGui::GetIO();
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) c.view(6);
        if (ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY))
            c.zoom = std::clamp(c.zoom * std::pow(1.12f, io.MouseWheel), 0.2f, 8.0f);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("드래그 회전 · 우클릭 이동 · 휠 확대 · 더블 클릭 초기화");
    }
    if (!ImGui::IsItemActive()) return;
    const auto delta = io.MouseDelta;
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        c.pan[0] = std::clamp(c.pan[0] + 2 * delta.x / size.x, -2.0f, 2.0f);
        c.pan[1] = std::clamp(c.pan[1] - 2 * delta.y / size.y, -2.0f, 2.0f);
    } else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        c.autorotate = false;
        c.yaw = std::remainder(c.yaw + delta.x * 0.45f, 360.0f);
        c.pitch = std::clamp(c.pitch + delta.y * 0.45f, -90.0f, 90.0f);
    }
}

void skeleton(const preview::Camera& camera, const preview::Info& info, ImVec2 start, ImVec2 size)
{
    auto* draw = ImGui::GetWindowDrawList();
    const auto point = [&](const Float3& p) {
        auto dot = [&](const Float3& axis) {
            float value{};
            for (auto i = 0; i < 3; ++i) value += (p[i] - info.center[i]) * axis[i];
            return std::clamp(value / info.radius, -64.0f, 64.0f);
        };
        return start + size * ImVec2{0.5f + 0.5f * (dot(camera.right) * camera.scale[0] + camera.pan[0]),
                                     0.5f - 0.5f * (dot(camera.up) * camera.scale[1] + camera.pan[1])};
    };
    for (const auto& [a, b] : info.bones) {
        draw->AddLine(point(a), point(b), IM_COL32(35, 65, 67, 255), 5.0f);
        draw->AddLine(point(a), point(b), IM_COL32(57, 241, 207, 255), 2.0f);
    }
    for (const auto& [a, b] : info.bones)
        draw->AddCircleFilled(point(b), 3.0f, IM_COL32(255, 216, 113, 255));
    if (info.bones.empty())
        draw->AddText(start + ImVec2{8, 8}, camera.clear[0] > 0.5f ? IM_COL32_BLACK : IM_COL32_WHITE,
                      "스켈레톤이 없는 모델입니다.");
}
}

struct ModelPreview::Data {
    std::unique_ptr<preview::Renderer> renderer;
    Images images;
    Controls controls, rendered;
    preview::Surface output;
    preview::Info info;
    fs::path requested, current, pending_path;
    std::future<std::optional<preview::Model>> pending;
    std::string error;
    ImVec2 area{};
    Clock::time_point next_check{}, last_draw{}, next_budget_check{}, ui_time{};
    std::uint64_t rendered_frames{};
    unsigned width{}, height{}, texture_limit{}, pending_limit{};
    bool visible{}, generating{}, reduced{}, memory_pressure{};

    bool can_redraw() const
    {
        return !output.id || ui_time - last_draw >= (reduced ? 50000us : 16667us);
    }

    void release()
    {
        renderer->clear();
        info = {};
        output = {};
        width = height = texture_limit = 0;
        current.clear();
        error.clear();
        last_draw = {};
        next_check = {};
    }

    void update(Clock::time_point now)
    {
        const unsigned limit = reduced ? 512 : 1024;
        if (!visible || current != requested || (texture_limit && texture_limit != limit)) release();
        if (pending.valid() && pending.wait_for(0s) == std::future_status::ready) {
            if (visible && pending_path == requested && pending_limit == limit) {
                if (!renderer->prepare()) return;
                if (auto model = pending.get()) {
                    renderer->load(*model);
                    info = std::move(model->info);
                    texture_limit = limit;
                    output = {};
                }
                next_check = now + 1s;
                error.clear();
            } else pending = {};
        }
        if (!visible || requested.empty()) return;
        current = requested;
        if (!pending.valid() && now >= next_check) {
            renderer->prepare();
            pending_path = requested;
            pending_limit = limit;
            pending = std::async(std::launch::async, [file = requested, limit, sources = info.sources]()
                -> std::optional<preview::Model> {
                if (!sources.empty() && !std::ranges::any_of(sources, &preview::Stamp::changed)) return {};
                return preview::load_model(file, limit);
            });
        }
        if (!info.parts || !can_redraw()) return;

        const float cap = reduced ? 480.0f : 1440.0f;
        const float longest = std::max(area.x, area.y);
        const float scale = !reduced && longest <= 720 ? 2.0f : std::min(1.0f, cap / longest);
        const auto w = std::max(1u, static_cast<unsigned>(std::round(area.x * scale)));
        const auto h = std::max(1u, static_cast<unsigned>(std::round(area.y * scale)));
        if (output.id && width == w && height == h && rendered == controls) return;
        rendered = controls;
        output = renderer->render(rendered.camera(w, h), info, w, h);
        width = w;
        height = h;
        last_draw = ui_time;
        ++rendered_frames;
    }

    void draw_view()
    {
        toolbar(controls);
        const auto available = ImGui::GetContentRegionAvail();
        area = {std::max(1.0f, available.x), std::max(1.0f, available.y - ImGui::GetTextLineHeightWithSpacing())};
        const auto start = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##orbit", area, ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        visible = ImGui::IsItemVisible();
        if (!visible) return;
        ui_time = Clock::now();
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(start, start + area, true);
        const bool loaded = output.id && current == requested;
        if (loaded) {
            manipulate(controls, area);
            if (controls.autorotate && controls.mode != 4 && can_redraw()) {
                const auto elapsed = std::chrono::duration<float>(ui_time - last_draw).count();
                controls.yaw = std::remainder(controls.yaw + std::min(elapsed, 0.1f) * 24, 360.0f);
            }
            draw->AddImage(renderer->sample(output), start, start + area);
            const auto& pose = can_redraw() ? controls : rendered;
            if (pose.mode == 5) skeleton(pose.camera(width, height), info, start, area);
            if (pose.mode == 4 && !info.has_uv)
                draw->AddText(start + ImVec2{8, 8}, pose.background == 1 ? IM_COL32_BLACK : IM_COL32_WHITE,
                              "UV 좌표가 없는 모델입니다.");
        } else {
            draw->AddRectFilled(start, start + area, IM_COL32(23, 28, 35, 255), 5);
            const auto message = requested.empty() ? "모델을 선택하세요."
                : !renderer ? "미리보기 장치 준비 중"
                : current == requested && !error.empty() ? error.c_str() : "모델 불러오는 중…";
            const float wrap = std::max(1.0f, area.x - 22);
            const auto block = ImGui::CalcTextSize(message, nullptr, false, wrap);
            const auto pos = start + ImVec2{std::max(10.0f, (area.x - block.x) / 2), std::max(10.0f, (area.y - block.y) / 2)};
            draw->AddText(nullptr, 0, pos, IM_COL32(191, 201, 218, 255), message, nullptr, wrap);
        }
        draw->PopClipRect();
        if (!loaded) ImGui::TextDisabled("GLB · glTF");
        else if (reduced) ImGui::TextDisabled("경량 미리보기 · 최대 480 px · 20 FPS");
        else if (rendered.mode == 5) ImGui::TextDisabled("관절 %u개 · 기본 자세", static_cast<unsigned>(info.bones.size()));
        else if (controls.fullscreen) ImGui::TextDisabled("드래그 회전 · 우클릭 이동 · 휠 확대 · 더블 클릭 초기화 · Esc 축소");
        else ImGui::TextDisabled("드래그 회전 · 우클릭 이동 · 휠 확대");
    }
};

ModelPreview::ModelPreview() : data_(std::make_unique<Data>()) {}
ModelPreview::~ModelPreview() = default;

void ModelPreview::initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, unsigned first, unsigned frame_count)
{
    data_->renderer = std::make_unique<preview::Renderer>(device, heap, first, descriptor_count, frame_count);
}

void ModelPreview::record(ID3D12GraphicsCommandList* list, unsigned frame)
{
    auto& d = *data_;
    d.renderer->begin(list, frame);
    const auto now = Clock::now();
    if ((d.visible || !d.images.entries.empty()) && now >= d.next_budget_check) {
        d.memory_pressure = d.renderer->low_memory(d.memory_pressure);
        d.next_budget_check = now + 1s;
    }
    d.reduced = (d.visible && d.generating) || d.memory_pressure;
    try {
        d.images.tick(*d.renderer, now, d.reduced);
        d.update(now);
    } catch (const std::exception& e) {
        d.release();
        if (d.pending.valid() && d.pending.wait_for(0s) == std::future_status::ready) d.pending = {};
        d.current = d.requested;
        if (const auto* invalid = dynamic_cast<const modules::ValidationError*>(&e))
            d.error = "GLB 또는 glTF 모델과 참조 파일을 확인하세요. (" + invalid->code + ")";
        else if (dynamic_cast<const fs::filesystem_error*>(&e)) d.error = "모델 파일을 읽을 수 없습니다.";
        else d.error = e.what();
        if (d.error.size() > 512) d.error = "미리보기 실패 · 모델 형식과 크기를 확인하세요.";
        d.next_check = now + 5s;
    }
    d.visible = false;
}

void ModelPreview::draw(const fs::path& model, bool generating)
{
    auto& d = *data_;
    d.requested = model;
    d.generating = generating;
    constexpr auto popup = "##asset_preview";
    if (d.controls.fullscreen && !ImGui::IsPopupOpen(popup))
        ImGui::OpenPopup(popup, ImGuiPopupFlags_NoOpenOverExistingPopup);
    if (ImGui::IsPopupOpen(popup)) {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        if (ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
            d.draw_view();
            if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape)) d.controls.fullscreen = false;
            if (!d.controls.fullscreen) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    } else {
        ImGui::PushID(this);
        d.draw_view();
        ImGui::PopID();
    }
}

bool ModelPreview::fullscreen() const { return data_->controls.fullscreen; }

ImTextureID ModelPreview::image(const fs::path& file, unsigned max_size)
{
    return data_->renderer ? data_->images.request(*data_->renderer, key(file, max_size)) : 0;
}

ImVec2 ModelPreview::image_size(const fs::path& file, unsigned max_size) const
{
    const auto& items = data_->images.entries;
    const auto it = items.find(key(file, max_size));
    return it == items.end() ? ImVec2{} : it->second.size;
}

Json ModelPreview::state() const
{
    const auto& d = *data_;
    const auto& c = d.controls;
    return {{"mode", modes[c.mode]}, {"style", styles[c.style]}, {"background", backgrounds[c.background]},
            {"view", c.current_view()}, {"yaw", c.yaw}, {"pitch", c.pitch}, {"pan", c.pan},
            {"zoom", c.zoom}, {"light", c.light}, {"exposure", c.exposure}, {"autorotate", c.autorotate},
            {"fullscreen", c.fullscreen}, {"loaded", bool(d.output.id)},
            {"loading", d.pending.valid() && !d.output.id && !d.current.empty()},
            {"error", d.error}, {"rendered_frames", d.rendered_frames}, {"width", d.width}, {"height", d.height},
            {"triangles", d.info.triangles}, {"parts", d.info.parts}, {"textures", d.info.textures},
            {"texture_size", d.info.texture_size}, {"joints", d.info.bones.size()}, {"reduced", d.reduced},
            {"display_texture_size", d.info.display_texture_size}, {"texture_bytes", d.info.texture_bytes},
            {"has_uv", d.info.has_uv},
            {"cached_image_bytes", d.images.resident}, {"texture_limit", d.texture_limit}};
}

void ModelPreview::apply(const Json& request)
{
    auto controls = data_->controls;
    controls.edit(request);
    data_->controls = controls;
}
}
