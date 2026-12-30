#include "engine/vfx/session.hpp"
#include "engine/vfx/resources.hpp"
#include "engine/kernel/fixed_clock.hpp"

#include <algorithm>
#include <cmath>

namespace maha::vfx {
namespace {

constexpr double tick_rate = kernel::FixedClock::ticks_per_second;
// Each AetherFX CPU instance owns a copy of its compiled RGBA32F textures.
constexpr std::size_t max_live_pixels = 16 * 1024 * 1024;

[[noreturn]] void fail(std::string_view id, std::string message)
{
    throw modules::ValidationError("E_VFX_RUNTIME", std::string(id), std::move(message));
}

struct Binding {
    std::string id, trigger;
    const Resources* resources{};
    Transform transform;
    bool loop{};
    std::uint64_t started{};
};

struct Instance {
    Runtime runtime;
    const Binding* binding;
    Transform transform;
    double time{};
};

}

void check_status(int result, std::string_view id)
{
    if (result < 0) fail(id, aetherfx_last_error());
}

Resources::Resources(const std::string& hash, const std::string& bytes)
{
    std::unique_ptr<aetherfx_effect, decltype(&aetherfx_effect_free)> effect(
        aetherfx_effect_load_json(bytes.data(), bytes.size()), aetherfx_effect_free);
    if (!effect) fail(hash, aetherfx_last_error());
    duration = aetherfx_effect_duration(effect.get());
    plan.reset(aetherfx_compile(effect.get(), 1.0 / tick_rate));
    if (!plan) fail(hash, aetherfx_last_error());
    if (aetherfx_compiled_ok(plan.get()) != 1) {
        std::unique_ptr<char, decltype(&aetherfx_free_string)> diagnostic(
            aetherfx_compiled_diagnostics_json(plan.get()), aetherfx_free_string);
        fail(hash, diagnostic ? diagnostic.get() : "AetherFX compilation failed");
    }
    speed = aetherfx_compiled_time_scale(plan.get());
    if (!(duration > 0 && duration <= 120 && speed >= .1 && speed <= 8)) fail(hash, "Invalid AetherFX clock");
    const int count = aetherfx_compiled_texture_count(plan.get());
    check_status(count, hash);
    for (int i = 0; i < count; ++i) {
        struct aetherfx_texture_info info{};
        check_status(aetherfx_texture_info(plan.get(), i, &info), hash);
        if (info.width <= 0 || info.height <= 0 || info.width > 8192 || info.height > 2048 || info.frames <= 0)
            fail(hash, "Invalid baked AetherFX texture");
        auto image = std::make_shared<contracts::RenderTextureMip>();
        image->width = info.width;
        image->height = info.height;
        pixels += image->width * image->height;
        if (pixels > 4194304) fail(hash, "AetherFX texture limit exceeded");
        image->rgba.resize(image->width * image->height * 4);
        check_status(aetherfx_texture_pixels_rgba8(plan.get(), i, image->rgba.data(), image->rgba.size(), 0), hash);
        textures.push_back({std::move(image), info.frames});
    }
    const int material_count = aetherfx_compiled_material_count(plan.get());
    check_status(material_count, hash);
    materials.resize(material_count);
    for (int i = 0; i < material_count; ++i)
        check_status(aetherfx_material_info(plan.get(), i, &materials[i]), hash);
}

struct Session::State {
    std::map<std::string, Resources> resources;
    std::vector<Binding> bindings;
    std::vector<Instance> instances;
    std::uint64_t dropped{}, truncated_frames{};
    std::size_t peak{}, vertices{}, batches{};
};

Session::Session(const assets::VfxCatalog& catalog) : state_(std::make_unique<State>())
{
    if (aetherfx_abi_version() != AETHERFX_ABI_VERSION) fail("libaetherfx.dll", "Incompatible AetherFX ABI");
    auto& state = *state_;
    for (const auto& [hash, bytes] : catalog.documents)
        state.resources.try_emplace(hash, hash, bytes);
    for (const auto& entry : catalog.effects) {
        if (!entry.at("enabled").get<bool>()) continue;
        const auto& offset = entry.at("offset");
        const auto& plan = state.resources.at(entry.at("sha256").get_ref<const std::string&>());
        state.bindings.push_back({entry.at("id").get<std::string>(), entry.at("trigger").get<std::string>(),
            &plan, {{offset.at(0), offset.at(1), offset.at(2)}, 0., entry.at("scale").get<float>()},
            entry.at("loop").get<bool>()});
    }
    reset();
}

Session::~Session() = default;

void Session::reset()
{
    state_->instances.clear();
    trigger("startup", {});
}

bool Session::handles(std::string_view event) const
{
    for (const auto& binding : state_->bindings) if (binding.trigger == event) return true;
    return false;
}

void Session::trigger(std::string_view event, kernel::Vec3 origin, double yaw)
{
    auto& state = *state_;
    std::size_t live_pixels{};
    for (const auto& instance : state.instances) live_pixels += instance.binding->resources->pixels;
    for (auto& binding : state.bindings) {
        if (binding.trigger != event) continue;
        auto transform = binding.transform;
        transform.origin.x += origin.x;
        transform.origin.y += origin.y;
        transform.origin.z += origin.z;
        transform.yaw = yaw;
        if (event == "player_slash") {
            // Match the built-in single sweep even when the script sends rapid pulses.
            const auto current = std::ranges::find(state.instances, &binding, &Instance::binding);
            if (current != state.instances.end()) {
                check_status(aetherfx_runtime_reset(current->runtime.get()), binding.id);
                current->transform = transform;
                current->time = 0.;
                ++binding.started;
                continue;
            }
        }
        if (state.instances.size() >= 64 || live_pixels + binding.resources->pixels > max_live_pixels) {
            ++state.dropped;
            continue;
        }
        Runtime runtime(aetherfx_runtime_create(binding.resources->plan.get()), aetherfx_runtime_free);
        if (!runtime) fail(binding.id, aetherfx_last_error());
        state.instances.push_back({std::move(runtime), &binding, transform});
        live_pixels += binding.resources->pixels;
        ++binding.started;
    }
    state.peak = std::max(state.peak, state.instances.size());
}

void Session::advance()
{
    std::erase_if(state_->instances, [](Instance& playing) {
        const auto& binding = *playing.binding;
        const auto& data = *binding.resources;
        const double next = playing.time + data.speed / tick_rate;
        if (next > data.duration + 1e-9 && playing.time > 0.) {
            if (!binding.loop) return true;
            check_status(aetherfx_runtime_reset(playing.runtime.get()), binding.id);
            // Carry the fractional tick so a looping animation stays in phase with the game.
            playing.time = std::fmod(next, data.duration);
            if (playing.time < 1e-9) playing.time = data.duration;
        } else {
            playing.time = next;
        }
        check_status(aetherfx_runtime_simulate_to(playing.runtime.get(), playing.time), binding.id);
        return false;
    });
}

void Session::append(contracts::RenderSnapshot& snapshot)
{
    auto& state = *state_;
    Frame frame{snapshot};
    for (const auto& playing : state.instances) {
        draw(frame, *playing.binding->resources, playing.runtime.get(), playing.transform);
        if (frame.truncated) {
            ++state.truncated_frames;
            break;
        }
    }
    state.batches = snapshot.vfx.size();
    state.vertices = frame.vertices;
}

modules::Json Session::evidence() const
{
    const auto& state = *state_;
    modules::Json started = modules::Json::object();
    for (const auto& binding : state.bindings) started[binding.id] = binding.started;
    return {{"backend", "AetherFX"}, {"abi", aetherfx_abi_version()}, {"compiled", state.resources.size()},
        {"started", std::move(started)}, {"active", state.instances.size()}, {"peak", state.peak},
        {"batches", state.batches}, {"vertices", state.vertices}, {"dropped", state.dropped},
        {"truncated_frames", state.truncated_frames}};
}

}
