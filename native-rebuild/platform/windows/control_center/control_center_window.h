#pragma once
#include "core/dock/dock_model.h"
#include "platform/windows/menu_bar/top_status_bar.h"
#include <windows.h>
#include <memory>
#include <functional>

namespace lume::platform::windows {
namespace control_center { class PanelWorker; }
// Lume's own control center, opened from the Dock's right end so Wi-Fi,
// Bluetooth, hotspot, airplane mode, volume, output and brightness stay
// reachable while the taskbar is hidden. Native Direct2D/DirectWrite UI.
// Bluetooth discovery uses a separate worker so Wi-Fi stays responsive.
class ControlCenterWindow final {
  public:
    // The panel follows the Dock's material: Lume liquid or frosted glass,
    // or an opaque dark panel for "none".
    enum class Material { Liquid, Frosted, None, Acrylic };
    ControlCenterWindow();
    explicit ControlCenterWindow(std::shared_ptr<control_center::PanelWorker> worker, std::function<bool(HWND,const wchar_t*)> openSettings = {},
                                 std::shared_ptr<control_center::PanelWorker> bluetoothWorker = {});
    ~ControlCenterWindow();
    ControlCenterWindow(const ControlCenterWindow &) = delete;
    ControlCenterWindow &operator=(const ControlCenterWindow &) = delete;
    // anchor: the control center icon on screen. Opens above it, or closes
    // when already open. A click that just closed the panel does not reopen it.
    bool Toggle(HINSTANCE instance, HWND owner, RECT anchor, Material material = Material::Liquid,
                dock::Edge edge = dock::Edge::Bottom);
    // Read one system snapshot asynchronously into a hidden lightweight HWND.
    // No browser/canvas/material is created and no hidden polling is retained.
    bool Prewarm(HINSTANCE instance, HWND owner, Material material = Material::Liquid);
    // Feed the optional status bar from this panel's existing asynchronous
    // snapshot; the bar never owns a second control backend.
    TopStatusLabels RefreshStatus(HINSTANCE instance, HWND owner, Material material);
    void Close();
    bool IsOpen() const noexcept;
    HWND Handle() const noexcept;
    static void SetEnglish(bool english);
  private:
    bool Create(HINSTANCE instance, HWND owner, RECT anchor, Material material, bool show, dock::Edge edge = dock::Edge::Bottom);
    struct Impl;
    std::shared_ptr<Impl> impl_;
    std::shared_ptr<control_center::PanelWorker> worker_;
    std::shared_ptr<control_center::PanelWorker> bluetoothWorker_;
    std::function<bool(HWND,const wchar_t*)> openSettings_;
    ULONGLONG lastStatusRead_ = 0, statusReadStarted_ = 0;
};
}  // namespace lume::platform::windows
