// Opt-in CI screen evidence: real production widgets and GLASS, never a user
// desktop. No provider/network input; only in-process fixed feature samples.
#include "platform/windows/widget_ui/native_widget_window.h"
#include "platform/windows/widget_ui/desktop_level.h"
#include "platform/windows/weather/weather_view.h"
#include "platform/windows/performance/performance_view.h"
#include "platform/windows/music_desktop_controls.h"
#include "platform/windows/calendar/native_calendar_window.h"
#include "widget_presentation_capture.h"
#include <objbase.h>
#include <dwmapi.h>
#include <array>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <iostream>

using namespace lume::platform::windows;
namespace {
using namespace widget_presentation_capture;
LRESULT CALLBACK PlainBackdrop(HWND hwnd,UINT message,WPARAM w,LPARAM l) {
    if(message==WM_PAINT) {
        PAINTSTRUCT paint{};const auto dc=BeginPaint(hwnd,&paint);RECT bounds{};GetClientRect(hwnd,&bounds);
        const int color=GetWindowLongPtrW(hwnd,GWLP_USERDATA)?250:24;
        const HBRUSH brush=CreateSolidBrush(RGB(color,color,color));
        FillRect(dc,&bounds,brush);DeleteObject(brush);EndPaint(hwnd,&paint);return 0;
    }
    return DefWindowProcW(hwnd,message,w,l);
}
bool SurfaceReady(HWND owner) {
    struct Search { HWND owner;bool ready=false; } search{owner};
    EnumWindows([](HWND hwnd,LPARAM data)->BOOL {
        auto& state=*reinterpret_cast<Search*>(data);
        if(GetPropW(hwnd,lume::window_ids::GlassSurfaceOwnerProp)==state.owner&&IsWindowVisible(hwnd)){
            state.ready=true;return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    return search.ready;
}
std::vector<std::uint32_t> Capture(RECT r) {
    const int width=r.right-r.left,height=r.bottom-r.top;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width)*height);
    const HDC screen=GetDC(nullptr),memory=CreateCompatibleDC(screen);
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;
    info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
    info.bmiHeader.biCompression=BI_RGB;void* data=nullptr;
    const HBITMAP bitmap=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&data,nullptr,0);
    Require(screen&&memory&&bitmap&&data,"screen capture surface unavailable");
    const auto old=SelectObject(memory,bitmap);
    DwmFlush();
    const bool ok=BitBlt(memory,0,0,width,height,screen,r.left,r.top,SRCCOPY|CAPTUREBLT)!=FALSE;
    GdiFlush();if(ok)std::memcpy(pixels.data(),data,pixels.size()*4);
    SelectObject(memory,old);DeleteObject(bitmap);DeleteDC(memory);ReleaseDC(nullptr,screen);
    Require(ok,"screen capture failed");
    for(auto& pixel:pixels)pixel|=0xff000000u;
    return pixels;
}
int Gray(std::uint32_t p) {return ((p>>16&255)*54+(p>>8&255)*183+(p&255)*19)/256;}
}
int main(int argc,char** argv) {
    if(argc!=2||!std::getenv("GITHUB_ACTIONS")) {
        std::cerr<<"This probe captures only an ephemeral GitHub runner desktop.\n";return 1;
    }
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        Require(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"COM initialize");
        struct Apartment {~Apartment(){CoUninitialize();}} apartment;
        const auto output=std::filesystem::u8path(argv[1]);std::filesystem::create_directories(output);
        const HINSTANCE instance=GetModuleHandleW(nullptr);
        WNDCLASSW wc{};wc.hInstance=instance;wc.lpfnWndProc=PlainBackdrop;wc.lpszClassName=L"GlimmInkFixtureBackdrop";
        Require(RegisterClassW(&wc)!=0,"register backdrop");
        wc.lpfnWndProc=DefWindowProcW;wc.lpszClassName=L"SHELLDLL_DefView";RegisterClassW(&wc);
        MONITORINFO monitor{sizeof(monitor)};
        Require(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor),"read fixture monitor");
        const auto work=monitor.rcWork;
        const int x=work.left+24,y=work.top+24;
        const UINT dpi=GetDpiForSystem();
        const int width=MulDiv(400,static_cast<int>(dpi),96),height=MulDiv(190,static_cast<int>(dpi),96);
        Require(work.right-x>=width+48&&work.bottom-y>=height+48,"capture region fits monitor");
        Window background{CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"GlimmInkFixtureBackdrop",L"Glimm ink fixture",
            WS_POPUP,x,y,width+48,height+48,nullptr,nullptr,instance,nullptr)};
        Require(background.value!=nullptr,"create backdrop");
        Require(CreateWindowExW(0,L"SHELLDLL_DefView",L"",WS_CHILD|WS_VISIBLE,0,0,1,1,
            background.value,nullptr,instance,nullptr)!=nullptr,"stand-in desktop host");
        ShowWindow(background.value,SW_SHOWNOACTIVATE);SetWindowPos(background.value,HWND_TOP,0,0,0,0,
            SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);UpdateWindow(background.value);
        Require(desktop_level::Host()==background.value,"own fixture layer selected");
        window_layer::contextReader=[] {return window_layer::Context{};};
        struct ContextReset {~ContextReset(){window_layer::contextReader={};}} reset;
        const lume::widget::Limits limits{400,190,320,152,720,720};
        auto prefs=lume::widget::Defaults(limits);
        prefs.enabled=prefs.locked=prefs.placed=true;prefs.x=x+24;prefs.y=y+24;
        WeatherReading sample;sample.snapshot.emplace();sample.snapshot->cityName="Nanjing";
        sample.snapshot->temperature=-1;sample.snapshot->isDay=false;sample.snapshot->weatherCode=3;sample.snapshot->condition="Cloudy";
        sample.snapshot->forecast.push_back({"2026-12-28",4,-3,3,"Cloudy"});
        for(int i=0;i<6;++i)sample.snapshot->hourly.push_back({"2026-12-28T0"+std::to_string(i)+":00",static_cast<double>(i)-1,3,"Cloudy",false});
        lume::performance::Snapshot performance;performance.cpu=20;performance.memory=55;performance.gpu=10;
        performance.usedMemory=8ull<<30;performance.totalMemory=16ull<<30;performance.download=4096;performance.upload=1024;
        MusicDesktopControls music(instance,{});music.Update({});
        WidgetWindowPorts weatherPorts;weatherPorts.glassScope=glass_scope::Weather;
        weatherPorts.draw=[&](WidgetCanvas& c,float w,float h){DrawWeather(c,w,h,sample,"auto");};
        NativeWidgetWindow weather(instance,L"Weather ink fixture",limits,weatherPorts);
        WidgetWindowPorts performancePorts;performancePorts.glassScope=glass_scope::Performance;
        performancePorts.draw=[&](WidgetCanvas& c,float w,float h){DrawPerformance(c,w,h,performance,false);};
        NativeWidgetWindow perf(instance,L"Performance ink fixture",limits,performancePorts);
        NativeCalendarWindow calendar(instance,[](lume::calendar::Action){},[]{},[]{return lume::calendar::Date{2026,12,28};});
        lume::calendar::Preferences cp;cp.enabled=true;cp.locked=true;cp.theme=lume::calendar::Theme::Island;
        *cp.Active()={prefs.x,prefs.y,prefs.width,prefs.height,true};
        calendar.SetWeather({true,false,false,true,-1,-3,4,3,L"Cloudy"});
        Json report=Json::array();bool failed=false;unsigned captured=0;
        const auto record=[&](const char* name,HWND hwnd,bool ready,bool bright){
            if(!ready||!SurfaceReady(hwnd)) {
                report.push_back({{"widget",name},{"background",bright?"light":"dark"},{"status","material-unavailable"}});
                return;
            }
            Pump(400);
            RECT bounds{};Require(GetWindowRect(hwnd,&bounds)!=FALSE,"widget geometry");
            Require(bounds.left>=x&&bounds.top>=y&&bounds.right<=x+width+48&&bounds.bottom<=y+height+48,
                "capture stays inside owned backdrop");
            // A sample outside the lens proves we see our fixture, not an
            // unrelated or locked desktop. Both renderer and background must be real.
            const auto baseline=Capture({x+2,y+2,x+10,y+10});
            const int average=Gray(baseline.front());
            Require(bright?average>230:average<40,"actual light/dark background is occluded");
            const auto pixels=Capture(bounds);
            unsigned readable=0,field=0;
            for(const auto p:pixels){
                const int gray=Gray(p);
                if(bright?gray<75:gray>185)++readable;
                if(bright?gray>170:gray<90)++field;
            }
            const bool pass=readable>90&&field>pixels.size()/2;
            const auto file=std::string(name)+(bright?"-live-light.bmp":"-live-dark.bmp");
            SaveBmp(output/file,pixels,bounds.right-bounds.left,bounds.bottom-bounds.top);
            report.push_back({{"widget",name},{"background",bright?"light":"dark"},{"status",pass?"passed":"failed"},
                {"file",file},{"readablePixels",readable},{"backgroundPixels",field},{"pixels",pixels.size()}});
            ++captured;failed|=!pass;
        };
        for(bool bright:{false,true}){
            SetWindowLongPtrW(background.value,GWLP_USERDATA,bright?1:0);InvalidateRect(background.value,nullptr,TRUE);UpdateWindow(background.value);Pump(150);
            struct Feature{const char* name;std::function<bool()> start;std::function<HWND()> handle;std::function<bool()> ready;std::function<void()> stop;};
            // Use each real feature's production window and painter; keep only
            // one live at once, so another lens never supplies its background.
            std::array<Feature,4> features{{
                {"weather",[&]{return weather.Configure(prefs)&&weather.Start();},[&]{return weather.Handle();},[&]{return weather.MaterialState()==WidgetMaterialState::Ready;},[&]{weather.Stop();}},
                {"music",[&]{return music.Configure(prefs)&&music.Show();},[&]{return music.Handle();},[&]{return SurfaceReady(music.Handle());},[&]{music.Hide();}},
                {"calendar",[&]{return calendar.Configure(cp)&&calendar.Start();},[&]{return calendar.Handle();},[&]{return calendar.MaterialState()==WidgetMaterialState::Ready;},[&]{calendar.Stop();}},
                {"performance",[&]{return perf.Configure(prefs)&&perf.Start();},[&]{return perf.Handle();},[&]{return perf.MaterialState()==WidgetMaterialState::Ready;},[&]{perf.Stop();}}
            }};
            bool unavailable=false;
            for(const auto& f:features){
                Require(f.start(),"start fixture widget");
                const HWND hwnd=f.handle();Require(hwnd!=nullptr,"fixture HWND");
                const auto deadline=GetTickCount64()+3500;
                while(!f.ready()&&GetTickCount64()<deadline)Pump(20);
                const bool ready=f.ready()&&SurfaceReady(hwnd);
                record(f.name,hwnd,ready,bright);f.stop();Pump(80);
                // If WGC isn't available at all, don't spend another bounded
                // wait on the same unavailable backend for every feature.
                unavailable=!ready;
                if(unavailable&&captured==0)break;
            }
            if(unavailable&&captured==0)break;
        }
        music.Shutdown();
        const std::string status=failed?"failed":captured==8?"passed":"material-unavailable";
        std::ofstream stream(output/"live-widget-ink.json");
        stream<<Json{{"status",status},{"captured",captured},{"samples",report},
            {"scope","Real DWM composition with production glass and fixed feature data, only isolated runner background"},
            {"limitations","Interactive WGC needed; missing material is not live evidence. No real user hardware/wallpaper tested."}}.dump(2);
        Require(stream.good(),"save live screenshot report");
        std::cout<<"Live widget ink capture: "<<status<<" ("<<captured<<"/8)\n";
        return failed?1:0;
    }catch(const std::exception& error){std::cerr<<"Live ink probe: "<<error.what()<<'\n';return 1;}
}
