#include "platform/windows/dock/status_bar.h"
#include "platform/windows/dock/dock_appbar.h"
#include "platform/windows/widget_ui/window_layer_policy.h"
#include "platform/windows/widget_ui/layered_surface.h"
#include <array>
#include <cmath>
#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <utility>
#include <vector>

namespace lume::platform::windows {
namespace {
constexpr wchar_t kClass[] = L"GlimmStatusBar";
constexpr UINT kLayout = WM_APP + 0x791;
constexpr LONG kHeight = 32;
UINT ExplorerCreated() { static const auto msg = RegisterWindowMessageW(L"TaskbarCreated"); return msg; }
std::wstring ClockText() {
    wchar_t date[80]{}, time[32]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"ddd MMM d", date, ARRAYSIZE(date), nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, time, ARRAYSIZE(time));
    return std::wstring(date) + L"  " + time;
}
std::atomic_bool english{false};
bool English() { return english.load(); }
bool DarkTheme() {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS || value == 0;
}
}
struct StatusBar::Impl {
    HINSTANCE instance;
    Activate activate;
    HWND window = nullptr;
    UINT restackMessage = 0;
    DockAppBar reservation;
    DisplayMonitor display;
    bool reserve = false, layingOut = false, queued = false, dark = true, en = false;
    struct Ink {
        bool dark = false;
        unsigned tint = 0;
        bool operator==(const Ink& other) const { return dark==other.dark && tint==other.tint; }
    };
    std::array<Ink,7> inkStyles{};
    bool regionReady = false, lastRegionReserve = false;
    LONG regionWidth = 0, regionHeight = 0;
    unsigned dpi = 96;
    WidgetCanvas canvas;
    WidgetBitmap bitmap;
    LayeredSurface surface;
    control_center::State state{};
    std::wstring input, clock;
    struct Cell { StatusBarAction action; RECT bounds; LONG contentLeft, contentRight; };
    std::vector<Cell> cells;
    Impl(HINSTANCE owner, Activate action):instance(owner),activate(std::move(action)) {}
    ~Impl() { Stop(); }
    void Stop() {
        reservation.Reset();
        if (window) { DestroyWindow(window); window = nullptr; }
        surface.Release();
        bitmap = {};
        cells.clear();
        regionReady=false;
    }
    bool Create(const RECT& bounds) {
        WNDCLASSW wc{};
        wc.hInstance = instance; wc.lpfnWndProc = Procedure; wc.lpszClassName = kClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        restackMessage=window_layer::RestackMessage();
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_LAYERED, kClass,
            L"Glimm status bar", WS_POPUP, bounds.left, bounds.top, 1, 1, nullptr, nullptr, instance, this);
        if (!window) return false;
        // Dock's existing policy handles exclusive fullscreen and selected games.
        if (!window_layer::Register(window, window_layer::Kind::Dock)) { Stop(); return false; }
        return true;
    }
    void QueueLayout() {
        if (!window || queued) return;
        queued = PostMessageW(window, kLayout, 0, 0) != FALSE;
    }
    bool Layout() {
        if (layingOut || !window) return window != nullptr;
        layingOut = true;
        const auto finish = [&](bool ok) { layingOut = false; return ok; };
        const POINT center{display.bounds.left + (display.bounds.right-display.bounds.left)/2,
                            display.bounds.top + (display.bounds.bottom-display.bounds.top)/2};
        const HMONITOR monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONULL);
        MONITORINFO info{sizeof(info)};
        if (!monitor || !GetMonitorInfoW(monitor, &info)) {
            reservation.Reset();
            ShowWindow(window, SW_HIDE);
            return finish(false);
        }
        UINT x = 96, y = 96;
        if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) || !x) x = 96;
        dpi = x;
        const LONG height = MulDiv(kHeight, static_cast<int>(dpi), 96);
        RECT target = info.rcWork;
        if (reserve) {
            const auto strip = reservation.Reserve(window, info.rcMonitor, dock::Edge::Top, height, height);
            if (strip) target = *strip;
            else {
                // Explorer is unavailable. Never cover a maximum-size window
                // while pretending to reserve space; retry at the next refresh.
                ShowWindow(window, SW_HIDE);
                return finish(false);
            }
        } else {
            reservation.Reset();
            target.bottom = target.top + height;
        }
        const LONG width=target.right-target.left, thickness=target.bottom-target.top;
        if (!regionReady || regionWidth!=width || regionHeight!=thickness || lastRegionReserve!=reserve) {
            // Floating mode is a narrow status area: leave the entire central
            // strip physically transparent to the existing Dynamic Island.
            // Reserved mode remains a continuous full-width menu bar.
            const LONG islandLimit=std::max(width*55/100,width/2+MulDiv(142,static_cast<int>(dpi),96));
            const HRGN region=reserve?nullptr:CreateRectRgn(islandLimit,0,width,thickness);
            if (!reserve && !region) return finish(false);
            if (!SetWindowRgn(window,region,TRUE)) { if(region)DeleteObject(region); return finish(false); }
            regionReady=true; lastRegionReserve=reserve; regionWidth=width; regionHeight=thickness;
        }
        RECT previous{};
        GetWindowRect(window, &previous);
        // Never reassert topmost during fullscreen protection; the common
        // policy sends RestackMessage when this surface may appear again.
        if (!window_layer::Suppressed(window) && (!EqualRect(&previous,&target) || !IsWindowVisible(window))) {
            if (!SetWindowPos(window, HWND_TOPMOST, target.left, target.top, target.right-target.left,
                              target.bottom-target.top, SWP_NOACTIVATE | SWP_SHOWWINDOW)) return finish(false);
            if (!IsWindowVisible(window) && !window_layer::Suppressed(window)) ShowWindow(window, SW_SHOWNOACTIVATE);
            reservation.LayoutPresented();
        }
        if (!EqualRect(&previous,&target)) Paint();
        return finish(true);
    }
    bool Configure(const DisplayMonitor& monitor, bool shouldReserve) {
        const bool changed = !EqualRect(&display.bounds, &monitor.bounds) || !EqualRect(&display.work, &monitor.work) || reserve != shouldReserve;
        display = monitor;
        if (reserve && !shouldReserve) reservation.Reset();
        reserve = shouldReserve;
        if (!window && !Create(monitor.bounds)) return false;
        // Re-read work area only on a real layout change. Also retry a
        // failed reservation without spinning during fullscreen suppression.
        if (changed || (reserve && !reservation.Registered()) ||
            (!IsWindowVisible(window) && !window_layer::Suppressed(window))) return Layout();
        return true;
    }
    void Update(const control_center::State& snapshot, const std::wstring& language) {
        const auto nextClock = ClockText();
        const bool nextDark = DarkTheme();
        const bool nextEn = English();
        const bool changed = clock != nextClock || dark != nextDark || en != nextEn || input != language ||
            state.wifiConnected != snapshot.wifiConnected || state.ethernet != snapshot.ethernet ||
            state.audioAvailable != snapshot.audioAvailable || state.volume != snapshot.volume ||
            state.muted != snapshot.muted || state.batteryAvailable != snapshot.batteryAvailable ||
            state.battery != snapshot.battery || state.charging != snapshot.charging ||
            state.wifiAdapter != snapshot.wifiAdapter;
        state = snapshot; input = language; clock = nextClock; dark = nextDark; en = nextEn;
        if (window && IsWindowVisible(window) && !window_layer::Suppressed(window)) {
            if(cells.empty()) for(auto& style:inkStyles) style = {!dark,0};
            const auto next = BackgroundInk();
            if (changed || next != inkStyles || cells.empty()) { inkStyles = next; Paint(); }
        }
    }
    // Sample only the clear top/bottom margin, never the rendered glyphs.
    // Two one-pixel strips on the existing one-second status refresh.
    // This works for desktop/video wallpapers and real overlapping windows.
    std::array<Ink,7> BackgroundInk() const {
        RECT r{};
        if (!window || !GetWindowRect(window, &r)) return inkStyles;
        if (cells.empty()) return inkStyles;
        LONG left=r.right;
        for(const auto& cell:cells) left=std::min(left,r.left+cell.bounds.left);
        const LONG width=r.right-left;
        if (width<=0 || width>8192) return inkStyles;
        HDC screen=GetDC(nullptr);
        if (!screen) return inkStyles;
        // Read two one-pixel-high strips in bulk, not individual GetPixel
        // calls (which can synchronize the compositor on each invocation).
        HDC dc=CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=width;
        info.bmiHeader.biHeight=-2;
        info.bmiHeader.biPlanes=1;
        info.bmiHeader.biBitCount=32;
        void* data=nullptr;
        HBITMAP dib=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
        HGDIOBJ old=dc && dib ? SelectObject(dc,dib) : nullptr;
        auto next=inkStyles;
        if (old && data &&
            BitBlt(dc,0,0,width,1,screen,left,r.top+1,SRCCOPY|CAPTUREBLT) &&
            BitBlt(dc,0,1,width,1,screen,left,r.bottom-2,SRCCOPY|CAPTUREBLT)) {
            GdiFlush();
            const auto* pixels=static_cast<const std::uint32_t*>(data);
            // Use a single ink for each complete glyph/label. Only when both
            // inks have poor contrast somewhere under the content, tint that
            // content locally; never draw a second shifted copy of the text.
            static const auto linear=[] {
                std::array<float,256> values{};
                for(unsigned i=0;i<values.size();++i) {
                    const float c=i/255.f;
                    values[i]=c<=.04045f?c/12.92f:std::pow((c+.055f)/1.055f,2.4f);
                }
                return values;
            }();
            const auto luminance=[&](unsigned r,unsigned g,unsigned b) {
                return .2126f*linear[r]+.7152f*linear[g]+.0722f*linear[b];
            };
            const float darkL=luminance(22,24,28);
            const float lightL=luminance(250,250,250);
            constexpr std::array<unsigned,8> tints{0,10,20,30,40,50,60,70};
            for (const auto& cell : cells) {
                const auto index=static_cast<std::size_t>(cell.action);
                const LONG start=std::max(0L,r.left+cell.contentLeft-left);
                const LONG end=std::min(width,r.left+cell.contentRight-left);
                const auto requiredTint=[&](bool darkText) {
                    for(const unsigned tint : tints) {
                        bool readable=true;
                        for(LONG x=start;x<end&&readable;++x) for(int y=0;y<2;++y) {
                            const auto pixel=pixels[y*width+x];
                            const auto blend=[&](unsigned channel) {
                                return (channel*(100-tint)+(darkText?255u:0u)*tint+50)/100;
                            };
                            const float L=luminance(blend((pixel>>16)&255),blend((pixel>>8)&255),blend(pixel&255));
                            const float ratio=darkText?(L+.05f)/(darkL+.05f):(lightL+.05f)/(L+.05f);
                            if(ratio<4.5f) { readable=false; break; }
                        }
                        if(readable) return tint;
                    }
                    return tints.back();
                };
                const auto darkTint=requiredTint(true), lightTint=requiredTint(false);
                const bool darkText=darkTint==lightTint?inkStyles[index].dark:darkTint<lightTint;
                next[index]={darkText,darkText?darkTint:lightTint};
            }
        }
        if (old) SelectObject(dc,old);
        if (dib) DeleteObject(dib);
        if (dc) DeleteDC(dc);
        ReleaseDC(nullptr,screen);
        return next;
    }
    void Paint() {
        if (!window) return;
        RECT client{};
        GetClientRect(window, &client);
        const float width=static_cast<float>(client.right)*96/dpi;
        const float height=static_cast<float>(client.bottom)*96/dpi;
        if (!canvas.Begin(width,height,dpi)) return;
        HIGHCONTRASTW contrast{sizeof(contrast)};
        const bool highContrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) &&
            (contrast.dwFlags&HCF_HIGHCONTRASTON);
        const auto rgb=[](COLORREF color) -> std::uint32_t {
            return (GetRValue(color)<<16)|(GetGValue(color)<<8)|GetBValue(color);
        };
        cells.clear();
        const bool compact=width<1250;
        float right=width-(compact?8:16);
        const float limit=std::max(width*0.55f,width/2+142.f);
        const float fontSize=compact?13.f:15.f;
        auto append=[&](StatusBarAction action, const std::wstring& value, float iconWidth, auto drawIcon) {
            const float textWidth=value.empty()?0:canvas.MeasureText(value,fontSize,WidgetTextWeight::Medium)+2;
            const float cellWidth=std::max(compact?28.f:36.f, textWidth+iconWidth+(textWidth&&iconWidth?6.f:0.f)+(compact?10.f:16.f));
            if (right-cellWidth<limit) return;
            const float left=right-cellWidth;
            const auto style=inkStyles[static_cast<std::size_t>(action)];
            const std::uint32_t foreground=highContrast ? rgb(GetSysColor(COLOR_WINDOWTEXT)) : style.dark ? 0x16181c : 0xfafafa;
            // Alpha zero everywhere except interactive cells; the reserved
            // strip still reserves its work area without intercepting clicks.
            canvas.Rounded({left,0,cellWidth,height},0,highContrast?rgb(GetSysColor(COLOR_WINDOW)):0,highContrast?1.f:1.f/255.f);
            const float contentWidth=textWidth+iconWidth+(textWidth&&iconWidth?6.f:0.f);
            const float x=left+(cellWidth-contentWidth)/2;
            const float cy=height/2;
            if (!highContrast && style.tint)
                canvas.Rounded({x-4,3,contentWidth+8,height-6},5,style.dark?0xffffff:0x000000,style.tint/100.f);
            if (iconWidth) drawIcon(x+iconWidth/2,cy,foreground,1.f,1.9f);
            if (!value.empty()) {
                const float tx=x+iconWidth+(iconWidth?6.f:0.f);
                canvas.Text(value,{tx,2,textWidth,height-4},fontSize,foreground,1,WidgetTextWeight::Medium,WidgetTextAlign::Center);
            }
            cells.push_back({action,{static_cast<LONG>(left*dpi/96),0,static_cast<LONG>(right*dpi/96),client.bottom},
                             static_cast<LONG>(x*dpi/96),static_cast<LONG>((x+contentWidth)*dpi/96)});
            right=left;
        };
        const auto noIcon=[](float,float,std::uint32_t,float,float){};
        append(StatusBarAction::Clock,clock,0,noIcon);
        right-=compact?4:6;
        append(StatusBarAction::Tray,L"",18,[&](float x,float y,std::uint32_t c,float a,float t) {
            canvas.Line(x-6,y-3,x,y+3,c,a,t); canvas.Line(x,y+3,x+6,y-3,c,a,t);
        });
        append(StatusBarAction::ControlCenter,L"",20,[&](float x,float y,std::uint32_t c,float a,float t) {
            // Two independent switches, matching the control centre action.
            for (int i=0;i<2;++i) {
                float yy=y+(i?4.5f:-4.5f);
                const float knob=x+(i?-3.5f:3.5f);
                canvas.Line(x-7,yy-2.5f,x+7,yy-2.5f,c,a,t);
                canvas.Line(x-7,yy+2.5f,x+7,yy+2.5f,c,a,t);
                canvas.AnnularSector(x-7,yy,2.5f-t/2,2.5f+t/2,180,180,c,a);
                canvas.AnnularSector(x+7,yy,2.5f-t/2,2.5f+t/2,0,180,c,a);
                canvas.Ellipse({knob-2.4f,yy-2.4f,4.8f,4.8f},c,a);
            }
        });
        right-=compact?4:6;
        append(StatusBarAction::Input,input,0,noIcon);
        if (state.audioAvailable) append(StatusBarAction::Volume,L"",20,[&](float x,float y,std::uint32_t c,float a,float t) {
            canvas.Polygon({x-8,y-3,x-4,y-3,x,y-7,x,y+7,x-4,y+3,x-8,y+3},c,a);
            if (state.muted || state.volume==0) {
                canvas.Line(x+3,y-2,x+7,y+2,c,a,t);canvas.Line(x+7,y-2,x+3,y+2,c,a,t);
            } else {
                canvas.AnnularSector(x-1,y,3,3+t,45,90,c,a);
                if (state.volume>34) canvas.AnnularSector(x-1,y,6,6+t,45,90,c,a);
            }
        });
        if (state.batteryAvailable) append(StatusBarAction::Battery,std::to_wstring(state.battery)+L"%",24,[&](float x,float y,std::uint32_t c,float a,float t) {
            canvas.Line(x-10,y-5,x+8,y-5,c,a,t); canvas.Line(x-10,y+5,x+8,y+5,c,a,t);
            canvas.Line(x-10,y-5,x-10,y+5,c,a,t); canvas.Line(x+8,y-5,x+8,y+5,c,a,t);
            canvas.Rounded({x+10,y-2,2,4},1,c,a);
            canvas.Rounded({x-8,y-3,16*std::clamp(state.battery,0,100)/100.f,6},1,c,a);
            if (state.charging) canvas.Line(x-1,y-6,x+1,y+6,c,a,t);
        });
        if (state.wifiAdapter.has_value() || state.ethernet) append(StatusBarAction::Network,L"",20,[&](float x,float y,std::uint32_t c,float a,float t) {
            if (state.ethernet) {
                canvas.Line(x-6,y-5,x+6,y-5,c,a,t);canvas.Line(x-6,y-5,x-6,y+4,c,a,t);
                canvas.Line(x+6,y-5,x+6,y+4,c,a,t);canvas.Line(x-6,y+4,x+6,y+4,c,a,t);
                canvas.Line(x,y+4,x,y+7,c,a,t);
            } else {
                for (int i=0;i<3;++i) {
                    const float radius=3.f+3.7f*i;
                    canvas.AnnularSector(x,y+5,radius,radius+t,-45,90,c,
                        state.wifiConnected ? a : a*.35f);
                }
                canvas.Ellipse({x-1,y+4,2,2},c,a);
            }
        });
        if (canvas.Finish(bitmap)) surface.Present(window,bitmap);
    }
    void Click(POINT point) {
        const auto found = std::find_if(cells.begin(),cells.end(),[&](const auto& cell){return PtInRect(&cell.bounds,point);});
        if (found == cells.end() || !activate || window_layer::Suppressed(window)) return;
        RECT bounds = found->bounds;
        MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
        activate(found->action, window, bounds);
    }
    static LRESULT CALLBACK Procedure(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd,msg,wp,lp);
        if (msg == kLayout) { self->queued = false; self->Layout(); return 0; }
        if (msg == self->restackMessage) {
            if (!window_layer::Suppressed(hwnd)) self->Layout();
            return 0;
        }
        if (msg == ExplorerCreated()) {
            self->reservation.Reset(); self->QueueLayout(); return 0;
        }
        if (msg == DockAppBar::Notification) {
            if (wp == ABN_POSCHANGED && !self->layingOut) self->QueueLayout();
            return 0;
        }
        switch(msg) {
        case WM_ERASEBKGND:return 1;
        case WM_PAINT:{ PAINTSTRUCT ps{}; BeginPaint(hwnd,&ps); EndPaint(hwnd,&ps); self->Paint(); return 0; }
        case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
        case WM_NCHITTEST:{ POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ScreenToClient(hwnd,&p);
            return std::any_of(self->cells.begin(),self->cells.end(),[&](const auto& c){return PtInRect(&c.bounds,p);})?HTCLIENT:HTTRANSPARENT; }
        case WM_LBUTTONUP:self->Click({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});return 0;
        case WM_DISPLAYCHANGE:case WM_DPICHANGED:case WM_SETTINGCHANGE:self->QueueLayout();InvalidateRect(hwnd,nullptr,FALSE);return 0;
        case WM_NCDESTROY:SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);break;
        }
        return DefWindowProcW(hwnd,msg,wp,lp);
    }
};
StatusBar::StatusBar(HINSTANCE instance, Activate activate):impl_(std::make_unique<Impl>(instance,std::move(activate))) {}
StatusBar::~StatusBar() = default;
bool StatusBar::Configure(const DisplayMonitor& display, bool reserve) { return impl_->Configure(display,reserve); }
void StatusBar::Update(const control_center::State& state,const std::wstring& input){impl_->Update(state,input);}
void StatusBar::Stop(){impl_->Stop();}
void StatusBar::SetEnglish(bool value){english=value;}
HWND StatusBar::Handle() const{return impl_->window;}
bool StatusBar::HasAction(StatusBarAction action) const {return std::any_of(impl_->cells.begin(),impl_->cells.end(),[action](const auto& cell){return cell.action==action;});}
}
