#pragma once

#include "apps/player/frame_timing.hpp"
#include "apps/player/studio_link.hpp"
#include "engine/render/dx12_renderer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace maha::runtime {

// A native game owns its input, simulation and swap chain. Only the editor viewport is shared.
class NativeStudio {
public:
    enum class Action { stop, idle, redraw, advance };

    struct State {
        std::uint64_t tick{}, round_tick{}, world_epoch{1};
        std::string_view phase, camera, player_id, enemy_id;
        std::array<double, 3> player_position{}, enemy_position{};
        unsigned player_hp{}, enemy_hp{}, damage{}, cooldown_ticks{};
        bool combat_enabled{}, navigation_enabled{};
    };

    explicit NativeStudio(std::wstring_view channel) : link_(parse_handle(channel))
    {
        if (link_->version != studio::detail::Channel::protocol || !valid_parent() ||
            link_->editor_pid == GetCurrentProcessId()) {
            throw std::runtime_error("Invalid MachStudio channel or parent");
        }
        if (link_->restore.version) throw std::runtime_error("Native games cannot load an Arena checkpoint");
        frame_.pid = GetCurrentProcessId();
    }

    HWND parent() const { return link_->parent; }
    std::uint64_t revision() const { return link_->revision; }
    bool paused() const { return frame_.paused; }
    bool focused() const { return frame_.focused; }
    bool capture_requested() const { return view_.capture != frame_.capture.id; }

    // The child tracks the panel immediately. Avoid draining all DX12 fences on every drag event.
    bool resize_ready(unsigned width, unsigned height)
    {
        if (width == frame_.width && height == frame_.height) {
            pending_ = {};
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        pending_.request(width, height, now, defer_resize_ && !paused() && !capture_requested());
        return pending_.take(now).has_value();
    }

    static bool route(HWND window, UINT message, WPARAM key, LPARAM data)
    {
        const bool click = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN;
        const bool shortcut = (message == WM_KEYDOWN || message == WM_KEYUP) && key >= VK_F5 && key <= VK_F7;
        if (!click && !shortcut) return false;
        if (!(GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)) return false;
        const auto parent = GetParent(window);
        if (!parent) return false;
        if (click && GetForegroundWindow() == parent) SetFocus(window);
        if (shortcut) PostMessageW(parent, message, key, data);
        return shortcut;
    }

    // Call on the window thread after pumping messages, before updating the game.
    Action poll(HWND window, render::Dx12Renderer& renderer)
    {
        if (InterlockedCompareExchange(&link_->stop, 0, 0) || !valid_parent() ||
            !IsWindow(window) || GetParent(window) != parent()) return Action::stop;
        const auto previous = view_;
        link_->request.read(view_);
        const bool show = !view_.staging && view_.width > 0 && view_.height > 0 && !IsIconic(parent());
        const bool resize = !frame_.visible || view_.width != previous.width || view_.height != previous.height;
        const bool redraw = resize || !frame_.paused;
        if (show && (resize || view_.x != previous.x || view_.y != previous.y)) {
            if (!SetWindowPos(window, HWND_TOP, view_.x, view_.y, view_.width, view_.height,
                              SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
                if (!valid_parent() || !IsWindow(window)) return Action::stop;
                throw std::runtime_error("Cannot resize the MachStudio Game viewport");
            }
        } else if (!show && frame_.visible) {
            ShowWindow(window, SW_HIDE);
        }
        if (show && view_.focus != focused_ && GetForegroundWindow() == parent()) {
            SetFocus(window);
            focused_ = view_.focus;
        }
        defer_resize_ = frame_.visible;
        frame_.visible = show;
        frame_.focused = show && GetFocus() == window && GetForegroundWindow() == parent();
        frame_.paused = view_.pause;
        if (view_.freeze && frame_.frozen != view_.freeze) {
            frame_.frozen = view_.freeze;
            copy(frame_.freeze_error, "Native games do not expose Arena checkpoints");
        }
        if (!paused()) stepped_ = view_.steps;
        if (!show) {
            if (capture_requested()) {
                frame_.capture = {.id = view_.capture, .tick = frame_.tick};
                copy(frame_.capture.error, "Game viewport hidden");
            }
        } else {
            if (!paused()) return Action::advance;
            if (stepped_ != view_.steps) {
                ++stepped_;
                return Action::advance;
            }
            if (redraw) return Action::redraw;
            capture(renderer);
        }
        link_->response.write(frame_);
        return Action::idle;
    }

    // When using a compositor, include its UI on a requested capture and every paused redraw.
    void publish(render::Dx12Renderer& renderer, unsigned width, unsigned height, const State& game)
    {
        const auto stats = renderer.stats();
        frame_.tick = game.tick;
        frame_.round_tick = game.round_tick;
        frame_.world_epoch = game.world_epoch;
        copy(frame_.phase, game.phase);
        copy(frame_.camera, game.camera);
        copy(frame_.player_id, game.player_id);
        copy(frame_.enemy_id, game.enemy_id);
        frame_.player_position = game.player_position;
        frame_.enemy_position = game.enemy_position;
        frame_.player_hp = game.player_hp;
        frame_.enemy_hp = game.enemy_hp;
        frame_.damage = game.damage;
        frame_.cooldown_ticks = game.cooldown_ticks;
        frame_.combat_enabled = game.combat_enabled;
        frame_.navigation_enabled = game.navigation_enabled;
        frame_.width = width;
        frame_.height = height;
        frame_.submitted_frames = stats.submitted_frames;
        frame_.resizes = stats.resize_count;
        frame_.software_adapter = stats.software_adapter;
        frame_.debug_layer = stats.debug_layer;
        frame_.validation_errors = renderer.validation_errors().size();
        copy(frame_.adapter, stats.adapter);
        captured_ = false;
        capture(renderer);
        link_->response.write(frame_);
    }

private:
    static HANDLE parse_handle(std::wstring_view decimal)
    {
        std::uintptr_t value{};
        for (const auto c : decimal) {
            if (c < L'0' || c > L'9' || value > (std::numeric_limits<std::uintptr_t>::max() - (c - L'0')) / 10)
                throw std::invalid_argument("Invalid --mach-studio handle");
            value = value * 10 + (c - L'0');
        }
        if (!value) throw std::invalid_argument("Missing --mach-studio handle");
        return reinterpret_cast<HANDLE>(value);
    }

    bool valid_parent() const
    {
        DWORD owner{};
        return parent() && GetWindowThreadProcessId(parent(), &owner) && owner == link_->editor_pid;
    }

    void capture(render::Dx12Renderer& renderer)
    {
        if (!capture_requested()) return;
        if (captured_) {
            frame_.capture.id = view_.capture;
            return;
        }
        frame_.capture = {.id = view_.capture, .tick = frame_.tick};
        const auto image = render::Dx12Preview::capture_bmp(renderer, link_->bmp, link_->max_width, link_->max_height);
        if (!image) {
            copy(frame_.capture.error, image.error().code);
            return;
        }
        frame_.capture.width = image->width;
        frame_.capture.height = image->height;
        frame_.capture.bytes = image->bytes;
        captured_ = true;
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
    PendingResize pending_;
    std::uint32_t focused_{}, stepped_{};
    bool defer_resize_{}, captured_{};
};

}
