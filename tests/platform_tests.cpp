#include "engine/kernel/fixed_clock.hpp"
#include "engine/platform/win32/window.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <thread>

void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

int main()
try {
    using namespace std::chrono_literals;
    maha::kernel::FixedClock one_frame, many_frames, headless;
    check(one_frame.advance(1s).value() == 60, "One second did not produce 60 ticks");
    for (int i = 0; i < 100; ++i) check(many_frames.advance(10ms).has_value(), "Valid frame interval rejected");
    check(headless.step(60).has_value(), "Headless tick failed");
    check(one_frame.ticks() == many_frames.ticks() && many_frames.ticks() == headless.ticks(), "Render cadence changed fixed ticks");
    check(!headless.advance(-1ns) && headless.ticks() == 60, "Negative wall clock moved the simulation");

    using namespace maha::platform;
    auto first = Window::create(L"MachEngine event test", 320, 240, false).value();
    auto second = Window::create(L"MachEngine focus target", 320, 240, false).value();
    bool wrong_thread_rejected = false;
    std::thread worker([&] {
        const auto result = first.pump();
        wrong_thread_rejected = !result && result.error().code == "E_WIN32_THREAD";
    });
    worker.join();
    check(wrong_thread_rejected, "A non-owning thread pumped Win32 messages");
    const auto first_handle = static_cast<HWND>(first.native_handle());
    check(first.enable_relative_mouse().has_value(), "Raw mouse registration failed");
    check(!second.enable_relative_mouse(), "A second window stole the process mouse registration");
    RAWINPUTDEVICE device{};
    UINT device_count = 1;
    check(GetRegisteredRawInputDevices(&device, &device_count, sizeof(device)) == 1
        && device.usUsagePage == 1 && device.usUsage == 2 && device.dwFlags == 0 && device.hwndTarget == first_handle,
        "Relative mouse registration did not target the foreground window");
    const auto initial_mouse = first.take_relative_mouse();
    check(initial_mouse.x == 0 && initial_mouse.y == 0, "Registration produced a mouse delta");
    SetFocus(first_handle);
    check(GetFocus() == first_handle, "Win32 failed to focus the first window");
    SetFocus(static_cast<HWND>(second.native_handle()));
    check(first.request_close().has_value() && first.pump().has_value() && !first.open(), "Failed to close native window through the message queue");
    check(second.enable_relative_mouse().has_value(), "Closed window did not release its mouse registration");
    const auto events = first.take_events();
    const auto opened = std::ranges::find(events, EventKind::opened, &WindowEvent::kind);
    const auto gained = std::ranges::find(events, EventKind::focus_gained, &WindowEvent::kind);
    const auto lost = std::ranges::find(events, EventKind::focus_lost, &WindowEvent::kind);
    const auto closing = std::ranges::find(events, EventKind::close_requested, &WindowEvent::kind);
    const auto closed = std::ranges::find(events, EventKind::closed, &WindowEvent::kind);
    check(opened < gained && gained < lost && lost < closing && closing < closed && closed != events.end(), "Missing or unordered Win32 lifecycle events");
    check(std::ranges::is_sorted(events, {}, &WindowEvent::time), "Event clock moved backwards");
    std::cout << "Win32 lifecycle: opened > focus gained > focus lost > close requested > closed\n";
    return 0;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
