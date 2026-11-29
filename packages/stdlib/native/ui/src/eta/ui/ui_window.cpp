/**
 * @file ui_window.cpp
 * @brief Standalone native window for std.ui apps (`etai app.eta --ui window`).
 *
 * Windows only: a plain Win32 window hosting Microsoft Edge WebView2 (the
 * WebView2 SDK, linked through its static loader, so there is no extra DLL to
 * ship). The WebView2 runtime is part of Windows 10/11. Other platforms do not
 * compile this file; there `--ui window` falls back to the browser.
 *
 * Compiled only into the eta-ui sidecar when the ETA_UI_WINDOW CMake option
 * is on; it registers itself through eta::ui::window_hooks() at load time.
 *
 * The window owns a dedicated thread (an STA running its own message loop).
 * open_window() blocks until the WebView2 controller exists or creation
 * fails, so a missing runtime is reported as "unavailable" and ui:run falls
 * back to the browser. Closing the window posts {"type":"quit"} to the Eta
 * event loop, so `ui:run` returns; stopping the UI from Eta closes the window.
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <wrl.h>

#include <WebView2.h>

#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>

#include "eta/ui/ui_server.h"

namespace eta::ui {
namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClass[] = L"EtaUiWindow";

struct WindowState {
    std::mutex mu;
    HWND hwnd{nullptr};
    bool open{false};
};

WindowState& state() {
    static auto* s = new WindowState();  // intentionally leaked (see UiServer)
    return *s;
}

/// Per-window data owned by the window thread.
struct Window {
    HWND hwnd{nullptr};
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    std::wstring url;
    std::promise<bool>* started{nullptr};  // fulfilled exactly once by settle()
    bool settled{false};
    bool ok{false};

    void settle(bool success) {
        if (settled) return;
        settled = true;
        ok = success;
        started->set_value(success);
    }

    void fit() {
        if (!controller) return;
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        controller->put_Bounds(bounds);
    }
};

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

/// WebView2 keeps a profile on disk; the default (next to the executable)
/// is not writable under Program Files, so use %LOCALAPPDATA%\eta\WebView2.
std::wstring user_data_dir() {
    PWSTR base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) {
        dir = (std::filesystem::path(base) / L"eta" / L"WebView2").wstring();
    }
    CoTaskMemFree(base);
    return dir;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* w = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        break;
    }
    case WM_SIZE:
        if (w) w->fit();
        return 0;
    case WM_DPICHANGED: {
        const auto* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool register_class(HINSTANCE inst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &window_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));  // IDI_APPLICATION
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

/// Start WebView2 in `w->hwnd`; settles `w->started` from the callbacks.
HRESULT start_webview(Window* w) {
    const std::wstring data_dir = user_data_dir();
    return CreateCoreWebView2EnvironmentWithOptions(
        nullptr, data_dir.empty() ? nullptr : data_dir.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [w](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || env == nullptr) {
                    w->settle(false);
                    DestroyWindow(w->hwnd);
                    return S_OK;
                }
                return env->CreateCoreWebView2Controller(
                    w->hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [w](HRESULT hr2, ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(hr2) || controller == nullptr) {
                                w->settle(false);
                                DestroyWindow(w->hwnd);
                                return S_OK;
                            }
                            w->controller = controller;
                            w->controller->get_CoreWebView2(&w->webview);
                            w->fit();
                            w->webview->Navigate(w->url.c_str());
                            ShowWindow(w->hwnd, SW_SHOWNORMAL);
                            SetForegroundWindow(w->hwnd);
                            w->settle(true);
                            return S_OK;
                        })
                        .Get());
            })
            .Get());
}

void run_window(Window& w, const std::string& title, int width, int height) {
    auto& st = state();
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    // Thread-level DPI awareness: crisp rendering without changing the
    // awareness of the host process.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const UINT dpi = GetDpiForSystem();
    const int cw = MulDiv(width > 0 ? width : 1440, static_cast<int>(dpi), 96);
    const int ch = MulDiv(height > 0 ? height : 900, static_cast<int>(dpi), 96);

    if (register_class(inst)) {
        w.hwnd = CreateWindowExW(0, kWindowClass, widen(title).c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                 CW_USEDEFAULT, cw, ch, nullptr, nullptr, inst, &w);
    }
    if (w.hwnd == nullptr) {
        w.settle(false);
        return;
    }
    {
        std::lock_guard lock(st.mu);
        st.hwnd = w.hwnd;
    }
    if (FAILED(start_webview(&w))) {
        w.settle(false);
        DestroyWindow(w.hwnd);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    // The window may close before WebView2 finished starting.
    w.settle(false);
    {
        std::lock_guard lock(st.mu);
        st.hwnd = nullptr;
    }
    if (w.controller) w.controller->Close();
    w.webview.Reset();
    w.controller.Reset();
}

bool open_window(const std::string& url, const std::string& title, int width, int height) {
    auto& s = state();
    {
        std::lock_guard lock(s.mu);
        if (s.open) return true;
        s.open = true;
    }
    std::promise<bool> ready;
    auto result = ready.get_future();
    std::thread([url, title, width, height, ready = std::move(ready)]() mutable {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Window w;
        w.url = widen(url);
        w.started = &ready;
        run_window(w, title, width, height);  // settles `ready` on every path
        if (SUCCEEDED(co)) CoUninitialize();
        {
            std::lock_guard lock(state().mu);
            state().open = false;
        }
        if (w.ok) UiServer::instance().post("{\"type\":\"quit\",\"reason\":\"window-closed\"}");
    }).detach();
    return result.get();
}

void close_window() {
    auto& s = state();
    std::lock_guard lock(s.mu);
    // PostMessage is safe from any thread; the window thread destroys it.
    if (s.hwnd != nullptr) PostMessageW(s.hwnd, WM_CLOSE, 0, 0);
}

struct Registrar {
    Registrar() {
        window_hooks().open = &open_window;
        window_hooks().close = &close_window;
    }
};

const Registrar registrar;

} // namespace
} // namespace eta::ui
