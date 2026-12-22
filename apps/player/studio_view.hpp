#pragma once

#include "apps/player/arena_round.hpp"
#include "apps/player/studio_link.hpp"
#include "engine/camera/view.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "engine/world/world.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace maha::runtime {

// Runs on the Player thread that owns the child window and its swap chain.
class StudioView {
public:
    StudioView(HANDLE channel, std::uint64_t revision, const world::AuthoringWorld& source)
        : link_(channel)
    {
        if (link_->version != studio::detail::Channel::protocol || link_->revision != revision ||
            !valid_parent() || link_->editor_pid == GetCurrentProcessId()) {
            throw modules::ValidationError("E_PLAY_MODE", "", "Invalid Studio channel or revision");
        }
        frame_.pid = GetCurrentProcessId();
        const auto hash = modules::sha256(source.to_json().dump());
        std::copy_n(hash.begin(), hash_.size() - 1, hash_.begin());
        saved_ = link_->restore;
        if (saved_.version && (saved_.version != studio::detail::Checkpoint::schema || saved_.scene_hash != hash_ ||
            !saved_.tick || saved_.tick > (std::uint64_t{1} << 53) - 36'001 || !saved_.script.tick ||
            saved_.player == saved_.enemy || saved_.dash_ticks > saved_.script.tick || saved_.dash_remaining > 12 ||
            !std::isfinite(saved_.yaw) || !std::isfinite(saved_.pitch) || !std::isfinite(saved_.zoom) ||
            std::abs(saved_.pitch) > std::numbers::pi / 2 || saved_.zoom <= 0 || saved_.zoom > 100 ||
            saved_.dash_velocity.z != 0 || !std::isfinite(saved_.dash_velocity.x) ||
            !std::isfinite(saved_.dash_velocity.y) || std::hypot(saved_.dash_velocity.x, saved_.dash_velocity.y) > 20.001)) {
            throw modules::ValidationError("E_PLAY_STATE", "", "Scene or checkpoint changed. Restart the Game");
        }
    }

    void bind(const kernel::Uuid& player, const kernel::Uuid& enemy, std::string_view camera)
    {
        copy(frame_.player_id, player.str());
        copy(frame_.enemy_id, enemy.str());
        copy(frame_.camera, camera);
    }

    const studio::detail::Checkpoint* saved() const { return saved_.version ? &saved_ : nullptr; }

    world::AuthoringWorld resume_scene(const world::AuthoringWorld& source, const world::AssetResolver& resolve) const
    {
        // Rebuild World and Jolt proxies together from a private copy. Subsequent round restarts use authored spawns.
        auto scene = source.to_json();
        auto& entities = scene.at("entities");
        auto place = [&](const kernel::Uuid& actor, kernel::Vec3 feet) {
            const auto id = actor.str();
            const auto found = std::ranges::find_if(entities, [&](const auto& entry) { return entry.at("id") == id; });
            if (found == entities.end() || !found->at("parent").is_null() ||
                !found->at("components").contains("character_motor")) {
                throw modules::ValidationError("E_PLAY_STATE", id, "Missing root character");
            }
            found->at("components").at("transform").at("translation") = {feet.x, feet.y, feet.z};
        };
        place(saved_.player, saved_.player_position);
        place(saved_.enemy, saved_.enemy_position);
        auto result = world::AuthoringWorld::from_json(scene, resolve);
        if (!result) throw modules::ValidationError(result.error().code, result.error().path, result.error().message);
        return std::move(*result);
    }

    HWND parent() const { return link_->parent; }
    bool paused() const { return view_.pause; }
    bool visible() const { return frame_.visible; }
    bool resumed() const { return resumed_; }
    bool rendering() const { return visible() || (view_.freeze && frame_.frozen != view_.freeze); }

    bool update(HWND window)
    {
        if (InterlockedCompareExchange(&link_->stop, 0, 0) || !valid_parent() || !IsWindow(window)) return false;
        const auto previous = view_;
        link_->request.read(view_);
        resumed_ = previous.pause && !view_.pause;
        const bool show = !view_.staging && view_.width > 0 && view_.height > 0 && !IsIconic(parent());
        if ((show || view_.staging) && (show != visible() || view_.width != previous.width ||
            view_.height != previous.height || view_.x != previous.x || view_.y != previous.y)) {
            if (!SetWindowPos(window, HWND_TOP, view_.x, view_.y, view_.width, view_.height,
                              SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW | SWP_NOZORDER))) {
                throw modules::ValidationError("E_WIN32", "", "Cannot resize the Game viewport");
            }
        } else if (!show && visible()) {
            ShowWindow(window, SW_HIDE);
        }
        if (!show || !visible() || !paused()) paused_image_ = false;
        frame_.visible = show;
        if (show && view_.focus != focused_ && GetForegroundWindow() == parent()) {
            SetFocus(window);
            focused_ = view_.focus;
        }
        frame_.focused = show && GetFocus() == window && GetForegroundWindow() == parent();
        frame_.paused = paused();
        if (!paused()) stepped_ = view_.steps;
        if (!rendering()) {
            if (view_.capture != frame_.capture.id) {
                frame_.capture = {.id = view_.capture, .tick = frame_.tick};
                copy(frame_.capture.error, "Game viewport hidden");
            }
            link_->response.write(frame_);
        }
        return true;
    }

    bool take_step()
    {
        if (stepped_ == view_.steps) return false;
        ++stepped_;
        return true;
    }

    bool reuse_paused_image(render::Dx12Renderer& renderer, unsigned width, unsigned height)
    {
        if (!paused_image_ || frame_.width != width || frame_.height != height ||
            (view_.freeze && frame_.frozen != view_.freeze)) return false;
        // Still publish focus changes and capture replies while the simulation is stopped.
        capture(renderer);
        link_->response.write(frame_);
        return true;
    }

    static void resize_paused_camera(camera::CameraView& view, unsigned width, unsigned height)
    {
        auto& sample = view.sample;
        if (sample.width == width && sample.height == height) return;
        // A perspective lens has fixed vertical FOV. Reproject horizontally without advancing the camera motor.
        const double scale = (double(sample.width) / sample.height) / (double(width) / height);
        for (auto& row : sample.unjittered_view_projection.rows) row[0] *= scale;
        sample.width = width;
        sample.height = height;
    }

    template<class SaveControls>
    void publish(render::Dx12Renderer& renderer, const contracts::RenderSnapshot& snapshot,
                 const ArenaRound& arena, unsigned width, unsigned height, unsigned active_switches,
                 SaveControls save_controls)
    {
        const auto overlay = arena.debug_overlay();
        const auto actors = arena.current_frame();
        const auto stats = renderer.stats();
        frame_.tick = snapshot.tick;
        frame_.round_tick = overlay.tick;
        frame_.world_epoch = snapshot.world_epoch;
        frame_.player_hp = overlay.player_hp;
        frame_.enemy_hp = overlay.enemy_hp;
        frame_.damage = arena.combat().rules().damage;
        frame_.combat_enabled = arena.combat_enabled();
        frame_.navigation_enabled = arena.navigation_enabled();
        frame_.active_switches = active_switches;
        frame_.cooldown_ticks = overlay.cooldown_ticks;
        copy(frame_.phase, overlay.phase);
        frame_.player_position = {actors.player_position.x, actors.player_position.y, actors.player_position.z};
        frame_.enemy_position = {actors.enemy_position.x, actors.enemy_position.y, actors.enemy_position.z};
        frame_.width = width;
        frame_.height = height;
        frame_.submitted_frames = stats.submitted_frames;
        frame_.resizes = stats.resize_count;
        frame_.software_adapter = stats.software_adapter;
        frame_.debug_layer = stats.debug_layer;
        frame_.validation_errors = renderer.validation_errors().size();
        copy(frame_.adapter, stats.adapter);
        if (paused() && stepped_ == view_.steps && view_.freeze && frame_.frozen != view_.freeze) {
            frame_.frozen = view_.freeze;
            frame_.freeze_error[0] = '\0';
            auto& checkpoint = frame_.checkpoint;
            checkpoint = {};
            try {
                if (view_.staging) {
                    if (const auto idle = renderer.wait_idle(); !idle) {
                        throw modules::ValidationError(idle.error().code, "", idle.error().message);
                    }
                    frame_.validation_errors = renderer.validation_errors().size();
                    if (!stats.scene_frames || !stats.visible_mesh_draws || stats.software_adapter || frame_.validation_errors) {
                        throw modules::ValidationError("E_PLAY_STATE", "", "Candidate did not render a valid hardware frame");
                    }
                }
                checkpoint.scene_hash = hash_;
                checkpoint.tick = frame_.tick;
                save_controls(checkpoint);
                arena.checkpoint(checkpoint);
                checkpoint.version = studio::detail::Checkpoint::schema;
            } catch (const std::exception& error) {
                copy(frame_.freeze_error, error.what());
            }
        }
        paused_image_ = paused() && visible();
        captured_image_ = false;
        capture(renderer);
        link_->response.write(frame_);
    }

private:
    void capture(render::Dx12Renderer& renderer)
    {
        if (view_.capture != frame_.capture.id) {
            if (captured_image_) {
                frame_.capture.id = view_.capture;
                return;
            }
            frame_.capture = {.id = view_.capture, .tick = frame_.tick};
            const auto preview = render::Dx12Preview::capture_bmp(renderer, link_->bmp, link_->max_width, link_->max_height);
            if (preview) {
                frame_.capture.width = preview->width;
                frame_.capture.height = preview->height;
                frame_.capture.bytes = preview->bytes;
                captured_image_ = true;
            } else {
                copy(frame_.capture.error, preview.error().code);
            }
        }
    }

    bool valid_parent() const
    {
        DWORD owner{};
        return parent() && GetWindowThreadProcessId(parent(), &owner) && owner == link_->editor_pid;
    }

    template<std::size_t N>
    static void copy(char (&destination)[N], std::string_view value)
    {
        const auto size = std::min(value.size(), N - 1);
        std::copy_n(value.begin(), size, destination);
        destination[size] = '\0';
    }

    studio::detail::Mapping link_;
    studio::detail::Checkpoint saved_;
    std::array<char, 65> hash_{};
    studio::detail::View view_;
    studio::detail::Frame frame_;
    bool resumed_{}, paused_image_{}, captured_image_{};
    std::uint32_t focused_{}, stepped_{};
};

}
