#pragma once
#include "platform/windows/display_monitors.h"
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lume::platform::windows {
namespace window_layer { struct Context; }
struct TopStatusLabels {
    std::wstring network, volume, battery;
    bool operator==(const TopStatusLabels& other) const {
        return network == other.network && volume == other.volume && battery == other.battery;
    }
};
// The shell owns the control center, tray and monitor policy. This is only
// the optional per-display presentation and AppBar lifetime.
class TopStatusBar final {
public:
    enum class Action { Controls, Tray, Input, Clock };
    using Activate = std::function<void(Action, HWND, RECT)>;
    using Status = std::function<TopStatusLabels(HWND)>;
    TopStatusBar();
    ~TopStatusBar();
    bool Apply(HINSTANCE, const std::vector<DisplayMonitor>&, bool reserve, bool systemEffects,
               Activate, Status);
    void Observe(const window_layer::Context&);
    void Stop();
    bool Running() const;
    bool Owns(HWND) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
