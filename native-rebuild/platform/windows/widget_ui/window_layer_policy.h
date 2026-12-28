#pragma once
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/widget_ui/desktop_context.h"
#include "platform/windows/widget_ui/desktop_peek.h"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lume::platform::windows::window_layer {
enum class Kind { Desktop, Popup, Editor, ExplicitTool, Island, DockPreview, Dock };
inline bool TransientPopup(Kind kind) { return kind == Kind::Popup || kind == Kind::DockPreview; }
using Context = desktop_context::DesktopContext;
using desktop_context::Covers;
using desktop_context::Intersects;

// Global budget for desktop surfaces, set on the watcher's UI thread.
inline thread_local bool balancedIdle=false;
inline thread_local bool balancedPolicyIdle=false;
inline thread_local std::function<bool(const Context&)> balancedPolicy;
inline thread_local std::function<bool(HWND)> configuredGame;
inline thread_local bool fullscreenProtection=true;
inline bool PassiveFullscreenOn(const RECT& bounds,const Context& state) {
    return std::any_of(state.passiveFullscreen.begin(),state.passiveFullscreen.end(),
        [&](const RECT& display){return Intersects(bounds,display);});
}
inline bool ForegroundFullscreenOn(const RECT& bounds, const Context& state) {
    return std::any_of(state.fullscreen.begin(), state.fullscreen.end(),
        [&](const RECT& display) { return Intersects(bounds, display); });
}
inline bool ToolbarFullscreenOn(const RECT& bounds, const Context& state) {
    return PassiveFullscreenOn(bounds, state) || ForegroundFullscreenOn(bounds, state);
}
inline bool DisplayProtected(const RECT& bounds, const Context& state, bool hideFullscreen) {
    return state.allDisplays || ((hideFullscreen || state.exclusive) && ForegroundFullscreenOn(bounds, state));
}
inline bool Protected(const RECT& bounds, const Context& state, bool hideFullscreen = true) {
    return fullscreenProtection && DisplayProtected(bounds, state, hideFullscreen);
}
inline thread_local Context context;
inline thread_local bool enabled = false, applying = false;
inline thread_local std::function<void(HWND, Kind, bool)> observer;
inline thread_local std::function<HWND()> applicationCeiling;
inline thread_local std::function<bool()> desktopForeground;
// Injection seam for isolated tests; production uses the shared desktop observation.
inline thread_local std::function<Context()> contextReader;
inline Context ReadContext() {
    return contextReader ? desktop_context::WithRevision(contextReader()) : desktop_context::Read();
}
enum class DockSummon { None, Normal, Fullscreen };
struct Entry {
    Kind kind; HWND owner; bool wanted; bool suppressed; bool pending = false;
    bool aboveApplications = false, hideFullscreen = true;
    bool contentOccluded = false;
    DockSummon dockSummon = DockSummon::None;
    HWND summonedFullscreen = nullptr;
    HWND previewForeground = nullptr;
};
inline thread_local std::unordered_map<HWND, Entry> windows;
inline const Entry* SurfacePolicy(const Entry& entry) {
    const Entry* current=&entry;
    for(unsigned depth=0;depth<8;++depth) {
        if(current->kind==Kind::Island || (current->kind==Kind::Dock && !current->owner))return current;
        const auto parent=windows.find(current->owner);
        if(parent==windows.end())break;
        current=&parent->second;
    }
    return nullptr;
}
inline bool Overlay(const Entry& entry) {
    const auto* policy = SurfacePolicy(entry);
    return policy && (policy->kind == Kind::Dock || policy->aboveApplications);
}
inline bool Suppressed(HWND window) {
    return window && GetPropW(window, lume::window_ids::LayerSuppressedProp) != nullptr;
}
inline bool Registered(HWND window) {
    return window && GetPropW(window, lume::window_ids::LayerRoleProp) != nullptr;
}
inline bool ResidentDesktop(const Entry& entry) {
    return !entry.owner && (entry.kind == Kind::Desktop || (entry.kind == Kind::Island && !Overlay(entry)));
}
inline bool WantsDesktop(HWND window) {
    const auto found = windows.find(window);
    return found != windows.end() && (ResidentDesktop(found->second) || found->second.kind == Kind::Dock) && found->second.wanted;
}
// Explicit lifecycle hiding (for example a suspended clock) differs from
// Explorer minimizing/hiding a still-enabled resident surface during Win+D.
inline void WantHidden(HWND window) {
    const auto found = windows.find(window);
    if (found == windows.end()) return;
    found->second.wanted = false;
}
inline void RestoreDesktop(HWND window) {
    const auto found = windows.find(window);
    if (found == windows.end() || !ResidentDesktop(found->second) || !found->second.wanted ||
        found->second.suppressed || Suppressed(window) || !desktopForeground || !desktopForeground() ||
        (!IsIconic(window) && IsWindowVisible(window))) return;
    // Restore without activation. The module's restack handler immediately
    // places it inside its desktop band, under the same application ceiling.
    // No topmost transition is needed to undo Show Desktop minimization.
    ShowWindow(window, SW_SHOWNOACTIVATE);
}
inline bool DesktopFamily(HWND window) {
    const auto role=reinterpret_cast<ULONG_PTR>(GetPropW(window,lume::window_ids::LayerRoleProp));
    return role==static_cast<ULONG_PTR>(Kind::Desktop)+1 || role==static_cast<ULONG_PTR>(Kind::Popup)+1 ||
        role==static_cast<ULONG_PTR>(Kind::Dock)+1 || role==static_cast<ULONG_PTR>(Kind::Island)+1 || role==static_cast<ULONG_PTR>(Kind::DockPreview)+1;
}
struct SuppressionFacts {
    RECT bounds{};
    bool ownerAvailable = true;
    bool dockFamily = false;
    bool configuredGame = false;
    bool balancedIdle = false;
    bool protectFullscreen = true;
    bool hideFullscreen = true;
};

// Pure visibility decision. The caller observes HWND ownership/geometry and
// applies the result in the existing root-then-child order.
inline bool ShouldSuppress(const Entry& entry, const Context& state, const SuppressionFacts& facts) {
    if (entry.kind == Kind::DockPreview && entry.wanted && entry.previewForeground != state.foreground) return true;
    if (!facts.ownerAvailable) return true;
    if (facts.dockFamily) {
        // Children follow their toolbar root even across a DPI seam.
        if (entry.owner) return false;
        if (state.allDisplays || facts.configuredGame) return true;
        // A passive projector cannot be overridden by an unrelated foreground HWND.
        if (PassiveFullscreenOn(facts.bounds, state)) return true;
        return ForegroundFullscreenOn(facts.bounds, state) && (state.exclusive ||
            entry.dockSummon != DockSummon::Fullscreen || entry.summonedFullscreen != state.foreground);
    }
    return (facts.balancedIdle && entry.kind != Kind::Editor) ||
        (facts.protectFullscreen && DisplayProtected(facts.bounds, state, facts.hideFullscreen));
}
inline bool Blocked(HWND window, const Entry& entry, const Context& state, const RECT* proposed = nullptr) {
    if (!enabled || entry.kind == Kind::ExplicitTool) return false;
    SuppressionFacts facts;
    facts.ownerAvailable = !entry.owner || (IsWindow(entry.owner) && !Suppressed(entry.owner) &&
        (!TransientPopup(entry.kind) || IsWindowVisible(entry.owner)));
    const auto* policy = SurfacePolicy(entry);
    facts.dockFamily = policy && policy->kind == Kind::Dock;
    facts.balancedIdle = balancedIdle;
    facts.protectFullscreen = fullscreenProtection;
    facts.hideFullscreen = !policy || policy->hideFullscreen;
    if (facts.ownerAvailable && !(facts.dockFamily && entry.owner)) {
        if (proposed) facts.bounds = *proposed;
        else GetWindowRect(window, &facts.bounds);
        if (!facts.dockFamily && IsRectEmpty(&facts.bounds) && entry.owner) GetWindowRect(entry.owner, &facts.bounds);
        if (facts.dockFamily && !state.allDisplays && state.foreignForeground && configuredGame)
            facts.configuredGame = configuredGame(state.foreground);
    }
    return ShouldSuppress(entry, state, facts);
}
inline void HideCompanions(HWND owner) {
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        const HWND parent = reinterpret_cast<HWND>(data);
        if (GetPropW(window, lume::window_ids::GlassSurfaceOwnerProp) == parent) {
            // The material worker owns this HWND and checks the owner's current
            // suppression flag before every show; never wait on that thread here.
            PostMessageW(window, lume::window_ids::GlassRestackMessage, 0, 0);
            ShowWindowAsync(window, SW_HIDE);
        } else if (GetPropW(window, lume::window_ids::DesktopCompanionOwnerProp) == parent) {
            ShowWindowAsync(window, SW_HIDE);
        } else if (GetPropW(window, lume::window_ids::DockShellMenuOwnerProp) == parent) {
            PostMessageW(window, WM_CANCELMODE, 0, 0);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(owner));
}
inline UINT RestackMessage() { static const UINT value = RegisterWindowMessageW(L"Lume.DesktopLevel.v1"); return value; }
inline UINT PolicyMessage() { static const UINT value = RegisterWindowMessageW(L"Lume.DisplayPolicy.v1"); return value; }
inline UINT ContentVisibilityMessage() { static const UINT value = RegisterWindowMessageW(L"Lume.ContentVisibility.v1"); return value; }
inline bool ContentOccluded(HWND window, const Context& snapshot) {
    if (!enabled || !snapshot.foreignForeground || IsRectEmpty(&snapshot.foregroundBounds)) return false;
    const auto found = windows.find(window);
    if (found == windows.end()) return false;
    const Entry* entry=&found->second;
    for(unsigned depth=0;entry->owner&&depth<8;++depth) {
        const auto owner=windows.find(entry->owner);if(owner==windows.end())return false;entry=&owner->second;
    }
    if(!ResidentDesktop(*entry))return false;
    RECT bounds{};
    return GetWindowRect(window, &bounds) && !IsRectEmpty(&bounds) && Covers(snapshot.foregroundBounds, bounds);
}
inline bool ContentOccluded(HWND window) { return ContentOccluded(window, context); }
inline bool ContentVisible(HWND window) {
    return window && IsWindowVisible(window) && !IsIconic(window) && !Suppressed(window) && !ContentOccluded(window);
}
inline void Apply(HWND window, const Context& snapshot) {
    const auto found = windows.find(window); if (found == windows.end() || !IsWindow(window)) return;
    const bool occluded = ContentOccluded(window, snapshot);
    if (found->second.contentOccluded != occluded) {
        found->second.contentOccluded = occluded;
        if(occluded)SetPropW(window,lume::window_ids::ContentOccludedProp,reinterpret_cast<HANDLE>(1));
        else RemovePropW(window,lume::window_ids::ContentOccludedProp);
        PostMessageW(window, ContentVisibilityMessage(), 0, 0);
        // Only on coverage transitions. Wake worker-owned material HWNDs
        // without restacking, hiding or waiting for their message threads.
        EnumWindows([](HWND surface,LPARAM owner)->BOOL {
            if(GetPropW(surface,lume::window_ids::GlassSurfaceOwnerProp)==reinterpret_cast<HWND>(owner))
                PostMessageW(surface,ContentVisibilityMessage(),0,0);
            return TRUE;
        },reinterpret_cast<LPARAM>(window));
    }
    if (found->second.kind == Kind::Dock && !found->second.owner &&
        found->second.dockSummon == DockSummon::Fullscreen &&
        (found->second.summonedFullscreen != snapshot.foreground || snapshot.fullscreen.empty() || snapshot.exclusive || snapshot.allDisplays)) {
        found->second.dockSummon = DockSummon::None;
        found->second.summonedFullscreen = nullptr;
    }
    const Entry previous = found->second;
    const bool blocked = Blocked(window, previous, snapshot);
    if (blocked == previous.suppressed && !(Suppressed(window) && !blocked) &&
        !(blocked && IsWindowVisible(window))) return;
    found->second.suppressed = blocked;
    const bool wasApplying = applying; applying = true;
    if (blocked) {
        SetPropW(window, lume::window_ids::LayerSuppressedProp, reinterpret_cast<HANDLE>(1));
        if (TransientPopup(previous.kind)) {
            found->second.wanted = false;
        }
        if (TransientPopup(previous.kind) || previous.kind == Kind::Desktop || previous.kind == Kind::Dock || previous.kind == Kind::Island)
            SendMessageW(window, WM_CANCELMODE, 0, 0);
        if (GetCapture() == window) ReleaseCapture();
        if (IsWindow(window)) ShowWindow(window, SW_HIDE);
        HideCompanions(window);
    } else {
        RemovePropW(window, lume::window_ids::LayerSuppressedProp);
        if (previous.wanted && previous.kind != Kind::Dock) {
            // Reappear at the bottom first. The module's normal placement code
            // repairs its band, without a one-frame jump over an application.
            const HWND ceiling = applicationCeiling ? applicationCeiling() : nullptr;
            SetWindowPos(window, Overlay(previous)?HWND_TOPMOST:
                previous.kind == Kind::Editor && ceiling ? ceiling : HWND_BOTTOM, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
            PostMessageW(window, RestackMessage(), 0, 0);
        }
    }
    // Only the Dock controller may show or reorder the pair. Notify it on
    // both transitions so it can retire/recreate the asynchronous glass.
    if (previous.kind == Kind::Dock && !previous.owner)
        PostMessageW(window, RestackMessage(), 0, 0);
    applying = wasApplying;
    if (observer) observer(window, previous.kind, blocked);
}
inline void Apply(HWND window) { Apply(window, context); }
inline void Update(Context next) {
    context = next;
    std::vector<HWND> roots, children;
    for (const auto& pair : windows) (pair.second.owner ? children : roots).push_back(pair.first);
    // Share one observation inside this synchronous watcher pass, not across
    // separate show, summon or configuration decisions.
    for (const auto window : roots) Apply(window, next);
    for (const auto window : children) Apply(window, next);
}
inline void Refresh() {
    if (!enabled) return;
    auto next = ReadContext();
    balancedPolicyIdle=balancedPolicy && balancedPolicy(next);
    balancedIdle=fullscreenProtection && balancedPolicyIdle;
    Update(std::move(next));
}
inline void WantVisible(HWND window) {
    const auto i=windows.find(window);if(i==windows.end())return;
    i->second.wanted=true;
    if(enabled)context=ReadContext();
    Apply(window);
}
inline void Start(bool protectFullscreen = true) {
    fullscreenProtection = protectFullscreen;
    enabled = true;
    Refresh();
}
inline void Stop() {
    enabled = false;
    fullscreenProtection = true;
    configuredGame={}; balancedPolicy={}; balancedIdle=false; balancedPolicyIdle=false; Update({}); observer = {}; desktopForeground = {};
}
inline LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (message == RestackMessage()) RestoreDesktop(window);
    if(message==PolicyMessage()) {
        const auto i=windows.find(window);if(i!=windows.end())i->second.pending=false;
        if(enabled)context=ReadContext();Apply(window);return 0;
    }
    if (message == WM_NCDESTROY) {
        windows.erase(window); RemovePropW(window, lume::window_ids::LayerSuppressedProp);
        RemovePropW(window,lume::window_ids::ContentOccludedProp);
        desktop_peek::Forget(window);
        RemovePropW(window, lume::window_ids::LayerRoleProp); RemoveWindowSubclass(window, Procedure, id);
        return DefSubclassProc(window, message, w, l);
    }
    if (message == WM_WINDOWPOSCHANGING && l) {
        auto* position = reinterpret_cast<WINDOWPOS*>(l);
        auto found = windows.find(window);
        if (found != windows.end() && !applying) {
            if (position->flags & SWP_HIDEWINDOW) {
                const bool desktopTransition = found->second.kind == Kind::Dock || (ResidentDesktop(found->second) &&
                    (IsIconic(window) || (desktopForeground && desktopForeground())));
                if (!desktopTransition) found->second.wanted = false;
            }
            if (position->flags & SWP_SHOWWINDOW) {
                found->second.wanted = true;
                if (enabled) context = ReadContext();
            }
            RECT proposed{};GetWindowRect(window,&proposed);
            const LONG width=proposed.right-proposed.left,height=proposed.bottom-proposed.top;
            if(!(position->flags&SWP_NOMOVE)){proposed.left=position->x;proposed.top=position->y;proposed.right=proposed.left+width;proposed.bottom=proposed.top+height;}
            if(!(position->flags&SWP_NOSIZE)){proposed.right=proposed.left+position->cx;proposed.bottom=proposed.top+position->cy;}
            if (Blocked(window, found->second, context,&proposed)) {
                // The Dock preview needs Apply's WM_CANCELMODE to release
                // thumbnails when an in-progress placement is suppressed.
                if(found->second.kind==Kind::Popup)found->second.wanted=false;
                SetPropW(window, lume::window_ids::LayerSuppressedProp, reinterpret_cast<HANDLE>(1));
                position->flags = (position->flags & ~SWP_SHOWWINDOW) | SWP_HIDEWINDOW | SWP_NOACTIVATE;
                if(!found->second.pending)found->second.pending=PostMessageW(window,PolicyMessage(),0,0)!=FALSE;
            } else if((position->flags&SWP_SHOWWINDOW) && (found->second.suppressed || Suppressed(window))) {
                // A deliberate show can follow its owner's restoration before
                // the queued family refresh. Clear the old policy state now;
                // otherwise a later protection event may skip hiding this popup.
                found->second.suppressed=false;
                RemovePropW(window,lume::window_ids::LayerSuppressedProp);
            }
            // The Win32 owner relationship enforces relative order, but a
            // hidden owned HWND need not acquire its owner's topmost band on
            // show. Promote only Dock-family transient surfaces in the same
            // policy that permits the root toolbar to be displayed.
            const auto* family = SurfacePolicy(found->second);
            if ((position->flags & SWP_SHOWWINDOW) && TransientPopup(found->second.kind) &&
                family && family->kind == Kind::Dock &&
                (GetWindowLongPtrW(found->second.owner, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
                position->hwndInsertAfter = HWND_TOPMOST;
                position->flags = (position->flags & ~SWP_NOZORDER) | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
            }
            if (found->second.kind != Kind::ExplicitTool &&
                !Overlay(found->second) && !(position->flags & SWP_NOZORDER) &&
                position->hwndInsertAfter == HWND_TOPMOST) {
                const HWND ceiling = applicationCeiling ? applicationCeiling() : nullptr;
                position->hwndInsertAfter = found->second.kind == Kind::Popup && ceiling ? ceiling : HWND_NOTOPMOST;
                position->flags |= SWP_NOACTIVATE | SWP_NOOWNERZORDER;
            }
            if(enabled && found->second.kind==Kind::Popup && !Overlay(found->second) && context.foreignForeground &&
               ((position->flags&SWP_SHOWWINDOW)||!(position->flags&SWP_NOZORDER)) && applicationCeiling) {
                if(const HWND ceiling=applicationCeiling()){
                    position->hwndInsertAfter=ceiling;position->flags&=~SWP_NOZORDER;
                    position->flags|=SWP_NOACTIVATE|SWP_NOOWNERZORDER;
                }
            }
        }
    }
    return DefSubclassProc(window, message, w, l);
}
inline bool Register(HWND window, Kind kind, HWND owner = nullptr, bool aboveApplications = false, bool hideFullscreen = true) {
    if (!window || GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()) return false;
    if (windows.count(window)) return true;
    if (!SetWindowSubclass(window, Procedure, 0x4c5952, 0)) return false;
    const auto inserted=windows.emplace(window, Entry{kind,owner,IsWindowVisible(window)!=FALSE,false,false,
        kind==Kind::Island&&aboveApplications,hideFullscreen});
    SetPropW(window, lume::window_ids::LayerRoleProp, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(kind) + 1));
    // Aero Peek previews another application by fading ordinary windows. The
    // Dock, widgets and their display companions remain part of the desktop,
    // including an island the user keeps above apps. Editors and transient
    // popups retain normal preview behavior; the manager is never registered
    // as a desktop surface. Fullscreen suppression still hides these HWNDs.
    if (kind == Kind::Desktop || kind == Kind::Dock || kind == Kind::Island) desktop_peek::SetExcluded(window, true);
    if (kind != Kind::ExplicitTool && !Overlay(inserted.first->second) && (GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST))
        SetWindowPos(window,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
    if (enabled) { context = ReadContext(); Apply(window); }
    return true;
}
inline void ConfigureIsland(HWND window,bool aboveApplications,bool hideFullscreen) {
    const auto found=windows.find(window);
    if(found==windows.end()||found->second.kind!=Kind::Island)return;
    found->second.aboveApplications=aboveApplications;found->second.hideFullscreen=hideFullscreen;
    if(enabled){context=ReadContext();Apply(window);}
}
inline void BindDockPreview(HWND window) {
    const auto found = windows.find(window);
    if (found != windows.end() && found->second.kind == Kind::DockPreview)
        found->second.previewForeground = enabled ? context.foreground : nullptr;
}
} // namespace lume::platform::windows::window_layer
