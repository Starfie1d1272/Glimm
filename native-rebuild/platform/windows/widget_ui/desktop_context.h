#pragma once
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/shell_surface.h"
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <utility>
#include <vector>

namespace lume::platform::windows::desktop_context {
struct DesktopContext {
    HWND foreground = nullptr;
    bool foreignForeground = false;
    bool allDisplays = false;
    bool exclusive = false;
    std::vector<RECT> fullscreen;
    // Cached with the foreground policy, independently of fullscreen hiding.
    // Used only to suspend invisible desktop content, never to hide overlays.
    RECT foregroundBounds{};
    // Visible nonforeground fullscreen (e.g. a projector on another monitor).
    // Separate from foreground coverage: never globally pause desktop workers.
    std::vector<RECT> passiveFullscreen;
    std::uint64_t revision = 0;
};
inline bool Covers(const RECT& window, const RECT& monitor) {
    return window.left <= monitor.left && window.top <= monitor.top &&
           window.right >= monitor.right && window.bottom >= monitor.bottom;
}
inline bool Intersects(const RECT& a, const RECT& b) {
    RECT overlap{}; return IntersectRect(&overlap, &a, &b) != FALSE;
}
inline bool ShellDesktop(HWND window, DWORD pid, DWORD shell) {
    if (!shell || pid != shell) return false;
    wchar_t name[64]{}; GetClassNameW(window, name, 64);
    return !wcscmp(name, L"Progman") || !wcscmp(name, L"WorkerW");
}
inline bool ShellDesktop(HWND window) {
    DWORD pid = 0, shell = 0;
    GetWindowThreadProcessId(window, &pid); GetWindowThreadProcessId(GetShellWindow(), &shell);
    return ShellDesktop(window,pid,shell);
}
using shell_surface::ShellSurface;
inline bool ExclusiveNotificationState(QUERY_USER_NOTIFICATION_STATE state) {
    return state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
}
inline bool ForegroundCoversMonitor(const RECT& bounds, const RECT& monitor, bool maximized, DWORD style,
                                   QUERY_USER_NOTIFICATION_STATE notification) {
    // Changing taskbar/work-area visibility can give an ordinary maximized
    // window the full monitor rectangle for a few frames. Chromium custom
    // frames may retain THICKFRAME without CAPTION, so account for both.
    // A borderless/POPUP fullscreen can also report IsZoomed: its geometry,
    // and genuine exclusive/presentation state, must continue to protect.
    const bool ordinaryFrame = !(style & WS_POPUP) &&
        ((style & WS_THICKFRAME) || (style & WS_CAPTION) == WS_CAPTION);
    return Covers(bounds, monitor) &&
        (!maximized || !ordinaryFrame || ExclusiveNotificationState(notification));
}
inline bool ForegroundCanOccludeContent(DWORD exStyle) {
    return !(exStyle & (WS_EX_LAYERED | WS_EX_TRANSPARENT));
}
// Keep geometry and notification-state decisions together. Clearing only the
// monitor list for a taskbar thumbnail would let stale QUNS fullscreen state
// immediately turn that same shell foreground into global suppression.
inline void ApplyForegroundProtection(DesktopContext& result, bool shellForeground, QUERY_USER_NOTIFICATION_STATE state) {
    result.exclusive = false;
    result.allDisplays = false;
    if (shellForeground) {
        result.fullscreen.clear();
        result.foreignForeground = false;
        result.foregroundBounds = {};
        return;
    }
    if (ExclusiveNotificationState(state)) {
        result.exclusive = true;
        result.allDisplays = result.fullscreen.empty();
    }
}
// A fullscreen presentation is still visible when a small window overlaps
// it. Only a higher surface occupying at least half the display supersedes
// the projector. This avoids edge seams, helper HWNDs and small dialogs
// accidentally exposing both bars over the presentation.
struct VisibleSurface {
    RECT bounds{};
    bool fullscreenEligible=false;
    bool maximized=false;
    DWORD style=0;
};
inline bool MeaningfulCoverage(const RECT& bounds,const RECT& display) {
    RECT overlap{};
    if(!IntersectRect(&overlap,&bounds,&display))return false;
    const auto width=static_cast<long long>(overlap.right)-overlap.left;
    const auto height=static_cast<long long>(overlap.bottom)-overlap.top;
    const auto area=(static_cast<long long>(display.right)-display.left)*
                    (static_cast<long long>(display.bottom)-display.top);
    return width>2 && height>2 && width*height >= (area+1)/2;
}
inline void InspectVisibleSurface(const VisibleSurface& surface,std::vector<RECT>& unresolved,
                                  std::vector<RECT>& result) {
    const bool borderless=(surface.style&WS_POPUP)||
        (!(surface.style&WS_THICKFRAME)&&(surface.style&WS_CAPTION)!=WS_CAPTION);
    unresolved.erase(std::remove_if(unresolved.begin(),unresolved.end(),[&](const RECT& display){
        if(!MeaningfulCoverage(surface.bounds,display))return false;
        if(surface.fullscreenEligible && borderless &&
            ForegroundCoversMonitor(surface.bounds,display,surface.maximized,surface.style,QUNS_ACCEPTS_NOTIFICATIONS))
            result.push_back(display);
        return true;
    }),unresolved.end());
}
inline std::vector<RECT> VisibleFullscreen(const std::vector<VisibleSurface>& ordered,
                                          std::vector<RECT> displays) {
    std::vector<RECT> result;
    for(const auto& surface:ordered){
        InspectVisibleSurface(surface,displays,result);
        if(displays.empty())break;
    }
    return result;
}
inline std::vector<RECT> MonitorBounds() {
    std::vector<RECT> displays;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        auto& result = *reinterpret_cast<std::vector<RECT>*>(data);
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(monitor, &info)) result.push_back(info.rcMonitor);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&displays));
    return displays;
}
inline std::vector<RECT> CapturePassiveFullscreen(HWND foreground, const std::vector<RECT>& foregroundDisplays,
                                                   std::vector<RECT> displays) {
    struct Scan {
        HWND foreground;
        DWORD self;
        DWORD shell;
        std::vector<RECT> displays;
        std::vector<RECT> result;
    } scan{foreground, GetCurrentProcessId(), 0, std::move(displays), {}};
    GetWindowThreadProcessId(GetShellWindow(), &scan.shell);
    // Foreground geometry already has its own policy (including exclusive
    // modes and explicit summons). Only inspect the remaining monitors.
    scan.displays.erase(std::remove_if(scan.displays.begin(),scan.displays.end(),[&](const RECT& d){
        return std::any_of(foregroundDisplays.begin(),foregroundDisplays.end(),
            [&](const RECT& existing){return EqualRect(&d,&existing)!=FALSE;});
    }),scan.displays.end());
    if(scan.displays.empty())return {};
    EnumWindows([](HWND hwnd,LPARAM data)->BOOL {
        auto& scan=*reinterpret_cast<Scan*>(data);
        if(!IsWindowVisible(hwnd)||IsIconic(hwnd))return TRUE;
        RECT bounds{};
        // Cheap geometry rejects most unrelated windows and tiny helpers
        // before class, process and DWM queries.
        if(!GetWindowRect(hwnd,&bounds)||
            !std::any_of(scan.displays.begin(),scan.displays.end(),[&](const RECT& d){return MeaningfulCoverage(bounds,d);}))return TRUE;
        DWORD pid=0;GetWindowThreadProcessId(hwnd,&pid);
        if(!pid)return TRUE;
        const bool desktop=ShellDesktop(hwnd,pid,scan.shell);
        const bool own=pid==scan.self;
        // Ignore Glimm overlay families, not its normal manager window. A
        // raised shell desktop occludes older fullscreen apps.
        if(own&&(GetPropW(hwnd,lume::window_ids::LayerRoleProp)||
            GetPropW(hwnd,lume::window_ids::GlassSurfaceOwnerProp)||
            GetPropW(hwnd,lume::window_ids::DesktopCompanionOwnerProp)))return TRUE;
        const auto ex=static_cast<DWORD>(GetWindowLongPtrW(hwnd,GWL_EXSTYLE));
        if(!desktop&&!ForegroundCanOccludeContent(ex))return TRUE;
        DWORD cloaked=0;
        if(SUCCEEDED(DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&cloaked,sizeof(cloaked)))&&cloaked)return TRUE;
        RECT frame{};
        if(SUCCEEDED(DwmGetWindowAttribute(hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame)))&&!IsRectEmpty(&frame))bounds=frame;
        const bool covers=std::any_of(scan.displays.begin(),scan.displays.end(),[&](const RECT& d){return Covers(bounds,d);});
        const DWORD style=static_cast<DWORD>(GetWindowLongPtrW(hwnd,GWL_STYLE));
        // Ignore small notification/tool overlays, but allow a bona fide
        // monitor-sized NOACTIVATE/TOOLWINDOW projector.
        if(!desktop&&hwnd!=scan.foreground&&!covers&&(ex&(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE)))return TRUE;
        const bool shell=desktop||((covers||hwnd==scan.foreground)&&ShellSurface(hwnd));
        if(shell&&!desktop&&hwnd!=scan.foreground)return TRUE;
        const VisibleSurface surface{bounds,hwnd!=scan.foreground&&covers&&!own&&!shell,IsZoomed(hwnd)!=FALSE,style};
        InspectVisibleSurface(surface,scan.displays,scan.result);
        return scan.displays.empty()?FALSE:TRUE;
    },reinterpret_cast<LPARAM>(&scan));
    return scan.result;
}

inline DesktopContext Capture(HWND foreground) {
    DesktopContext result;
    result.foreground = foreground;
    auto displays = MonitorBounds();
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (FAILED(SHQueryUserNotificationState(&state))) state = QUNS_ACCEPTS_NOTIFICATIONS;
    DWORD pid = 0; GetWindowThreadProcessId(foreground, &pid);
    const bool application = foreground && IsWindowVisible(foreground) && !IsIconic(foreground) &&
        pid && pid != GetCurrentProcessId() && !ShellDesktop(foreground);
    result.foreignForeground = application;
    if (application) {
        RECT bounds{};
        DWORD cloaked = 0;
        const bool hidden = SUCCEEDED(DwmGetWindowAttribute(foreground, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
        if (!hidden && (SUCCEEDED(DwmGetWindowAttribute(foreground, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) ||
                        GetWindowRect(foreground, &bounds))) {
            const auto exStyle = GetWindowLongPtrW(foreground, GWL_EXSTYLE);
            if (ForegroundCanOccludeContent(static_cast<DWORD>(exStyle))) result.foregroundBounds = bounds;
            const bool maximized = IsZoomed(foreground) != FALSE;
            const auto style = static_cast<DWORD>(GetWindowLongPtrW(foreground, GWL_STYLE));
            for (const auto& display : displays)
                if (ForegroundCoversMonitor(bounds, display, maximized, style, state)) result.fullscreen.push_back(display);
        }
    }
    bool shellForeground = ShellDesktop(foreground) || ShellDesktop(GetAncestor(foreground, GA_ROOT));
    // Avoid opening the foreground process on ordinary windowed-app refreshes.
    if (!shellForeground && (!result.fullscreen.empty() || ExclusiveNotificationState(state)))
        shellForeground = ShellSurface(foreground);
    ApplyForegroundProtection(result, shellForeground, state);
    if (!result.allDisplays)
        result.passiveFullscreen = CapturePassiveFullscreen(foreground, result.fullscreen, std::move(displays));
    return result;
}

class Observation {
public:
    template<typename Reader>
    const DesktopContext& Read(HWND foreground, const RECT& bounds, ULONGLONG now, Reader&& read) {
        // Coalesce synchronous window-family/show bursts, not entire timer
        // periods. A changed foreground or frame always needs a fresh sample.
        constexpr ULONGLONG MaxReuseMs = 16;
        if (valid_ && current_.foreground == foreground && EqualRect(&bounds_, &bounds) &&
            now - observedAt_ < MaxReuseMs) return current_;
        const auto revision = current_.revision + 1;
        current_ = read(foreground);
        current_.revision = revision;
        observedAt_ = now;
        bounds_ = bounds;
        valid_ = true;
        return current_;
    }
    void Invalidate() { valid_ = false; }

private:
    DesktopContext current_;
    RECT bounds_{};
    ULONGLONG observedAt_ = 0;
    bool valid_ = false;
};

// The shell watcher and its windows share this observation on the UI thread.
// Do not publish a reference to mutable observation storage to callers.
inline thread_local Observation observation;
inline DesktopContext Read() {
    const HWND foreground = GetForegroundWindow();
    RECT bounds{};
    if (foreground) GetWindowRect(foreground, &bounds);
    return observation.Read(foreground, bounds, GetTickCount64(), &Capture);
}
inline void Invalidate() { observation.Invalidate(); }

} // namespace lume::platform::windows::desktop_context
