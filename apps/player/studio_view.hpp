#pragma once

#include "apps/player/arena_round.hpp"
#include "apps/player/studio_link.hpp"
#include "engine/camera/view.hpp"
#include "engine/render/dx12_renderer.hpp"

#include <algorithm>
#include <string_view>

namespace maha::runtime {

// Runs on the Player thread that owns the child window and its swap chain.
class StudioView {
public:
    StudioView(HANDLE channel, std::uint64_t revision, const kernel::Uuid& player, const kernel::Uuid& enemy)
        : link_(channel)
    {
        if (link_->version != studio::detail::Channel::protocol || link_->revision != revision ||
            !valid_parent() || link_->editor_pid == GetCurrentProcessId()) {
            throw modules::ValidationError("E_PLAY_MODE", "", "Invalid Studio channel or revision");
        }
        frame_.pid = GetCurrentProcessId();
        copy(frame_.player_id, player.str());
        copy(frame_.enemy_id, enemy.str());
    }

    HWND parent() const { return link_->parent; }
    bool paused() const { return view_.pause; }
    bool visible() const { return frame_.visible; }

    bool update(HWND window)
    {
        if (InterlockedCompareExchange(&link_->stop, 0, 0) || !valid_parent() || !IsWindow(window)) return false;
        const auto previous = view_;
        link_->request.read(view_);
        const bool show = view_.width > 0 && view_.height > 0 && !IsIconic(parent());
        if (show && (!visible() || view_.width != previous.width || view_.height != previous.height ||
                     view_.x != previous.x || view_.y != previous.y)) {
            if (!SetWindowPos(window, HWND_TOP, view_.x, view_.y, view_.width, view_.height,
                              SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
                throw modules::ValidationError("E_WIN32", "", "Cannot resize the Game viewport");
            }
        } else if (!show && visible()) {
            ShowWindow(window, SW_HIDE);
        }
        frame_.visible = show;
        if (show && view_.focus != focused_ && GetForegroundWindow() == parent()) {
            SetFocus(window);
            focused_ = view_.focus;
        }
        frame_.focused = show && GetFocus() == window && GetForegroundWindow() == parent();
        frame_.paused = paused();
        if (!paused()) stepped_ = view_.steps;
        if (!show) {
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

    void publish(render::Dx12Renderer& renderer, const contracts::RenderSnapshot& snapshot,
                 const ArenaRound& arena, unsigned width, unsigned height)
    {
        const auto overlay = arena.debug_overlay();
        const auto actors = arena.current_frame();
        const auto stats = renderer.stats();
        frame_.tick = snapshot.tick;
        frame_.round_tick = overlay.tick;
        frame_.world_epoch = snapshot.world_epoch;
        frame_.player_hp = overlay.player_hp;
        frame_.enemy_hp = overlay.enemy_hp;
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
        if (view_.capture != frame_.capture.id) {
            frame_.capture = {.id = view_.capture, .tick = snapshot.tick};
            const auto preview = render::Dx12Preview::capture_bmp(renderer, link_->bmp, link_->max_width, link_->max_height);
            if (preview) {
                frame_.capture.width = preview->width;
                frame_.capture.height = preview->height;
                frame_.capture.bytes = preview->bytes;
            } else {
                copy(frame_.capture.error, preview.error().code);
            }
        }
        link_->response.write(frame_);
    }

private:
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
    studio::detail::View view_;
    studio::detail::Frame frame_;
    std::uint32_t focused_{}, stepped_{};
};

}
