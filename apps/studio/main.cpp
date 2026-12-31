#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <objbase.h>
#include "editor.hpp"
#ifdef MAHA_STUDIO_TEST_BUILD
#include "tests/dx12_test.hpp"
#endif
#include <imgui_impl_win32.h>
#include <imgui_impl_dx12.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <thread>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using namespace maha;
using namespace maha::studio;
using namespace std::chrono_literals;

struct Options {
    fs::path workspace;
    fs::path project;
    std::string pipe = std::to_string(GetCurrentProcessId());
    bool hidden{}, debug{}, reset_layout{}, trust_native{};
};

void parse(Options& options)
{
    int argc;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) throw std::runtime_error("Could not read program arguments");
    std::unique_ptr<void, decltype(&LocalFree)> guard(argv, LocalFree);
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg = argv[i];
        if (arg == L"--hidden") options.hidden = true;
        else if (arg == L"--trust-native") options.trust_native = true;
        else if (arg == L"--gpu-debug") options.debug = true;
        else if (arg == L"--reset-layout") options.reset_layout = true;
        else if (arg == L"--workspace" && i + 1 < argc) options.workspace = fs::absolute(argv[++i]);
        else if (arg == L"--project" && i + 1 < argc) options.project = fs::absolute(argv[++i]);
        else if (arg == L"--pipe" && i + 1 < argc) options.pipe = utf8(argv[++i]);
        else throw std::invalid_argument("MachStudio [--workspace DIR] [--project DIR [--trust-native]] [--pipe ID] [--gpu-debug] [--reset-layout]");
    }
    if (options.trust_native && options.project.empty()) throw std::invalid_argument("--trust-native requires --project");
    if (options.workspace.empty()) {
        PWSTR docs{};
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)))
            throw std::runtime_error("Use --workspace to select a game workspace");
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> free_docs(docs, CoTaskMemFree);
        options.workspace = fs::path(docs) / L"MachProjects";
    }
}

struct Window {
    HWND hwnd{};
    bool closing{}, minimized{};
    unsigned width{}, height{};
    float dpi{};
    static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wparam, lparam);
        if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) SetFocus(hwnd);
        if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return 1;
        switch (msg) {
        case WM_CLOSE: self->closing = true; return 0;
        case WM_SIZE:
            self->minimized = wparam == SIZE_MINIMIZED;
            if (!self->minimized) { self->width = LOWORD(lparam); self->height = HIWORD(lparam); }
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {1024, 650};
            return 0;
        case WM_DPICHANGED: {
            self->dpi = HIWORD(wparam) / 96.0f;
            const auto bounds = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, bounds->right - bounds->left,
                bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SYSCOMMAND: if ((wparam & 0xfff0) == SC_KEYMENU) return 0; break;
        case WM_ERASEBKGND: return 1;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    explicit Window(HINSTANCE instance, bool hidden)
    {
        ImGui_ImplWin32_EnableDpiAwareness();
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_CLASSDC;
        wc.lpfnWndProc = procedure;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"MachStudio.Window";
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Cannot register MachStudio window");
        RECT screen{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &screen, 0);
        const auto sw = screen.right - screen.left, sh = screen.bottom - screen.top;
        const auto w = hidden ? 1600L : std::min(1760L, sw - 48);
        const auto h = hidden ? 1000L : std::min(1110L, sh - 48);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"MachStudio", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            screen.left + (sw - w) / 2, screen.top + (sh - h) / 2, w, h, nullptr, nullptr, instance, this);
        if (!hwnd) throw std::runtime_error("Cannot create MachStudio window");
        constexpr BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
        RECT client{};
        GetClientRect(hwnd, &client);
        width = client.right; height = client.bottom;
        dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    }
    ~Window() { if (hwnd) DestroyWindow(hwnd); }
};

template<class T> T checked(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + "  " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

struct UiContext {
    std::string ini;
    UiContext(HWND hwnd, const Options& options)
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigWindowsMoveFromTitleBarOnly = true;
        io.ConfigDockingTransparentPayload = true;
        io.IniFilename = nullptr;
        if (!options.hidden) {
            const auto path = fs::u8path(MAHA_SOURCE_ROOT) / "out" / "studio" / "layout.ini";
            fs::create_directories(path.parent_path());
            ini = utf8(path);
            io.IniFilename = ini.c_str();
            if (options.reset_layout) ImGui::LoadIniSettingsFromMemory("");
        }
        if (!ImGui_ImplWin32_Init(hwnd)) throw std::runtime_error("ImGui Win32 initialization failed");
    }
    ~UiContext()
    {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
};

int run(HINSTANCE instance, const Options& options)
{
    Window window(instance, options.hidden);
    UiContext ui(window.hwnd, options);
    Theme theme;
    theme.apply(window.dpi);
    unsigned width = window.width, height = window.height;
    bool software = false;
#ifdef MAHA_STUDIO_TEST_BUILD
    software = options.hidden && dx12_test::use_warp();
#endif
    auto renderer = checked(render::Dx12Renderer::create(window.hwnd, width, height, options.debug, {}, software));
    Compositor compositor;
    checked(renderer.initialize_compositor(compositor));
    struct Drain {
        render::Dx12Renderer& renderer;
        ~Drain() { (void)renderer.wait_idle(); }
    } drain{renderer};
    Editor editor(window.hwnd, options.workspace, options.project, options.pipe, theme, renderer, compositor,
                  modules::load_catalog(fs::u8path(MAHA_SOURCE_ROOT) / "modules"));
    editor.configure_native_session(options.hidden, options.trust_native);
    if (!options.hidden) {
        if (options.reset_layout) editor.reset_layout();
        ShowWindow(window.hwnd, SW_SHOWMAXIMIZED);
        UpdateWindow(window.hwnd);
    }
    std::wstring title;
    using Clock = std::chrono::steady_clock;
    auto next_frame = Clock::time_point{};
    while (!editor.done()) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) window.closing = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (window.closing) {
            window.closing = false;
            editor.request_close();
        }
        if (!window.minimized && (options.hidden || GetForegroundWindow() != window.hwnd)) {
            // On a WARP test VM the editor and the Player build compete for the same CPU.
            const auto background_period = software && editor.busy() ? 500ms : 1'000'000'000ns / 30;
            const auto now = Clock::now();
            if (now < next_frame) {
                const auto wait = std::chrono::ceil<std::chrono::milliseconds>(next_frame - now);
                MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(wait.count()), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            // Render and Present consume this interval. Drop missed frames after a long stall.
            next_frame = (now - next_frame >= background_period ? now : next_frame) + background_period;
        } else {
            next_frame = {};
        }
        if (window.width && window.height && (width != window.width || height != window.height)) {
            width = window.width;
            height = window.height;
            checked(renderer.resize(width, height));
            compositor.resized();
        }
        if (options.hidden) {
            // A headless test can end its own editor over the inherited pipe, without exposing a desktop close command.
            const auto input = GetStdHandle(STD_INPUT_HANDLE);
            DWORD bytes{};
            if (GetFileType(input) == FILE_TYPE_PIPE && PeekNamedPipe(input, nullptr, 0, nullptr, &bytes, nullptr) && bytes) {
                char key{};
                if (ReadFile(input, &key, 1, &bytes, nullptr) && key == 'q') editor.request_close();
            }
        }
        editor.update(window.minimized);
        if (editor.done()) break;
        if (window.minimized) {
            std::this_thread::sleep_for(50ms);
            continue;
        }
        if (window.dpi != theme.scale) theme.apply(window.dpi);
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        editor.draw();
        ImGui::Render();
        checked(renderer.draw(editor.snapshot(), true, &compositor));
        editor.after_present(width, height);
        if (const auto caption = editor.title(); caption != title) {
            title = caption;
            SetWindowTextW(window.hwnd, title.c_str());
        }
    }
    checked(renderer.wait_idle());
    return renderer.validation_errors().empty() ? 0 : 2;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    Options options;
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int status = 1;
    try {
        parse(options);
        status = run(instance, options);
    } catch (const std::exception& error) {
        try {
            auto path = fs::u8path(MAHA_SOURCE_ROOT) / "out" / "studio";
            fs::create_directories(path);
            std::ofstream(path / ("error-" + std::to_string(GetCurrentProcessId()) + ".log")) << error.what() << '\n';
            if (!options.hidden) MessageBoxW(nullptr, fs::u8path(error.what()).c_str(), L"MachStudio", MB_ICONERROR);
        } catch (...) {}
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return status;
}
