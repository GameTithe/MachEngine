#include "engine/platform/win32/window.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <utility>

namespace maha::platform {
namespace {

constexpr wchar_t window_class[] = L"MachEngine.Platform.Window";

std::unexpected<kernel::Diagnostic> win32_error(std::string operation, DWORD code)
{
    return std::unexpected(kernel::Diagnostic{"E_WIN32", std::move(operation) + " failed: " + std::to_string(code), {}});
}

}

struct Window::State {
    HWND handle{};
    const DWORD thread_id{GetCurrentThreadId()};
    bool events_lost{};
    std::vector<WindowEvent> events;

    ~State()
    {
        if (thread_id != GetCurrentThreadId()) std::terminate();
        if (handle && !DestroyWindow(handle)) std::terminate();
    }

    void record(EventKind kind, int width = 0, int height = 0) noexcept
    {
        try {
            events.push_back({kind, monotonic_now(), width, height});
        } catch (...) {
            events_lost = true;
        }
    }

    static LRESULT CALLBACK callback(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) noexcept
    {
        if (message == WM_NCCREATE) {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            auto* state = static_cast<State*>(creation->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->handle = hwnd;
        }
        auto* state = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!state) return DefWindowProcW(hwnd, message, wparam, lparam);
        switch (message) {
        case WM_CREATE: state->record(EventKind::opened); break;
        case WM_SETFOCUS: state->record(EventKind::focus_gained); break;
        case WM_KILLFOCUS: state->record(EventKind::focus_lost); break;
        case WM_SIZE: state->record(EventKind::resized, LOWORD(lparam), HIWORD(lparam)); break;
        case WM_CLOSE:
            state->record(EventKind::close_requested);
            if (!DestroyWindow(hwnd)) state->events_lost = true;
            return 0;
        case WM_DESTROY: state->record(EventKind::closed); break;
        case WM_NCDESTROY:
            state->handle = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

kernel::Result<Window> Window::create(std::wstring_view title, int width, int height, bool visible)
{
    if (width <= 0 || height <= 0) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32", "Window dimensions must be positive", {}});
    }
    const auto instance = GetModuleHandleW(nullptr);
    static const DWORD registration_error = [instance] {
        WNDCLASSW descriptor{};
        descriptor.lpfnWndProc = &State::callback;
        descriptor.hInstance = instance;
        descriptor.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        descriptor.lpszClassName = window_class;
        return RegisterClassW(&descriptor) ? ERROR_SUCCESS : GetLastError();
    }();
    if (registration_error != ERROR_SUCCESS) return win32_error("RegisterClassW", registration_error);

    auto state = std::make_unique<State>();
    const std::wstring terminated_title(title);
    if (!CreateWindowExW(0, window_class, terminated_title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                         CW_USEDEFAULT, width, height, nullptr, nullptr, instance, state.get())) {
        return win32_error("CreateWindowExW", GetLastError());
    }
    if (visible) ShowWindow(state->handle, SW_SHOW);
    return Window(std::move(state));
}

Window::Window(std::unique_ptr<State> state) : state_(std::move(state)) {}
Window::Window(Window&&) noexcept = default;
Window& Window::operator=(Window&&) noexcept = default;
Window::~Window() = default;
bool Window::open() const { return native_handle() != nullptr; }
void* Window::native_handle() const
{
    return state_ && state_->thread_id == GetCurrentThreadId() ? state_->handle : nullptr;
}

kernel::Result<void> Window::request_close()
{
    if (state_ && state_->thread_id != GetCurrentThreadId()) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32_THREAD", "Window belongs to another thread", {}});
    }
    if (open() && !PostMessageW(state_->handle, WM_CLOSE, 0, 0)) {
        return win32_error("PostMessageW", GetLastError());
    }
    return {};
}

kernel::Result<void> Window::pump()
{
    if (state_ && state_->thread_id != GetCurrentThreadId()) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32_THREAD", "Window belongs to another thread", {}});
    }
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            if (open() && !DestroyWindow(state_->handle)) return win32_error("DestroyWindow", GetLastError());
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (state_ && std::exchange(state_->events_lost, false)) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32", "Window event queue could not record events", {}});
    }
    return {};
}

std::vector<WindowEvent> Window::take_events()
{
    if (state_ && state_->thread_id != GetCurrentThreadId()) return {};
    return state_ ? std::exchange(state_->events, {}) : std::vector<WindowEvent>{};
}

std::chrono::steady_clock::time_point monotonic_now() { return std::chrono::steady_clock::now(); }

}
