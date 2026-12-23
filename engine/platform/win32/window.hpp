#pragma once

#include "engine/kernel/kernel.hpp"

#include <chrono>
#include <memory>
#include <string_view>
#include <vector>

namespace maha::platform {

enum class EventKind { opened, focus_gained, focus_lost, resized, close_requested, closed };

struct WindowEvent {
    EventKind kind;
    std::chrono::steady_clock::time_point time;
    int width{};
    int height{};
};

struct MouseDelta {
    double x{};
    double y{};
};

class Window {
public:
    // Win32 destruction must occur on the creating thread.
    static kernel::Result<Window> create(std::wstring_view title, int width, int height, bool visible = true,
                                         void* parent = nullptr);
    static kernel::Result<Window> create_client(std::wstring_view title, int width, int height);
    Window(Window&&) noexcept;
    Window& operator=(Window&&) noexcept;
    ~Window();
    bool open() const;
    void* native_handle() const;
    kernel::Result<void> request_close();
    kernel::Result<void> enable_relative_mouse();
    MouseDelta take_relative_mouse();
    kernel::Result<void> pump();
    std::vector<WindowEvent> take_events();
private:
    struct State;
    explicit Window(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

std::chrono::steady_clock::time_point monotonic_now();

}
