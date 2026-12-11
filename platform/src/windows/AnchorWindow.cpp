#include "xpcog/platform/AnchorWindow.hpp"

#include "WinString.hpp"

namespace xpcog::platform {

void* anchorWindow() {
    // Top-level, never shown, and kept out of Alt+Tab and the taskbar by being
    // a tool window. Not message-only: what binds to it is told to expect a
    // top-level window, and this is one in every respect but being seen.
    static const HWND window = [] {
        constexpr wchar_t kWindowClass[] = L"XPCog.Anchor";
        const HINSTANCE   instance       = ::GetModuleHandleW(nullptr);
        WNDCLASSEXW       cls{};
        cls.cbSize        = sizeof(cls);
        cls.lpfnWndProc   = &::DefWindowProcW;
        cls.hInstance     = instance;
        cls.lpszClassName = kWindowClass;
        if (::RegisterClassExW(&cls) == 0) {
            return static_cast<HWND>(nullptr);
        }
        return ::CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"XPCog", WS_POPUP, 0, 0, 0, 0,
                                 nullptr, nullptr, instance, nullptr);
    }();
    return window;
}

}  // namespace xpcog::platform
