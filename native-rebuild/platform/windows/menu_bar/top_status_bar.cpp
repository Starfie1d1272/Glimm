// AppBar lifecycle, per-display fullscreen suppression and visible-only
// status refresh adapted from Lume Desktop v1.2.0 (AGPL-3.0).
#include "platform/windows/menu_bar/top_status_bar.h"
#include "platform/windows/dock/dock_appbar.h"
#include "platform/windows/widget_ui/window_layer_policy.h"
#include "platform/windows/widget_ui/windows_theme.h"
#include "platform/windows/widget_ui/island_layout_registry.h"
#include <optional>
#include <windowsx.h>
#include <imm.h>
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <array>
#include <utility>

namespace lume::platform::windows {
namespace {
constexpr wchar_t ClassName[] = L"GlimmTopStatusBar";
constexpr UINT_PTR StatusTimer = 1;
constexpr UINT Reposition = WM_APP + 0x41;
int Px(int dip, UINT dpi) { return MulDiv(dip, dpi ? dpi : 96, 96); }
bool SameDisplay(const DisplayMonitor& a, const DisplayMonitor& b) {
    return a.device == b.device && a.identity == b.identity && EqualRect(&a.bounds, &b.bounds);
}
std::wstring LanguageBadge() {
    // Read the external foreground thread's layout, not this UI thread's
    // active profile. The native switcher remains responsible for switching.
    const auto target = GetForegroundWindow();
    DWORD process = 0;
    const auto thread = GetWindowThreadProcessId(target, &process);
    if (!thread || process == GetCurrentProcessId()) return {};
    const auto language = LOWORD(reinterpret_cast<UINT_PTR>(GetKeyboardLayout(thread)));
    if (PRIMARYLANGID(language)==LANG_CHINESE) {
        // Same read-only, bounded native mode observation as Lume v1.2.0.
        GUITHREADINFO info{sizeof(info)};
        HWND editor=target;
        if (GetGUIThreadInfo(thread,&info) && info.hwndFocus && GetAncestor(info.hwndFocus,GA_ROOT)==target)
            editor=info.hwndFocus;
        const auto ime=ImmGetDefaultIMEWnd(editor);
        DWORD_PTR open=0,mode=0;
        constexpr UINT flags=SMTO_BLOCK|SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT;
        if (ime && SendMessageTimeoutW(ime,WM_IME_CONTROL,0x0005,0,flags,8,&open)) {
            if (!open) return L"英";
            if (SendMessageTimeoutW(ime,WM_IME_CONTROL,0x0001,0,flags,8,&mode))
                return (mode&IME_CMODE_NATIVE)?L"中":L"英";
        }
        return L"ZH";
    }
    wchar_t result[16]{};
    if (!language || !GetLocaleInfoW(MAKELCID(language, SORT_DEFAULT), LOCALE_SISO639LANGNAME, result, ARRAYSIZE(result)))
        return {};
    CharUpperBuffW(result, static_cast<DWORD>(wcslen(result)));
    return result;
}
std::wstring ClockLabel() {
    SYSTEMTIME now{}; GetLocalTime(&now);
    wchar_t date[64]{}, time[64]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &now, L"M/d ddd", date, ARRAYSIZE(date), nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &now, nullptr, time, ARRAYSIZE(time));
    return std::wstring(date) + L"  " + time;
}
}
struct TopStatusBar::Impl {
    struct Bar {
        Impl* parent;
        DisplayMonitor monitor;
        HWND window = nullptr;
        DockAppBar appBar;
        bool hidden = true, queued = false;
        RECT bounds{};
        COLORREF background=RGB(32,33,36),foreground=RGB(255,255,255);
        void UpdateTheme() {
            const auto theme=WindowsTheme();
            const auto color=[](std::uint32_t value) { return RGB((value>>16)&255,(value>>8)&255,value&255); };
            HIGHCONTRASTW contrast{sizeof(contrast)};
            const bool highContrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) &&
                (contrast.dwFlags&HCF_HIGHCONTRASTON);
            background=highContrast?GetSysColor(COLOR_WINDOW):color(theme.background);
            foreground=highContrast?GetSysColor(COLOR_WINDOWTEXT):color(theme.foreground);
            SetLayeredWindowAttributes(window,0,theme.transparency&&!highContrast?242:255,LWA_ALPHA);
            InvalidateRect(window,nullptr,FALSE);
        }
        using Cell = std::pair<Action,RECT>;
        std::array<Cell,4> candidates{},hits{};
        std::array<std::wstring,4> texts{};
        std::optional<Action> pressed;
        bool regionReady=false;
        HFONT Font() const {
            return CreateFontW(-Px(12,Dpi()),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        }
        bool Region(const RECT& actual) {
            auto next=candidates;
            for (auto& cell:next) {
                RECT screen=cell.second;
                OffsetRect(&screen,actual.left,actual.top);
                for (const auto& island:island_layout::rectangles)
                    if (window_layer::Intersects(screen,island.second)) { cell.second={};break; }
            }
            bool same=regionReady;
            for (std::size_t i=0;i<next.size()&&same;++i)
                same=next[i].first==hits[i].first&&EqualRect(&next[i].second,&hits[i].second);
            if (same) return true;
            const auto region=CreateRectRgn(0,0,0,0);
            if (!region) return RegionFailed();
            for (const auto& cell:next) {
                if (IsRectEmpty(&cell.second)) continue;
                const auto piece=CreateRectRgnIndirect(&cell.second);
                const bool combined=piece&&CombineRgn(region,region,piece,RGN_OR)!=ERROR;
                if (piece) DeleteObject(piece);
                if (!combined) { DeleteObject(region); return RegionFailed(); }
            }
            // The window region contains controls only. Blank space is
            // genuinely pass-through, including the Island's expanded area.
            if (!SetWindowRgn(window,region,TRUE)) { DeleteObject(region);return RegionFailed(); }
            hits=next;regionReady=true;pressed.reset();
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        bool RegionFailed() {
            regionReady=false;pressed.reset();
            ShowWindow(window,SW_HIDE);return false;
        }
        bool Layout(const RECT& actual) {
            const auto dc=GetDC(window);
            if (!dc) return RegionFailed();
            const auto font=Font();
            const auto old=font?SelectObject(dc,font):nullptr;
            auto summary=parent->labels.network;
            for (const auto* value:{&parent->labels.volume,&parent->labels.battery})
                if (!value->empty()) { if (!summary.empty()) summary+=L"  ";summary+=*value; }
            if (summary.empty()) summary=L"⚙";
            texts={parent->clock,parent->input.empty()?L"⋯":parent->input,L"⌃",summary};
            constexpr std::array<Action,4> actions{Action::Clock,Action::Input,Action::Tray,Action::Controls};
            const LONG width=actual.right-actual.left,height=actual.bottom-actual.top;
            LONG right=width-Px(8,Dpi());
            const LONG leftLimit=width/2;
            for (std::size_t i=0;i<texts.size();++i) {
                SIZE extent{};GetTextExtentPoint32W(dc,texts[i].c_str(),static_cast<int>(texts[i].size()),&extent);
                const LONG minimumRemaining=Px(static_cast<int>(texts.size()-i-1)*28,Dpi());
                const LONG left=std::max(leftLimit+minimumRemaining,right-extent.cx-Px(14,Dpi()));
                candidates[i]={actions[i],{}};
                if (left>=right||right-left<Px(22,Dpi())) continue;
                candidates[i].second={left,0,right,height};right=left;
            }
            if (old) SelectObject(dc,old);
            if (font) DeleteObject(font);
            ReleaseDC(window,dc);
            if (!Region(actual)) return false;
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        explicit Bar(Impl* owner, DisplayMonitor screen): parent(owner), monitor(std::move(screen)) {}
        ~Bar() { appBar.Reset(); if (window) DestroyWindow(window); }
        UINT Dpi() const { return GetDpiForWindow(window); }
        void QueuePosition() {
            if (!queued) queued = PostMessageW(window, Reposition, 0, 0) != FALSE;
        }
        bool Position() {
            queued = false;
            const int height = Px(28, Dpi());
            RECT next = motherScreen();
            next.bottom = next.top + height;
            if (parent->reserve && parent->effects && !hidden) {
                if (const auto reserved = appBar.Reserve(window, monitor.bounds, dock::Edge::Top, height, height))
                    next = *reserved;
                // Keep an accessible overlay while the shell is unavailable.
                // The visible timer retries the reservation.
            } else appBar.Reset();
            if (!EqualRect(&next,&bounds) || !regionReady) {
                if (!SetWindowPos(window,HWND_TOPMOST,next.left,next.top,next.right-next.left,
                    next.bottom-next.top,SWP_NOACTIVATE|SWP_NOOWNERZORDER)) return RegionFailed();
                if (!Layout(next)) return false;
                bounds=next;
            }
            if (appBar.Registered()) appBar.LayoutPresented();
            return true;
        }
        RECT motherScreen() const {
            if (!parent->effects && !IsRectEmpty(&monitor.work)) return monitor.work;
            MONITORINFO info{sizeof(info)};
            const POINT reference{monitor.bounds.left+1, monitor.bounds.top+1};
            RECT result=monitor.bounds;
            if (GetMonitorInfoW(MonitorFromPoint(reference,MONITOR_DEFAULTTONULL),&info)) {
                result.left=info.rcWork.left; result.right=info.rcWork.right;
                result.top=info.rcWork.top;
            }
            return result;
        }
        void Paint() {
            PAINTSTRUCT ps{}; const auto dc=BeginPaint(window,&ps);
            if (!dc) return;
            RECT client{}; GetClientRect(window,&client);
            auto bg=CreateSolidBrush(background);
            FillRect(dc,&client,bg); DeleteObject(bg);
            const auto font=Font();
            const auto old=font?SelectObject(dc,font):nullptr;
            SetTextColor(dc,foreground); SetBkMode(dc,TRANSPARENT);
            for (std::size_t i=0;i<hits.size();++i) {
                auto area=hits[i].second;
                if (!IsRectEmpty(&area)) DrawTextW(dc,texts[i].c_str(),static_cast<int>(texts[i].size()),&area,
                    DT_SINGLELINE|DT_VCENTER|DT_CENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
            }
            if (old) SelectObject(dc,old);
            if (font) DeleteObject(font);
            EndPaint(window,&ps);
        }
        void Press(POINT point) {
            pressed.reset();
            for (const auto& entry:hits) if (PtInRect(&entry.second,point)) {
                pressed=entry.first;
                TRACKMOUSEEVENT leave{sizeof(leave),TME_LEAVE,window,0};TrackMouseEvent(&leave);
                break;
            }
        }
        void Click(POINT point) {
            const auto action=std::exchange(pressed,std::nullopt);
            if (!action) return;
            for (const auto& entry:hits) if (entry.first==*action && PtInRect(&entry.second,point)) {
                RECT anchor=entry.second;
                MapWindowPoints(window,nullptr,reinterpret_cast<POINT*>(&anchor),2);
                if (parent->activate) parent->activate(entry.first,window,anchor);
                return;
            }
        }
        static LRESULT CALLBACK Procedure(HWND window,UINT message,WPARAM w,LPARAM l) {
            auto* self=reinterpret_cast<Bar*>(GetWindowLongPtrW(window,GWLP_USERDATA));
            if (message==WM_NCCREATE) {
                self=static_cast<Bar*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
                self->window=window;
                SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
            }
            if (!self) return DefWindowProcW(window,message,w,l);
            static const UINT taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
            if (taskbarCreated && message==taskbarCreated) {
                self->appBar.Reset();self->QueuePosition();return 0;
            }
            switch (message) {
            case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
            case WM_ERASEBKGND:return 1;
            case WM_PAINT:self->Paint();return 0;
            case WM_LBUTTONDOWN:self->Press({GET_X_LPARAM(l),GET_Y_LPARAM(l)});return 0;
            case WM_MOUSELEAVE:case WM_CANCELMODE:case WM_CAPTURECHANGED:self->pressed.reset();return 0;
            case WM_LBUTTONUP:self->Click({GET_X_LPARAM(l),GET_Y_LPARAM(l)});return 0;
            case WM_TIMER:if (w==StatusTimer) self->parent->ReadStatus();return 0;
            case WM_DPICHANGED:case WM_DISPLAYCHANGE:self->QueuePosition();return 0;
            case WM_SETTINGCHANGE:self->QueuePosition();self->UpdateTheme();return 0;
            case WM_THEMECHANGED:case WM_SYSCOLORCHANGE:case WM_DWMCOLORIZATIONCOLORCHANGED:self->UpdateTheme();return 0;
            case Reposition:
                if (!self->hidden) {
                    if (self->Position()) ShowWindow(self->window,SW_SHOWNOACTIVATE);
                    else self->appBar.Reset();
                }
                return 0;
            case DockAppBar::Notification:
                if (w==ABN_POSCHANGED) self->QueuePosition();
                return 0;
            case WM_NCDESTROY:
                self->window=nullptr;
                SetWindowLongPtrW(window,GWLP_USERDATA,0);
                break;
            }
            return DefWindowProcW(window,message,w,l);
        }
    };
    std::vector<std::unique_ptr<Bar>> bars;
    bool reserve=false,effects=false;
    Activate activate; Status status;
    HWND timer=nullptr;
    TopStatusLabels labels;
    std::wstring clock,input;
    void Stop() {
        if (timer) KillTimer(timer,StatusTimer);
        timer=nullptr;
        island_layout::changed={};
        bars.clear();
    }
    void ReadStatus() {
        if (!timer) return;
        auto next=labels;
        try { if (status) next=status(timer); } catch (...) {}
        auto nextClock=ClockLabel(); auto nextInput=LanguageBadge();
        if (nextInput.empty()) nextInput=input;
        if (!(next==labels) || nextClock!=clock || nextInput!=input) {
            labels=std::move(next); clock=std::move(nextClock);input=std::move(nextInput);
            for (const auto& bar:bars) if (!bar->hidden && !bar->Layout(bar->bounds)) bar->QueuePosition();
        }
        for (const auto& bar:bars) if (!bar->hidden && (!IsWindowVisible(bar->window) ||
            (reserve && effects && !bar->appBar.Registered()))) bar->QueuePosition();
    }
    void Observe(const window_layer::Context& context) {
        HWND visible=nullptr;
        for (const auto& bar:bars) {
            // Reuse the shell's existing foreground observer; no second hook.
            const bool hide=context.allDisplays ||
                (context.foreignForeground && window_layer::configuredGame && window_layer::configuredGame(context.foreground)) ||
                std::any_of(context.fullscreen.begin(),context.fullscreen.end(),[&](const RECT& display){
                    return window_layer::Intersects(display,bar->monitor.bounds);
                });
            if (hide!=bar->hidden) {
                bar->hidden=hide;
                if (hide) { bar->pressed.reset();ShowWindow(bar->window,SW_HIDE);bar->appBar.Reset(); }
                else if (bar->Position()) ShowWindow(bar->window,SW_SHOWNOACTIVATE);
            }
            if (!hide && !visible) visible=bar->window;
        }
        if (visible!=timer) {
            if (timer) KillTimer(timer,StatusTimer);
            timer=visible;
            if (timer) { SetTimer(timer,StatusTimer,1000,nullptr); ReadStatus(); }
        }
    }
    bool Apply(HINSTANCE instance,const std::vector<DisplayMonitor>& screens,bool useReserve,bool systemEffects,
               Activate a, Status s) {
        bool same=bars.size()==screens.size();
        for (std::size_t i=0;same && i<screens.size();++i) same=bars[i]->window && IsWindow(bars[i]->window) && SameDisplay(bars[i]->monitor,screens[i]);
        activate=std::move(a);status=std::move(s);
        if (same && reserve==useReserve && effects==systemEffects && !bars.empty()) return true;
        Stop();reserve=useReserve;effects=systemEffects;
        if (screens.empty()) return false;
        WNDCLASSEXW wc{sizeof(wc)};wc.hInstance=instance;wc.lpfnWndProc=Bar::Procedure;
        wc.lpszClassName=ClassName;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if (!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        for (const auto& screen:screens) {
            auto bar=std::make_unique<Bar>(this,screen);
            if (!CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_LAYERED,ClassName,L"Glimm",
                WS_POPUP,screen.bounds.left,screen.bounds.top,1,1,nullptr,nullptr,instance,bar.get())) {
                Stop();return false;
            }
            bar->UpdateTheme();
            desktop_peek::SetExcluded(bar->window,true);
            bars.push_back(std::move(bar));
        }
        island_layout::changed=[this] {
            for (const auto& bar:bars) if (!bar->hidden && !IsRectEmpty(&bar->bounds))
                if (!bar->Region(bar->bounds)) bar->QueuePosition();
        };
        Observe(window_layer::ReadContext());
        return true;
    }
};
TopStatusBar::TopStatusBar():impl_(std::make_unique<Impl>()){}
TopStatusBar::~TopStatusBar(){Stop();}
bool TopStatusBar::Apply(HINSTANCE instance,const std::vector<DisplayMonitor>& screens,bool reserve,bool effects,
                         Activate a,Status s){return impl_->Apply(instance,screens,reserve,effects,std::move(a),std::move(s));}
void TopStatusBar::Observe(const window_layer::Context& context){impl_->Observe(context);}
void TopStatusBar::Stop(){impl_->Stop();}
bool TopStatusBar::Running() const{return !impl_->bars.empty();}
bool TopStatusBar::Owns(HWND window) const {
    return window && std::any_of(impl_->bars.begin(),impl_->bars.end(),[&](const auto& bar){return bar->window==window;});
}
}
