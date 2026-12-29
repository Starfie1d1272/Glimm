#pragma once

#include "platform/windows/widget_ui/widget_canvas.h"
#include <windows.h>
#include <memory>
#include <optional>

namespace lume::platform::windows {

// Owns only a private copy of a window icon, never the borrowed HWND/class handle.
class OwnedWindowIcon {
public:
    explicit OwnedWindowIcon(HICON icon = nullptr) noexcept : icon_(icon) {}
    ~OwnedWindowIcon();
    OwnedWindowIcon(const OwnedWindowIcon&) = delete;
    OwnedWindowIcon& operator=(const OwnedWindowIcon&) = delete;
    OwnedWindowIcon(OwnedWindowIcon&&) noexcept;
    OwnedWindowIcon& operator=(OwnedWindowIcon&&) noexcept;

    HICON get() const noexcept { return icon_; }

private:
    HICON icon_ = nullptr;
};

struct WindowIcon {
    OwnedWindowIcon icon;
    std::shared_ptr<const WidgetBitmap> bitmap;
};

// Call off the UI thread. A hung window, reused handle, bad icon or empty
// artwork yields no result. Pixels are top-down premultiplied BGRA.
std::optional<WindowIcon> ReadWindowIcon(HWND window);

}  // namespace lume::platform::windows
