#pragma once
#include "platform/windows/display_monitors.h"
#include "platform/windows/control_center/promoted_tray.h"
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lume::platform::windows {
namespace window_layer { struct Context; }
struct TopStatusLabels {
    bool networkAvailable=false, wifiConnected=false, ethernet=false;
    bool audioAvailable=false, muted=false, batteryAvailable=false, charging=false;
    int volume=0, batteryPercent=0;
    bool operator==(const TopStatusLabels& other) const {
        return networkAvailable==other.networkAvailable && wifiConnected==other.wifiConnected && ethernet==other.ethernet &&
            audioAvailable==other.audioAvailable && muted==other.muted && volume==other.volume &&
            batteryAvailable==other.batteryAvailable && charging==other.charging && batteryPercent==other.batteryPercent;
    }
};
// The shell owns the control center, tray and monitor policy. This is only
// the optional per-display presentation and AppBar lifetime.
class TopStatusBar final {
public:
    enum class Action { Controls, Tray, Input, Clock, Network, Volume, Battery, PromotedTray, NativeTray };
    using Activate = std::function<void(Action, HWND, RECT)>;
    using Status = std::function<TopStatusLabels(HWND)>;
    using TrayStatus=std::function<control_center::PromotedTraySnapshot(bool)>;
    using TrayActivate=std::function<bool(const std::wstring&,bool)>;
    TopStatusBar();
    ~TopStatusBar();
    bool Apply(HINSTANCE, const std::vector<DisplayMonitor>&, bool reserve, bool systemEffects,
               Activate, Status, TrayStatus={}, TrayActivate={});
    bool Matches(const std::vector<DisplayMonitor>&, bool reserve, bool systemEffects) const;
    void Observe(const window_layer::Context&);
    void Stop();
    bool Running() const;
    bool Owns(HWND) const;
    bool Covers(const DisplayMonitor&, Action) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
