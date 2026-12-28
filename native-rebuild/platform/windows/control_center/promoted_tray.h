#pragma once
#include "platform/windows/widget_ui/widget_canvas.h"
#include <memory>
#include <string>
#include <vector>

namespace lume::platform::windows::control_center {
struct PromotedTrayIcon {
    // Registry key and full registered identity, not a display label or index.
    std::wstring id,name;
    std::shared_ptr<const WidgetBitmap> artwork;
    bool operator==(const PromotedTrayIcon& other)const {
        return id==other.id&&name==other.name&&(artwork==other.artwork||(artwork&&other.artwork&&
            artwork->width==other.artwork->width&&artwork->height==other.artwork->height&&artwork->pixels==other.artwork->pixels));
    }
};
struct PromotedTraySnapshot {
    std::vector<PromotedTrayIcon> icons;
    bool revealNative=false;
};
// Native Explorer remains the notification owner. Only visible-window demand
// activates the bridge; one bounded worker at a time, no user preference writes.
class PromotedTrayBridge final {
public:
    PromotedTrayBridge();
    ~PromotedTrayBridge();
    PromotedTrayBridge(const PromotedTrayBridge&)=delete;
    PromotedTrayBridge& operator=(const PromotedTrayBridge&)=delete;
    PromotedTraySnapshot Poll(bool active);
    bool Activate(const std::wstring& id,bool contextMenu);
    void CancelActivation();
private:
    struct State;
    std::shared_ptr<State> state_;
};
}
