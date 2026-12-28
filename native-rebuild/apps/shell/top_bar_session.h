#pragma once
#include "platform/windows/menu_bar/top_status_bar.h"
#include "platform/windows/widget_ui/desktop_context.h"
#include <optional>

namespace lume::shell {
// Owns the optional top-bar presentation, display projection, observation
// queue and native tray demand. The compatibility preference transaction
// and shared panel interactions belong to its caller.
class TopBarSession final {
public:
    using Action = platform::windows::TopStatusBar::Action;
    struct Preferences {
        bool enabled = false;
        bool reserve = false;
        bool allDisplays = false;
        bool autoDedup = false;
    };
    struct Ports {
        platform::windows::TopStatusBar::Activate activateSharedSurface;
        std::function<bool()> panelOpen;
        std::function<HWND()> panelWindow;
        std::function<void()> closePanel;
    };
    enum Coverage : unsigned { Controls = 1, Tray = 2 };

    TopBarSession(HINSTANCE, bool verification, Ports);
    ~TopBarSession();
    TopBarSession(const TopBarSession&) = delete;
    TopBarSession& operator=(const TopBarSession&) = delete;
    bool Configure(Preferences, const std::vector<platform::windows::DisplayMonitor>&);
    void Observe(const platform::windows::window_layer::Context&);
    void Stop();
    bool Running() const;
    bool CoversControls(const platform::windows::DisplayMonitor&) const;
    unsigned DedupCoverage(const platform::windows::DisplayMonitor&) const;
    void CancelTrayActivation();

private:
    bool CreateObserver();
    static LRESULT CALLBACK Procedure(HWND, UINT, WPARAM, LPARAM);
    void Activate(Action, HWND, RECT);
    platform::windows::TopStatusLabels ReadStatus() const;

    HINSTANCE instance_;
    bool verification_;
    Ports ports_;
    Preferences preferences_;
    HWND observer_ = nullptr;
    std::optional<platform::windows::window_layer::Context> pending_;
    platform::windows::control_center::PromotedTrayBridge tray_;
    platform::windows::TopStatusBar bar_;
};
} // namespace lume::shell
