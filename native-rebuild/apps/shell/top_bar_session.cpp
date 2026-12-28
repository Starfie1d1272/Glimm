#include "apps/shell/top_bar_session.h"
#include "platform/windows/control_center/system_status_monitor.h"
#include <shellapi.h>
#include <algorithm>
#include <utility>

namespace lume::shell {
using namespace platform::windows;
namespace {
constexpr wchar_t ObserverClass[] = L"GlimmTopBarSession";
constexpr UINT ObserveMessage = WM_APP + 1;
}
TopBarSession::TopBarSession(HINSTANCE instance, bool verification, Ports ports)
    : instance_(instance), verification_(verification), ports_(std::move(ports)) {}
TopBarSession::~TopBarSession() { Stop(); }

bool TopBarSession::CreateObserver() {
    if (observer_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance_;
    wc.lpfnWndProc = Procedure;
    wc.lpszClassName = ObserverClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    observer_ = CreateWindowExW(0, ObserverClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance_, this);
    return observer_ != nullptr;
}
bool TopBarSession::Configure(Preferences preferences, const std::vector<DisplayMonitor>& inventory) {
    preferences_ = preferences;
    if (!preferences.enabled) { Stop(); return true; }
    if (inventory.empty() || !CreateObserver()) { Stop(); return false; }
    std::vector<DisplayMonitor> displays;
    if (preferences.allDisplays) displays = inventory;
    else {
        const auto primary = std::find_if(inventory.begin(), inventory.end(), [](const auto& screen){return screen.primary;});
        displays.push_back(primary == inventory.end() ? inventory.front() : *primary);
    }
    if (bar_.Matches(displays,preferences.reserve,!verification_)) return true;
    // An old queued observation must not hide newly created bars. Apply
    // samples the live desktop after constructing the new display set.
    pending_.reset();
    const auto panel = ports_.panelWindow ? ports_.panelWindow() : nullptr;
    if (panel && bar_.Owns(GetWindow(panel,GW_OWNER)) && ports_.closePanel) ports_.closePanel();
    if (!bar_.Apply(instance_, displays, preferences.reserve, !verification_,
        [this](Action action, HWND owner, RECT anchor){Activate(action,owner,anchor);},
        [this](HWND){return ReadStatus();},
        [this](bool active){return tray_.Poll(active&&!verification_);},
        [this](const std::wstring& id,bool context){return !verification_&&tray_.Activate(id,context);})) {
        Stop();
        return false;
    }
    return true;
}
void TopBarSession::Observe(const window_layer::Context& next) {
    if (!observer_ || !bar_.Running()) return;
    const bool queued = pending_.has_value();
    pending_ = next;
    if (!queued && !PostMessageW(observer_, ObserveMessage, 0, 0)) pending_.reset();
}
LRESULT CALLBACK TopBarSession::Procedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<TopBarSession*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TopBarSession*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
    }
    if (self && message == ObserveMessage) {
        if (self->pending_) {
            auto snapshot = std::move(*self->pending_);
            self->pending_.reset();
            self->bar_.Observe(snapshot);
            const auto panel = self->ports_.panelWindow ? self->ports_.panelWindow() : nullptr;
            const auto owner = panel ? GetWindow(panel,GW_OWNER) : nullptr;
            if (owner && self->bar_.Owns(owner) && !IsWindowVisible(owner) && self->ports_.closePanel)
                self->ports_.closePanel();
        }
        return 0;
    }
    return DefWindowProcW(hwnd,message,w,l);
}
void TopBarSession::Stop() {
    pending_.reset();
    // Preserve the shared-panel dismissal on disabling the current bar.
    if (bar_.Running() && ports_.closePanel) ports_.closePanel();
    if (bar_.Running()) bar_.Stop();
    if (observer_) { DestroyWindow(observer_); observer_ = nullptr; }
}
bool TopBarSession::Running() const { return bar_.Running(); }
bool TopBarSession::CoversControls(const DisplayMonitor& monitor) const {return bar_.Covers(monitor,Action::Controls);}
unsigned TopBarSession::DedupCoverage(const DisplayMonitor& monitor) const {
    if (!preferences_.autoDedup) return 0;
    unsigned coverage = 0;
    if (CoversControls(monitor)) coverage |= Controls;
    if (bar_.Covers(monitor,Action::Tray)) coverage |= Tray;
    return coverage;
}
void TopBarSession::CancelTrayActivation() { tray_.CancelActivation(); }
void TopBarSession::Activate(Action action, HWND owner, RECT anchor) {
    if (action==Action::Controls || action==Action::NativeTray || action==Action::Tray) {
        if (action!=Action::Controls) CancelTrayActivation();
        if (ports_.activateSharedSurface) ports_.activateSharedSurface(action,owner,anchor);
        return;
    }
    if (verification_) return;
    const wchar_t* page=L"ms-settings:dateandtime";
    if(action==Action::Input)page=L"ms-settings:regionlanguage";
    if(action==Action::Network)page=L"ms-settings:network-status";
    if(action==Action::Volume)page=L"ms-settings:sound";
    if(action==Action::Battery)page=L"ms-settings:powersleep";
    ShellExecuteW(owner,L"open",page,nullptr,nullptr,SW_SHOWNORMAL);
}
TopStatusLabels TopBarSession::ReadStatus() const {
    TopStatusLabels labels;
    if (verification_) return labels;
    const auto status = control_center::SharedSystemStatus()->Poll(!ports_.panelOpen || !ports_.panelOpen());
    labels.ethernet = status.ethernet;
    labels.wifiConnected = status.wifiConnected;
    labels.networkAvailable = status.ethernet || status.wifiConnected || status.wifi.available || status.wifi.on;
    labels.audioAvailable = status.audioAvailable;
    labels.muted = status.muted;
    labels.volume = std::clamp(status.volume,0,100);
    labels.batteryAvailable = status.batteryAvailable;
    labels.charging = status.charging;
    labels.batteryPercent = std::clamp(status.battery,0,100);
    return labels;
}
} // namespace lume::shell
