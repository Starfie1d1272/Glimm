// AppBar lifecycle, per-display fullscreen suppression and visible-only
// status refresh adapted from Lume Desktop v1.2.0 (AGPL-3.0).
#include "platform/windows/menu_bar/top_status_bar.h"
#include "platform/windows/dock/dock_appbar.h"
#include "platform/windows/widget_ui/window_layer_policy.h"
#include "platform/windows/widget_ui/windows_theme.h"
#include "platform/windows/widget_ui/island_layout_registry.h"
#include "platform/windows/widget_ui/layered_surface.h"
#include <cmath>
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
std::wstring LanguageBadge(HWND target, DWORD thread) {
    // Read the last typing application's layout. On initial startup before
    // a typing window exists, the current layout provides a nonblank badge.
    const auto language = LOWORD(reinterpret_cast<UINT_PTR>(GetKeyboardLayout(thread)));
    if (PRIMARYLANGID(language)==LANG_CHINESE) {
        // Same read-only, bounded native mode observation as Lume v1.2.0.
        GUITHREADINFO info{sizeof(info)};
        HWND editor=target;
        if (thread && target && GetGUIThreadInfo(thread,&info) && info.hwndFocus && GetAncestor(info.hwndFocus,GA_ROOT)==target)
            editor=info.hwndFocus;
        const auto ime=editor?ImmGetDefaultIMEWnd(editor):nullptr;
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
        struct Ink { bool dark=false;unsigned tint=0; bool operator==(const Ink& other)const{return dark==other.dark&&tint==other.tint;} };
        WidgetCanvas canvas;
        LayeredSurface surface;
        WindowsThemeColors theme;
        bool highContrast=false;
        std::vector<Ink> inkStyles=std::vector<Ink>(7);
        void UpdateTheme() {
            theme=WindowsTheme();
            HIGHCONTRASTW contrast{sizeof(contrast)};
            highContrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) &&
                (contrast.dwFlags&HCF_HIGHCONTRASTON);
            for(auto& ink:inkStyles)ink={!theme.dark,0};
            InvalidateRect(window,nullptr,FALSE);
        }
        struct Cell {Action first{};RECT second{};control_center::PromotedTrayIcon tray;};
        std::vector<Cell> candidates=std::vector<Cell>(7),hits=std::vector<Cell>(7);
        std::vector<std::wstring> texts=std::vector<std::wstring>(7);
        struct Pressed {Action action;std::wstring id;bool context=false;};
        std::optional<Pressed> pressed;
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
            bool same=regionReady&&next.size()==hits.size();
            for (std::size_t i=0;i<next.size()&&same;++i)
                same=next[i].first==hits[i].first&&next[i].tray.id==hits[i].tray.id&&EqualRect(&next[i].second,&hits[i].second);
            if (same) {hits=std::move(next);return true;}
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
            hits=std::move(next);inkStyles.resize(hits.size(),Ink{!theme.dark,0});regionReady=true;pressed.reset();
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
            const auto& state=parent->labels;
            texts={parent->clock,L"",L"",parent->input.empty()?L"⋯":parent->input,L"",
                state.batteryAvailable?std::to_wstring(state.batteryPercent)+L"%":L"",L""};
            candidates.resize(7);
            constexpr std::array<Action,7> actions{Action::Clock,Action::Tray,Action::Controls,Action::Input,Action::Volume,Action::Battery,Action::Network};
            const std::array<bool,7> available{true,true,true,true,state.audioAvailable,state.batteryAvailable,state.networkAvailable};
            const LONG width=actual.right-actual.left,height=actual.bottom-actual.top;
            LONG right=width-Px(8,Dpi());
            const LONG leftLimit=width/2;
            for (std::size_t i=0;i<texts.size();++i) {
                candidates[i]={actions[i],{}, {}};
                if(!available[i])continue;
                SIZE extent{};GetTextExtentPoint32W(dc,texts[i].c_str(),static_cast<int>(texts[i].size()),&extent);
                const bool icon=actions[i]!=Action::Clock&&actions[i]!=Action::Input;
                const LONG minimumRemaining=Px(static_cast<int>(i<3?3-i:0)*28,Dpi());
                const LONG desired=std::max<LONG>(Px(28,Dpi()),extent.cx+Px(icon?(texts[i].empty()?28:36):12,Dpi()));
                const LONG left=std::max(leftLimit+minimumRemaining,right-desired);
                if (left>=right||right-left<Px(22,Dpi())) continue;
                candidates[i].second={left,0,right,height};right=left;
            }
            // One Explorer notification area, only on the primary display.
            // Preserve the fixed controls and their hit targets; fill remaining
            // space in native visual order. The chevron's right click always
            // reaches the complete native tray if some cells cannot fit.
            if(monitor.primary){
                for(auto it=parent->trayIcons.rbegin();it!=parent->trayIcons.rend();++it){
                    const LONG left=right-Px(28,Dpi());
                    if(left<leftLimit)break;
                    candidates.push_back({Action::PromotedTray,{left,0,right,height},*it});
                    texts.push_back({});right=left;
                }
            }
            if (old) SelectObject(dc,old);
            if (font) DeleteObject(font);
            ReleaseDC(window,dc);
            if (!Region(actual)) return false;
            return DrawSurface(actual);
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
        // Observe unobstructed outer one-pixel margins, not the glyphs or
        // their tint. One bulk copy on the existing status timer.
        bool SampleContrast() {
            if(!window||hidden||highContrast||!theme.transparency||!IsWindowVisible(window)||!regionReady)return false;
            RECT r{};if(!GetWindowRect(window,&r))return false;
            LONG left=r.right;
            for(const auto& cell:hits)if(!IsRectEmpty(&cell.second))left=std::min(left,r.left+cell.second.left);
            const LONG width=r.right-left;if(width<=0||width>8192)return false;
            HDC screen=GetDC(nullptr);if(!screen)return false;
            HDC dc=CreateCompatibleDC(screen);
            BITMAPINFO info{};info.bmiHeader.biSize=sizeof(info.bmiHeader);info.bmiHeader.biWidth=width;
            info.bmiHeader.biHeight=-2;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
            void* data=nullptr;HBITMAP dib=dc?CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0):nullptr;
            HGDIOBJ old=dc&&dib?SelectObject(dc,dib):nullptr;
            auto next=inkStyles;
            if(old&&data&&BitBlt(dc,0,0,width,1,screen,left,r.top+1,SRCCOPY|CAPTUREBLT)&&
                BitBlt(dc,0,1,width,1,screen,left,r.bottom-2,SRCCOPY|CAPTUREBLT)){
                GdiFlush();const auto* pixels=static_cast<const std::uint32_t*>(data);
                static const auto linear=[] {std::array<float,256> values{};for(unsigned i=0;i<values.size();++i){
                    const float c=i/255.f;values[i]=c<=.04045f?c/12.92f:std::pow((c+.055f)/1.055f,2.4f);
                }return values;}();
                const auto luminance=[&](unsigned red,unsigned green,unsigned blue){return .2126f*linear[red]+.7152f*linear[green]+.0722f*linear[blue];};
                const float darkL=luminance(22,24,28),lightL=luminance(250,250,250);
                constexpr std::array<unsigned,8> tints{0,10,20,30,40,50,60,70};
                for(std::size_t i=0;i<hits.size();++i){
                    const auto& cell=hits[i];if(IsRectEmpty(&cell.second))continue;
                    const LONG start=std::max(0L,r.left+cell.second.left-left+Px(4,Dpi()));
                    const LONG end=std::min(width,r.left+cell.second.right-left-Px(4,Dpi()));
                    const auto required=[&](bool darkText){
                        for(unsigned tint:tints){bool readable=true;
                            for(LONG x=start;x<end&&readable;++x)for(int y=0;y<2;++y){
                                const auto pixel=pixels[y*width+x];const auto blend=[&](unsigned channel){return (channel*(100-tint)+(darkText?255u:0u)*tint+50)/100;};
                                const float l=luminance(blend((pixel>>16)&255),blend((pixel>>8)&255),blend(pixel&255));
                                if((darkText?(l+.05f)/(darkL+.05f):(lightL+.05f)/(l+.05f))<4.5f){readable=false;break;}
                            }if(readable)return tint;
                        }return tints.back();
                    };
                    const auto darkTint=required(true),lightTint=required(false);
                    const bool dark=darkTint==lightTint?inkStyles[i].dark:darkTint<lightTint;
                    next[i]={dark,dark?darkTint:lightTint};
                }
            }
            if(old)SelectObject(dc,old);if(dib)DeleteObject(dib);if(dc)DeleteDC(dc);ReleaseDC(nullptr,screen);
            const bool changed=!(next==inkStyles);inkStyles=next;return changed;
        }
        static std::uint32_t Rgb(COLORREF c){return (GetRValue(c)<<16)|(GetGValue(c)<<8)|GetBValue(c);}
        void DrawIcon(Action action,float x,float y,std::uint32_t c){
            constexpr float t=1.6f;
            const auto& state=parent->labels;
            switch(action){
            case Action::Tray:
                canvas.Line(x-5,y-3,x,y+2,c,1,t);canvas.Line(x,y+2,x+5,y-3,c,1,t);break;
            case Action::Controls:
                for(int i=0;i<2;++i){const float yy=y+(i?4.5f:-4.5f),knob=x+(i?-3.5f:3.5f);
                    canvas.Line(x-7,yy-2.5f,x+7,yy-2.5f,c,1,t);canvas.Line(x-7,yy+2.5f,x+7,yy+2.5f,c,1,t);
                    canvas.AnnularSector(x-7,yy,2.5f-t/2,2.5f+t/2,180,180,c,1);canvas.AnnularSector(x+7,yy,2.5f-t/2,2.5f+t/2,0,180,c,1);
                    canvas.Ellipse({knob-2.4f,yy-2.4f,4.8f,4.8f},c,1);
                }break;
            case Action::Network:
                if(state.ethernet){canvas.Line(x-6,y-5,x+6,y-5,c,1,t);canvas.Line(x-6,y-5,x-6,y+4,c,1,t);
                    canvas.Line(x+6,y-5,x+6,y+4,c,1,t);canvas.Line(x-6,y+4,x+6,y+4,c,1,t);canvas.Line(x,y+4,x,y+7,c,1,t);
                }else{for(int i=0;i<3;++i){const float radius=3.f+3.7f*i;canvas.AnnularSector(x,y+5,radius,radius+t,-45,90,c,state.wifiConnected?1.f:.35f);}canvas.Ellipse({x-1,y+4,2,2},c,1);}break;
            case Action::Volume:
                canvas.Polygon({x-8,y-3,x-4,y-3,x,y-7,x,y+7,x-4,y+3,x-8,y+3},c,1);
                if(state.muted||!state.volume){canvas.Line(x+3,y-2,x+7,y+2,c,1,t);canvas.Line(x+7,y-2,x+3,y+2,c,1,t);}
                else{canvas.AnnularSector(x-1,y,3,3+t,45,90,c,1);if(state.volume>34)canvas.AnnularSector(x-1,y,6,6+t,45,90,c,1);}break;
            case Action::Battery:
                canvas.Line(x-9,y-4,x+8,y-4,c,1,t);canvas.Line(x-9,y+4,x+8,y+4,c,1,t);canvas.Line(x-9,y-4,x-9,y+4,c,1,t);canvas.Line(x+8,y-4,x+8,y+4,c,1,t);
                canvas.Rounded({x+9,y-2,2,4},1,c,1);canvas.Rounded({x-7,y-2,13*state.batteryPercent/100.f,4},1,c,1);
                if(state.charging)canvas.Line(x-1,y-6,x+1,y+6,c,1,t);break;
            default:break;
            }
        }
        bool DrawSurface(const RECT& actual) {
            if(!window||!regionReady)return false;
            const auto dpi=Dpi()?Dpi():96;const float scale=96.f/dpi;
            if(!canvas.Begin((actual.right-actual.left)*scale,(actual.bottom-actual.top)*scale,dpi))return RegionFailed();
            for(std::size_t i=0;i<hits.size();++i){
                const auto& cell=hits[i];if(IsRectEmpty(&cell.second))continue;
                const float left=cell.second.left*scale,top=cell.second.top*scale,width=(cell.second.right-cell.second.left)*scale,height=(cell.second.bottom-cell.second.top)*scale;
                const bool opaque=highContrast||!theme.transparency;
                const auto style=inkStyles[i];const auto foreground=highContrast?Rgb(GetSysColor(COLOR_WINDOWTEXT)):
                    opaque?theme.foreground:style.dark?0x16181cu:0xfafafau;
                canvas.Rounded({left,top,width,height},0,highContrast?Rgb(GetSysColor(COLOR_WINDOW)):opaque?theme.background:0,opaque?1.f:1.f/255.f);
                if(!opaque&&style.tint)canvas.Rounded({left+3,top+3,width-6,height-6},5,style.dark?0xffffff:0x000000,style.tint/100.f);
                if(cell.first==Action::PromotedTray){
                    if(cell.tray.artwork)canvas.ImageBitmap(cell.tray.artwork,{left+(width-16)/2,top+(height-16)/2,16,16});
                }else if(cell.first==Action::Clock||cell.first==Action::Input){
                    canvas.Text(texts[i],{left+2,top,width-4,height},12,foreground,1,WidgetTextWeight::Medium,WidgetTextAlign::Center);
                }else if(cell.first==Action::Battery&&!texts[i].empty()){
                    const float textWidth=canvas.MeasureText(texts[i],12,WidgetTextWeight::Medium)+2;
                    const float content=std::min(width,textWidth+23),x=left+(width-content)/2;
                    DrawIcon(cell.first,x+10,top+height/2,foreground);
                    if(content>23)canvas.Text(texts[i],{x+23,top,content-23,height},12,foreground,1,WidgetTextWeight::Medium,WidgetTextAlign::Center);
                }else DrawIcon(cell.first,left+width/2,top+height/2,foreground);
            }
            WidgetBitmap bitmap;
            if(!canvas.Finish(bitmap)||!surface.Present(window,bitmap))return RegionFailed();
            return true;
        }
        void Paint() {
            PAINTSTRUCT ps{};BeginPaint(window,&ps);EndPaint(window,&ps);
            if(regionReady&&!IsRectEmpty(&bounds))DrawSurface(bounds);
        }
        void Press(POINT point,bool context=false) {
            pressed.reset();
            for (const auto& entry:hits) if (PtInRect(&entry.second,point)) {
                if(context&&entry.first!=Action::Tray&&entry.first!=Action::PromotedTray)return;
                pressed=Pressed{entry.first,entry.tray.id,context};
                TRACKMOUSEEVENT leave{sizeof(leave),TME_LEAVE,window,0};TrackMouseEvent(&leave);
                break;
            }
        }
        void Click(POINT point,bool context=false) {
            const auto action=std::exchange(pressed,std::nullopt);
            if (!action||action->context!=context) return;
            for (const auto& entry:hits) if (entry.first==action->action&&entry.tray.id==action->id&&PtInRect(&entry.second,point)) {
                RECT anchor=entry.second;
                MapWindowPoints(window,nullptr,reinterpret_cast<POINT*>(&anchor),2);
                if(entry.first==Action::PromotedTray){
                    if(parent->trayActivate&&parent->trayActivate(entry.tray.id,context))return;
                    if(parent->activate)parent->activate(Action::NativeTray,window,anchor);
                }else if(parent->activate)parent->activate(context?Action::NativeTray:entry.first,window,anchor);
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
            case WM_RBUTTONDOWN:self->Press({GET_X_LPARAM(l),GET_Y_LPARAM(l)},true);return 0;
            case WM_RBUTTONUP:self->Click({GET_X_LPARAM(l),GET_Y_LPARAM(l)},true);return 0;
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
    Activate activate; Status status;TrayStatus trayStatus;TrayActivate trayActivate;
    std::vector<control_center::PromotedTrayIcon> trayIcons;
    HWND timer=nullptr;
    TopStatusLabels labels;
    std::wstring clock,input;
    HWND typingWindow=nullptr;
    DWORD typingThread=0;
    std::wstring ReadInput() {
        const auto foreground=GetForegroundWindow();
        DWORD process=0;
        const auto thread=GetWindowThreadProcessId(foreground,&process);
        // A shell popup, tray, or Glimm window is not a new typing target.
        if(thread && process && process!=GetCurrentProcessId() &&
            (foreground!=typingWindow || thread!=typingThread) && !shell_surface::ShellSurface(foreground)) {
            typingWindow=foreground;
            typingThread=thread;
        }
        if(!typingWindow || !IsWindow(typingWindow) || GetWindowThreadProcessId(typingWindow,nullptr)!=typingThread) {
            typingWindow=nullptr;
            typingThread=0;
        }
        if(!typingThread && !input.empty()) return input;
        auto next=LanguageBadge(typingWindow,typingThread);
        return next.empty()?input:next;
    }
    void Stop() {
        if (timer) KillTimer(timer,StatusTimer);
        timer=nullptr;
        if(trayStatus)trayStatus(false);trayIcons.clear();
        island_layout::changed={};
        bars.clear();
    }
    void ReadStatus() {
        if (!timer) return;
        auto next=labels;
        try { if (status) next=status(timer); } catch (...) {}
        auto nextClock=ClockLabel(); auto nextInput=ReadInput();
        const bool trayDemand=std::any_of(bars.begin(),bars.end(),[](const auto& bar){return bar->monitor.primary&&!bar->hidden;});
        control_center::PromotedTraySnapshot nextTray;
        if(trayStatus)nextTray=trayStatus(trayDemand);
        if(nextTray.revealNative&&activate)activate(Action::NativeTray,timer,{});
        const bool trayChanged=trayIcons!=nextTray.icons;
        if(trayChanged)trayIcons=std::move(nextTray.icons);
        if (!(next==labels) || nextClock!=clock || nextInput!=input || trayChanged) {
            labels=std::move(next); clock=std::move(nextClock);input=std::move(nextInput);
            for (const auto& bar:bars) if (!bar->hidden && !bar->Layout(bar->bounds)) bar->QueuePosition();
        }
        for (const auto& bar:bars) if(bar->SampleContrast())bar->DrawSurface(bar->bounds);
        for (const auto& bar:bars) if (!bar->hidden && (!IsWindowVisible(bar->window) ||
            (reserve && effects && !bar->appBar.Registered()))) bar->QueuePosition();
    }
    void Observe(const window_layer::Context& context) {
        HWND visible=nullptr;bool primaryChanged=false;
        for (const auto& bar:bars) {
            // Reuse the shell's existing foreground observer; no second hook.
            const bool hide=context.allDisplays ||
                (context.foreignForeground && window_layer::configuredGame && window_layer::configuredGame(context.foreground)) ||
                window_layer::ToolbarFullscreenOn(bar->monitor.bounds,context);
            if (hide!=bar->hidden) {
                bar->hidden=hide;
                if(bar->monitor.primary){
                    primaryChanged=true;
                    if(hide){if(trayStatus)trayStatus(false);trayIcons.clear();bar->regionReady=false;}
                }
                if (hide) { bar->pressed.reset();ShowWindow(bar->window,SW_HIDE);bar->appBar.Reset(); }
                else if (bar->Position()) ShowWindow(bar->window,SW_SHOWNOACTIVATE);
            }
            if (!hide && !visible) visible=bar->window;
        }
        if (visible!=timer) {
            if (timer) KillTimer(timer,StatusTimer);
            timer=visible;
            if (timer) { SetTimer(timer,StatusTimer,1000,nullptr); ReadStatus(); }
            else {if(trayStatus)trayStatus(false);trayIcons.clear();}
        }else if(primaryChanged&&timer)ReadStatus();
    }
    bool Matches(const std::vector<DisplayMonitor>& screens,bool useReserve,bool systemEffects) const {
        bool same=bars.size()==screens.size();
        for (std::size_t i=0;same && i<screens.size();++i) same=bars[i]->window && IsWindow(bars[i]->window) &&
            SameDisplay(bars[i]->monitor,screens[i]) && bars[i]->monitor.primary==screens[i].primary;
        return same && reserve==useReserve && effects==systemEffects && !bars.empty();
    }
    bool Apply(HINSTANCE instance,const std::vector<DisplayMonitor>& screens,bool useReserve,bool systemEffects,
               Activate a, Status s,TrayStatus t,TrayActivate click) {
        activate=std::move(a);status=std::move(s);trayStatus=std::move(t);trayActivate=std::move(click);
        if (Matches(screens,useReserve,systemEffects)) return true;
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
                         Activate a,Status s,TrayStatus t,TrayActivate click){return impl_->Apply(instance,screens,reserve,effects,std::move(a),std::move(s),std::move(t),std::move(click));}
bool TopStatusBar::Matches(const std::vector<DisplayMonitor>& screens,bool reserve,bool systemEffects) const {
    return impl_->Matches(screens,reserve,systemEffects);
}
void TopStatusBar::Observe(const window_layer::Context& context){impl_->Observe(context);}
void TopStatusBar::Stop(){impl_->Stop();}
bool TopStatusBar::Running() const{return !impl_->bars.empty();}
bool TopStatusBar::Owns(HWND window) const {
    return window && std::any_of(impl_->bars.begin(),impl_->bars.end(),[&](const auto& bar){return bar->window==window;});
}
bool TopStatusBar::Covers(const DisplayMonitor& monitor, Action action) const {
    for (const auto& bar:impl_->bars) {
        if (!SameDisplay(bar->monitor,monitor) || bar->hidden || !bar->regionReady ||
            !IsWindowVisible(bar->window)) continue;
        for (const auto& cell:bar->hits)
            if (cell.first==action && !IsRectEmpty(&cell.second)) return true;
    }
    return false;
}

}
