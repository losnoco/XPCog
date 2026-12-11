#include "xpcog/platform/Notifier.hpp"
#include "xpcog/platform/TrayIcon.hpp"

#include "WinString.hpp"

#include <shellapi.h>
#include <wincodec.h>

#include <winrt/base.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

// The notification area, through Shell_NotifyIcon and a message-only window.
//
// This was the WinUI player's own (app-winui/src/Tray.cpp) while that player
// existed, because WinUI has no tray and the icon came from its resources. It
// is here now, behind the same seam the Linux tray is behind, so that the
// interface above does not know which desktop it is on. The icon arrives as
// pixels through setIcon(), not from a resource, for the same reason.
//
// Notifications are the same icon's balloons, which Windows 10 and 11 show as
// toasts. A real toast needs an AppUserModelID registered with a shortcut, and
// an unpackaged player run from a build tree has neither; a balloon needs only
// the icon. So the notifier is the tray, and where there is no tray there are
// no notifications -- which is what the WinUI player did.
//
// The window is made on the thread that calls TrayIcon::create(), and that
// thread has to be running a message loop: the interface thread, which is.

namespace xpcog::platform {
namespace {

constexpr UINT    kCallbackMessage  = WM_APP + 1;
constexpr UINT    kIconId           = 1;
constexpr wchar_t kWindowClass[]    = L"XPCog.Tray";
constexpr int     kBalloonImageSide = 48;

template <std::size_t N>
void copyInto(wchar_t (&field)[N], const std::wstring& text) {
    const std::size_t length = std::min(text.size(), N - 1);
    std::wmemcpy(field, text.data(), length);
    field[length] = L'\0';
}

/// An icon from 32-bit BGRA rows, top down, straight alpha.
HICON iconFromBgra(const BYTE* bgra, int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize        = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth       = width;
    info.bmiHeader.biHeight      = -height;
    info.bmiHeader.biPlanes      = 1;
    info.bmiHeader.biBitCount    = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void*   bits   = nullptr;
    HBITMAP colour = ::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (colour == nullptr) {
        return nullptr;
    }
    std::memcpy(bits, bgra, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    HBITMAP  mask = ::CreateBitmap(width, height, 1, 1, nullptr);
    ICONINFO parts{TRUE, 0, 0, mask, colour};
    HICON    icon = ::CreateIconIndirect(&parts);
    ::DeleteObject(mask);
    ::DeleteObject(colour);
    return icon;
}

/// TrayImage is A, R, G, B a byte each; a DIB wants B, G, R, A.
HICON iconFromImage(const TrayImage& image) {
    const std::size_t pixels =
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height);
    if (image.width <= 0 || image.height <= 0 || image.argb.size() != pixels * 4) {
        return nullptr;
    }
    std::vector<BYTE> bgra(pixels * 4);
    for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
        const std::byte* in  = image.argb.data() + pixel * 4;
        BYTE*            out = bgra.data() + pixel * 4;
        out[0] = static_cast<BYTE>(in[3]);
        out[1] = static_cast<BYTE>(in[2]);
        out[2] = static_cast<BYTE>(in[1]);
        out[3] = static_cast<BYTE>(in[0]);
    }
    return iconFromBgra(bgra.data(), image.width, image.height);
}

/// A picture file of any kind WIC reads, as a square icon.
HICON iconFromFile(const std::wstring& path, int side) {
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.put())))) {
        return nullptr;
    }
    winrt::com_ptr<IWICBitmapDecoder>     decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICBitmapScaler>      scaler;
    winrt::com_ptr<IWICFormatConverter>   converter;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnLoad, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())) ||
        FAILED(factory->CreateBitmapScaler(scaler.put())) ||
        FAILED(scaler->Initialize(frame.get(), static_cast<UINT>(side), static_cast<UINT>(side),
                                  WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(scaler.get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }
    const UINT        stride = static_cast<UINT>(side) * 4;
    std::vector<BYTE> bgra(static_cast<std::size_t>(stride) * static_cast<std::size_t>(side));
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(bgra.size()), bgra.data()))) {
        return nullptr;
    }
    return iconFromBgra(bgra.data(), side, side);
}

class WindowsTrayIcon;

/// The one tray of this process, for the notifier to speak through. Set and
/// cleared on the interface thread, which is also the only one that reads it.
WindowsTrayIcon* g_tray = nullptr;

class WindowsTrayIcon final : public TrayIcon {
public:
    explicit WindowsTrayIcon(Dispatcher dispatch) : TrayIcon(std::move(dispatch)) {
        const HINSTANCE instance = ::GetModuleHandleW(nullptr);
        static const ATOM registered = [instance] {
            WNDCLASSEXW cls{};
            cls.cbSize        = sizeof(cls);
            cls.lpfnWndProc   = &WindowsTrayIcon::windowProc;
            cls.hInstance     = instance;
            cls.lpszClassName = kWindowClass;
            return ::RegisterClassExW(&cls);
        }();
        if (registered == 0) {
            return;
        }
        hwnd_ = ::CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"XPCog", WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, instance, this);
        if (hwnd_ == nullptr) {
            return;
        }
        // Explorer restarting takes every icon with it and says so with this.
        taskbarCreated_ = ::RegisterWindowMessageW(L"TaskbarCreated");
        // Until setIcon() brings the player's own.
        // IDI_APPLICATION by number: the macro is the narrow spelling in a build
        // that does not define UNICODE, which this one does not.
        icon_   = ::LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        shared_ = true;
        shown_  = add();
        g_tray  = this;
    }

    ~WindowsTrayIcon() override {
        if (g_tray == this) {
            g_tray = nullptr;
        }
        remove();
        if (hwnd_ != nullptr) {
            ::DestroyWindow(hwnd_);
        }
        releaseIcon();
        if (balloon_ != nullptr) {
            ::DestroyIcon(balloon_);
        }
    }

    bool isAvailable() const override { return shown_; }

    void setIcon(const std::vector<TrayImage>& sizes) override {
        if (hwnd_ == nullptr || sizes.empty()) {
            return;
        }
        // The size the notification area draws at this scale, or the nearest
        // one above it: scaling down keeps an icon sharp, scaling up does not.
        const int wanted = ::GetSystemMetricsForDpi(SM_CXSMICON, ::GetDpiForSystem());
        const TrayImage* best = nullptr;
        for (const TrayImage& image : sizes) {
            if (best == nullptr) {
                best = &image;
                continue;
            }
            const bool bestCovers  = best->width >= wanted;
            const bool imageCovers = image.width >= wanted;
            if ((imageCovers && !bestCovers) ||
                (imageCovers == bestCovers &&
                 std::abs(image.width - wanted) < std::abs(best->width - wanted))) {
                best = &image;
            }
        }
        const HICON made = iconFromImage(*best);
        if (made == nullptr) {
            return;
        }
        releaseIcon();
        icon_   = made;
        shared_ = false;
        if (shown_) {
            NOTIFYICONDATAW data = base();
            data.uFlags          = NIF_ICON;
            data.hIcon           = icon_;
            ::Shell_NotifyIconW(NIM_MODIFY, &data);
        }
    }

    void setToolTip(const std::string& title, const std::string& body) override {
        tip_ = toWide(title);
        if (!body.empty()) {
            tip_ += L"\n" + toWide(body);
        }
        if (shown_) {
            NOTIFYICONDATAW data = base();
            data.uFlags          = NIF_TIP | NIF_SHOWTIP;
            copyInto(data.szTip, tip_);
            ::Shell_NotifyIconW(NIM_MODIFY, &data);
        }
    }

    void setMenu(const std::vector<TrayMenuItem>& items) override { menu_ = items; }

    void remove() override {
        if (!shown_) {
            return;
        }
        NOTIFYICONDATAW data = base();
        ::Shell_NotifyIconW(NIM_DELETE, &data);
        shown_ = false;
    }

    void notify(const Notification& notification) {
        if (!shown_) {
            return;
        }
        if (balloon_ != nullptr) {
            ::DestroyIcon(balloon_);
            balloon_ = nullptr;
        }
        if (notification.image) {
            balloon_ = iconFromImage(*notification.image);
        } else if (notification.imagePath) {
            balloon_ = iconFromFile(toWide(*notification.imagePath), kBalloonImageSide);
        }
        NOTIFYICONDATAW data = base();
        data.uFlags          = NIF_INFO;
        copyInto(data.szInfoTitle, toWide(notification.title));
        copyInto(data.szInfo, toWide(notification.body));
        // No sound: a track changing is not an event to be chimed at.
        data.dwInfoFlags = NIIF_USER | NIIF_NOSOUND;
        if (balloon_ != nullptr) {
            data.dwInfoFlags |= NIIF_LARGE_ICON;
            data.hBalloonIcon = balloon_;
        }
        ::Shell_NotifyIconW(NIM_MODIFY, &data);
    }

private:
    NOTIFYICONDATAW base() const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd   = hwnd_;
        data.uID    = kIconId;
        return data;
    }

    void releaseIcon() {
        if (icon_ != nullptr && !shared_) {
            ::DestroyIcon(icon_);
        }
        icon_ = nullptr;
    }

    bool add() {
        NOTIFYICONDATAW data  = base();
        data.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = kCallbackMessage;
        data.hIcon            = icon_;
        copyInto(data.szTip, tip_.empty() ? std::wstring(L"XPCog") : tip_);
        if (!::Shell_NotifyIconW(NIM_ADD, &data)) {
            return false;
        }
        // Version 4 is what makes the callback carry NIN_SELECT and
        // WM_CONTEXTMENU, with the keyboard counted as well as the mouse.
        data.uVersion = NOTIFYICON_VERSION_4;
        ::Shell_NotifyIconW(NIM_SETVERSION, &data);
        return true;
    }

    void showMenu() {
        HMENU menu = ::CreatePopupMenu();
        if (menu == nullptr) {
            return;
        }
        for (const TrayMenuItem& item : menu_) {
            if (item.separator) {
                ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                continue;
            }
            const UINT flags = MF_STRING | (item.enabled ? 0U : static_cast<UINT>(MF_GRAYED));
            ::AppendMenuW(menu, flags, static_cast<UINT_PTR>(item.id), toWide(item.label).c_str());
        }

        POINT at{};
        ::GetCursorPos(&at);
        // Both of these are the documented dance: without the first the menu
        // does not close when something else is clicked, and the posted
        // message afterwards is what lets it go the second time.
        ::SetForegroundWindow(hwnd_);
        const UINT align =
            ::GetSystemMetrics(SM_MENUDROPALIGNMENT) != 0 ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
        const int chosen = static_cast<int>(::TrackPopupMenuEx(
            menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | align, at.x,
            at.y, hwnd_, nullptr));
        ::PostMessageW(hwnd_, WM_NULL, 0, 0);
        ::DestroyMenu(menu);

        if (chosen != 0) {
            publishOnUiThread(menuItemActivated, chosen);
        }
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                                reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        if (auto* self =
                reinterpret_cast<WindowsTrayIcon*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
            return self->handle(hwnd, message, wParam, lParam);
        }
        return ::DefWindowProcW(hwnd, message, wParam, lParam);
    }

    LRESULT handle(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == kCallbackMessage) {
            switch (LOWORD(lParam)) {
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    publishOnUiThread(activated);
                    return 0;
                case WM_CONTEXTMENU:
                    showMenu();
                    return 0;
                default:
                    return 0;
            }
        }
        if (message == taskbarCreated_ && taskbarCreated_ != 0) {
            shown_ = add();
            return 0;
        }
        return ::DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND  hwnd_           = nullptr;
    HICON icon_           = nullptr;
    /// icon_ is the system's and not this object's to destroy.
    bool  shared_         = false;
    HICON balloon_        = nullptr;
    UINT  taskbarCreated_ = 0;
    bool  shown_          = false;

    std::wstring              tip_;
    std::vector<TrayMenuItem> menu_;
};

class TrayNotifier final : public Notifier {
public:
    bool isAvailable() const override { return g_tray != nullptr && g_tray->isAvailable(); }

    void show(const Notification& notification) override {
        if (g_tray != nullptr) {
            g_tray->notify(notification);
        }
    }
};

}  // namespace

std::unique_ptr<TrayIcon> TrayIcon::create(Dispatcher dispatch) {
    return std::make_unique<WindowsTrayIcon>(std::move(dispatch));
}

std::unique_ptr<Notifier> Notifier::create(Dispatcher) { return std::make_unique<TrayNotifier>(); }

}  // namespace xpcog::platform
