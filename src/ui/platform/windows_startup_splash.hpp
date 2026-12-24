#pragma once

#include <windows.h>
#include <algorithm>
#include <cstddef>

namespace mb2::desktop {

// Draw the executable's multi-resolution icon in a non-activating window.
// The portable launcher and the installed application share this artwork.
class WindowsStartupSplash {
public:
    explicit WindowsStartupSplash(HINSTANCE image, bool show = true)
    {
        POINT point{};
        GetCursorPos(&point);
        MONITORINFO screen{};
        screen.cbSize = sizeof(screen);
        if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY), &screen)) return;
        const auto& rect = screen.rcWork;
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                                 L"STATIC", L"MegaBasterd2", WS_POPUP, rect.left, rect.top, 1, 1,
                                 nullptr, nullptr, image, nullptr);
        if (!window_) return;
        const int size = std::clamp(MulDiv(188, static_cast<int>(GetDpiForWindow(window_)), 96), 128, 256);
        const auto icon = static_cast<HICON>(LoadImageW(image, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0));
        if (!icon) return;
        BITMAPINFO dib{};
        dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        dib.bmiHeader.biWidth = size;
        dib.bmiHeader.biHeight = -size;
        dib.bmiHeader.biPlanes = 1;
        dib.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        const auto dc = CreateCompatibleDC(nullptr);
        const auto bitmap = CreateDIBSection(dc, &dib, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dc && bitmap && bits) {
            const auto previous = SelectObject(dc, bitmap);
            ZeroMemory(bits, static_cast<std::size_t>(size) * size * 4);
            POINT pt{(rect.left + rect.right - size) / 2, (rect.top + rect.bottom - size) / 2};
            POINT source{};
            SIZE dimensions{size, size};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            drawn_ = DrawIconEx(dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL) &&
                UpdateLayeredWindow(window_, nullptr, &pt, &dimensions, dc, &source, 0, &blend, ULW_ALPHA);
            SelectObject(dc, previous);
        }
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        DestroyIcon(icon);
        if (drawn_ && show) {
            ShowWindow(window_, SW_SHOWNOACTIVATE);
            UpdateWindow(window_);
        }
    }

    WindowsStartupSplash(const WindowsStartupSplash&) = delete;
    WindowsStartupSplash& operator=(const WindowsStartupSplash&) = delete;

    ~WindowsStartupSplash() { close(); }

    void close()
    {
        if (window_) DestroyWindow(window_);
        window_ = nullptr;
    }

    HWND handle() const { return window_; }
    bool drawn() const { return drawn_; }

private:
    HWND window_ = nullptr;
    bool drawn_ = false;
};

} // namespace mb2::desktop
