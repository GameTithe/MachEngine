#include "engine/platform/win32/window.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <mutex>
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
    inline static std::mutex raw_mouse_mutex;
    inline static State* raw_mouse_owner{};
    HWND handle{};
    const DWORD thread_id{GetCurrentThreadId()};
    DPI_AWARENESS_CONTEXT previous_dpi{};
    bool events_lost{};
    bool raw_mouse_enabled{};
    MouseDelta mouse_delta;
    std::vector<WindowEvent> events;

    ~State()
    {
        if (thread_id != GetCurrentThreadId()) std::terminate();
        if (handle && !DestroyWindow(handle)) std::terminate();
        if (previous_dpi) SetThreadDpiAwarenessContext(previous_dpi);
    }

    void record(EventKind kind, int width = 0, int height = 0) noexcept
    {
        try {
            events.push_back({kind, monotonic_now(), width, height});
        } catch (...) {
            events_lost = true;
        }
    }

    void read_mouse(LPARAM lparam) noexcept
    {
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER))
                == UINT(-1) || raw.header.dwType != RIM_TYPEMOUSE || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
        mouse_delta.x += raw.data.mouse.lLastX;
        mouse_delta.y += raw.data.mouse.lLastY;
    }

    void release_mouse() noexcept
    {
        if (!raw_mouse_enabled) return;
        const std::lock_guard lock(raw_mouse_mutex);
        const RAWINPUTDEVICE device{0x01, 0x02, RIDEV_REMOVE, nullptr};
        if (!RegisterRawInputDevices(&device, 1, sizeof(device))) events_lost = true;
        raw_mouse_owner = nullptr;
        raw_mouse_enabled = false;
        mouse_delta = {};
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
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
            if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) SetFocus(hwnd);
            break;
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            break;
        case WM_SETFOCUS: state->record(EventKind::focus_gained); break;
        case WM_KILLFOCUS:
            state->mouse_delta = {};
            state->record(EventKind::focus_lost);
            break;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_CONTEXTMENU:
            // Keep Studio's shortcuts and scrolling without waiting on its UI thread in DefWindowProc.
            if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) {
                if (const auto parent = GetParent(hwnd)) PostMessageW(parent, message, wparam, lparam);
                return 0;
            }
            break;
        case WM_SETCURSOR:
            // DefWindowProc synchronously asks the Studio process on every pointer move.
            if (LOWORD(lparam) == HTCLIENT && reinterpret_cast<HWND>(wparam) == hwnd &&
                (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)) {
                SetCursor(reinterpret_cast<HCURSOR>(GetClassLongPtrW(hwnd, GCLP_HCURSOR)));
                return TRUE;
            }
            break;
        case WM_INPUT:
            if (state->raw_mouse_enabled && GetFocus() == hwnd && GET_RAWINPUT_CODE_WPARAM(wparam) == RIM_INPUT) {
                state->read_mouse(lparam);
            }
            break;
        case WM_SIZE: state->record(EventKind::resized, LOWORD(lparam), HIWORD(lparam)); break;
        case WM_CLOSE:
            state->record(EventKind::close_requested);
            if (!DestroyWindow(hwnd)) state->events_lost = true;
            return 0;
        case WM_DESTROY: state->record(EventKind::closed); break;
        case WM_NCDESTROY:
            state->release_mouse();
            state->handle = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

kernel::Result<Window> Window::create(std::wstring_view title, int width, int height, bool visible, void* parent)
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
    const auto owner = static_cast<HWND>(parent);
    if (owner) {
        // The parent supplies client pixels. Mismatched DPI contexts can reset awareness across processes.
        state->previous_dpi = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(owner));
        if (!state->previous_dpi) return win32_error("SetThreadDpiAwarenessContext", GetLastError());
    }
    const DWORD style = owner ? WS_CHILD | WS_CLIPSIBLINGS : WS_OVERLAPPEDWINDOW;
    const int origin = owner ? 0 : CW_USEDEFAULT;
    if (!CreateWindowExW(0, window_class, terminated_title.c_str(), style, origin,
                         origin, width, height, owner, nullptr, instance, state.get())) {
        return win32_error("CreateWindowExW", GetLastError());
    }
    if (visible) ShowWindow(state->handle, SW_SHOW);
    return Window(std::move(state));
}

kernel::Result<Window> Window::create_client(std::wstring_view title, int width, int height)
{
    const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!previous) return win32_error("SetThreadDpiAwarenessContext", GetLastError());
    auto window = create(title, width, height, false);
    if (!window) {
        SetThreadDpiAwarenessContext(previous);
        return std::unexpected(window.error());
    }
    window->state_->previous_dpi = previous;
    const auto hwnd = window->state_->handle;
    RECT outer{0, 0, width, height};
    if (!AdjustWindowRectExForDpi(&outer, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(hwnd))) {
        return win32_error("AdjustWindowRectExForDpi", GetLastError());
    }
    if (!SetWindowPos(hwnd, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
            SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER)) {
        return win32_error("SetWindowPos", GetLastError());
    }
    ShowWindow(hwnd, SW_SHOW);
    RECT client{};
    if (!GetClientRect(hwnd, &client)) return win32_error("GetClientRect", GetLastError());
    if (client.right - client.left != width || client.bottom - client.top != height) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32", "Window client size does not match the requested pixel extent", {}});
    }
    return window;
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

kernel::Result<void> Window::enable_relative_mouse()
{
    if (!open()) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32", "Relative mouse input requires an open window on its owning thread", {}});
    }
    const std::lock_guard lock(State::raw_mouse_mutex);
    if (state_->raw_mouse_enabled) return {};
    if (State::raw_mouse_owner) {
        return std::unexpected(kernel::Diagnostic{"E_WIN32", "Another window already receives relative mouse input", {}});
    }
    const RAWINPUTDEVICE device{0x01, 0x02, 0, state_->handle};
    if (!RegisterRawInputDevices(&device, 1, sizeof(device))) return win32_error("RegisterRawInputDevices", GetLastError());
    State::raw_mouse_owner = state_.get();
    state_->raw_mouse_enabled = true;
    return {};
}

MouseDelta Window::take_relative_mouse()
{
    return open() ? std::exchange(state_->mouse_delta, {}) : MouseDelta{};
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
