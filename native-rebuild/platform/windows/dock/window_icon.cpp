#include "platform/windows/dock/window_icon.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <new>
#include <utility>

namespace lume::platform::windows {
namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT IconMessageTimeoutMs = 30;
constexpr UINT MaxIconSide = 1024;

struct ComApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    bool ready() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

struct WindowIdentity {
    DWORD thread = 0;
    DWORD process = 0;

    bool Matches(HWND window) const {
        DWORD actualProcess = 0;
        return GetWindowThreadProcessId(window, &actualProcess) == thread && actualProcess == process;
    }
};

std::shared_ptr<const WidgetBitmap> ConvertIcon(IWICImagingFactory* factory, HICON icon) {
    ComPtr<IWICBitmap> source;
    UINT width = 0, height = 0;
    if (FAILED(factory->CreateBitmapFromHICON(icon, source.GetAddressOf())) ||
        FAILED(source->GetSize(&width, &height)) ||
        !width || !height || width > MaxIconSide || height > MaxIconSide) return {};

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return {};

    auto bitmap = std::make_shared<WidgetBitmap>();
    bitmap->width = width;
    bitmap->height = height;
    bitmap->pixels.resize(static_cast<std::size_t>(width) * height);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, width * height * 4,
            reinterpret_cast<BYTE*>(bitmap->pixels.data())))) return {};

    bool visible = false;
    for (const auto color : bitmap->pixels) {
        const auto alpha = color >> 24;
        if ((color & 255) > alpha || ((color >> 8) & 255) > alpha ||
            ((color >> 16) & 255) > alpha) return {};
        visible = visible || alpha != 0;
    }
    return visible ? std::move(bitmap) : nullptr;
}

std::optional<WindowIcon> CopyWindowIcon(IWICImagingFactory* factory, HICON borrowed) {
    if (!borrowed) return {};
    OwnedWindowIcon icon(CopyIcon(borrowed));
    if (!icon.get()) return {};
    auto bitmap = ConvertIcon(factory, icon.get());
    if (!bitmap) return {};
    return WindowIcon{std::move(icon), std::move(bitmap)};
}

}  // namespace

OwnedWindowIcon::~OwnedWindowIcon() {
    if (icon_) DestroyIcon(icon_);
}

OwnedWindowIcon::OwnedWindowIcon(OwnedWindowIcon&& other) noexcept
    : icon_(std::exchange(other.icon_, nullptr)) {}

OwnedWindowIcon& OwnedWindowIcon::operator=(OwnedWindowIcon&& other) noexcept {
    if (this != &other) {
        if (icon_) DestroyIcon(icon_);
        icon_ = std::exchange(other.icon_, nullptr);
    }
    return *this;
}

std::optional<WindowIcon> ReadWindowIcon(HWND window) {
    WindowIdentity identity;
    identity.thread = GetWindowThreadProcessId(window, &identity.process);
    // SendMessageTimeout cannot bound a synchronous call to our own thread.
    if (!identity.thread || identity.thread == GetCurrentThreadId() || !identity.process) return {};

    try {
        ComApartment apartment;
        ComPtr<IWICImagingFactory> factory;
        if (!apartment.ready() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())))) return {};

        const UINT dpi = GetDpiForWindow(window);
        constexpr UINT flags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
        auto fetch = [&](WPARAM kind, DWORD_PTR& value) {
            return identity.Matches(window) &&
                SendMessageTimeoutW(window, WM_GETICON, kind, dpi ? dpi : 96,
                    flags, IconMessageTimeoutMs, &value) &&
                identity.Matches(window);
        };
        // Prefer icons explicitly associated with this window. SMALL2 may
        // synthesize a system icon, so only use it after registered artwork.
        for (const auto kind : {ICON_SMALL, ICON_BIG}) {
            DWORD_PTR value = 0;
            if (!fetch(kind, value)) return {};
            if (auto icon = CopyWindowIcon(factory.Get(), reinterpret_cast<HICON>(value))) {
                return identity.Matches(window) ? std::move(icon) : std::nullopt;
            }
        }
        // A standard window may inherit its icon from its registered class.
        for (const auto index : {GCLP_HICONSM, GCLP_HICON}) {
            if (!identity.Matches(window)) return {};
            auto value = GetClassLongPtrW(window, index);
            if (auto icon = CopyWindowIcon(factory.Get(), reinterpret_cast<HICON>(value))) {
                return identity.Matches(window) ? std::move(icon) : std::nullopt;
            }
        }
        DWORD_PTR value = 0;
        if (!fetch(ICON_SMALL2, value)) return {};
        auto icon = CopyWindowIcon(factory.Get(), reinterpret_cast<HICON>(value));
        return identity.Matches(window) ? std::move(icon) : std::nullopt;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

}  // namespace lume::platform::windows
