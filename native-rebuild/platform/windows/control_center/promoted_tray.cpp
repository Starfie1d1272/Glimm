#include "platform/windows/control_center/promoted_tray.h"
#include "platform/windows/control_center/tray_chevron.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <oleauto.h>
#include <UIAutomation.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <map>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace lume::platform::windows::control_center {
namespace {
using Microsoft::WRL::ComPtr;
constexpr wchar_t SettingsKey[]=L"Control Panel\\NotifyIconSettings";
constexpr unsigned MaxRows=64,MaxWindows=4096,MaxRectQueries=128,MaxArtworkBytes=128*1024,MaxSide=256;
struct Key {
    HKEY handle=nullptr;~Key(){if(handle)RegCloseKey(handle);}
};
struct Text {
    BSTR value=nullptr;~Text(){SysFreeString(value);}
    std::wstring String()const{return value?std::wstring(value,SysStringLen(value)):std::wstring{};}
};
struct Apartment {
    HRESULT result=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ~Apartment(){if(SUCCEEDED(result))CoUninitialize();}
};
struct DpiScope {
    DPI_AWARENESS_CONTEXT previous=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope(){if(previous)SetThreadDpiAwarenessContext(previous);}
};
struct Record {
    std::wstring identity,exe;
    GUID guid{};UINT uid=0;bool hasUid=false;
    std::vector<BYTE> png;
};
bool Dword(HKEY key,const wchar_t* value,DWORD& result){
    DWORD bytes=sizeof(result);return RegGetValueW(key,nullptr,value,RRF_RT_REG_DWORD,nullptr,&result,&bytes)==ERROR_SUCCESS;
}
std::wstring String(HKEY key,const wchar_t* value){
    DWORD bytes=0;
    if(RegGetValueW(key,nullptr,value,RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ,nullptr,nullptr,&bytes)!=ERROR_SUCCESS||
       !bytes||bytes>65536||bytes%sizeof(wchar_t))return {};
    std::vector<wchar_t> result(bytes/sizeof(wchar_t)+1);
    return RegGetValueW(key,nullptr,value,RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ,nullptr,result.data(),&bytes)==ERROR_SUCCESS?result.data():L"";
}
std::vector<BYTE> Png(HKEY key){
    DWORD size=0;
    if(RegGetValueW(key,nullptr,L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,nullptr,&size)!=ERROR_SUCCESS||size<8||size>MaxArtworkBytes)return {};
    std::vector<BYTE> result(size);
    if(RegGetValueW(key,nullptr,L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,result.data(),&size)!=ERROR_SUCCESS)return {};
    result.resize(size);
    constexpr std::array<BYTE,8> signature{0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a};
    if(result.size()<signature.size()||!std::equal(signature.begin(),signature.end(),result.begin()))return {};
    return result;
}
std::vector<Record> ReadRecords(){
    std::vector<Record> records;Key parent;
    if(RegOpenKeyExW(HKEY_CURRENT_USER,SettingsKey,0,KEY_READ,&parent.handle)!=ERROR_SUCCESS)return records;
    for(DWORD i=0;i<4096&&records.size()<MaxRows;++i){
        wchar_t name[260]{};DWORD n=260;
        if(RegEnumKeyExW(parent.handle,i,name,&n,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS)break;
        Key key;if(RegOpenKeyExW(parent.handle,name,0,KEY_READ,&key.handle)!=ERROR_SUCCESS)continue;
        DWORD promoted=0;if(!Dword(key.handle,L"IsPromoted",promoted)||promoted!=1)continue;
        Record row;row.exe=String(key.handle,L"ExecutablePath");
        auto guid=String(key.handle,L"IconGuid");
        if(!guid.empty()&&FAILED(CLSIDFromString(guid.c_str(),&row.guid)))continue;
        DWORD uid=0;row.hasUid=Dword(key.handle,L"UID",uid);row.uid=uid;
        if(IsEqualGUID(row.guid,GUID_NULL)&&(!row.hasUid||row.exe.empty()))continue;
        row.identity=std::wstring(name)+L"|"+(IsEqualGUID(row.guid,GUID_NULL)?row.exe+L"|"+std::to_wstring(row.uid):guid);
        row.png=Png(key.handle);if(!row.png.empty())records.push_back(std::move(row));
    }
    return records;
}
std::shared_ptr<const WidgetBitmap> Decode(std::vector<BYTE>& png){
    ComPtr<IWICImagingFactory> factory;ComPtr<IWICStream> stream;ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;ComPtr<IWICFormatConverter> convert;
    UINT w=0,h=0,count=0;GUID format{};
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)))||
        FAILED(factory->CreateStream(&stream))||FAILED(stream->InitializeFromMemory(png.data(),static_cast<DWORD>(png.size())))||
        FAILED(factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,&decoder))||
        FAILED(decoder->GetContainerFormat(&format))||!IsEqualGUID(format,GUID_ContainerFormatPng)||
        FAILED(decoder->GetFrameCount(&count))||count!=1||FAILED(decoder->GetFrame(0,&frame))||
        FAILED(frame->GetSize(&w,&h))||!w||!h||w>MaxSide||h>MaxSide||FAILED(factory->CreateFormatConverter(&convert))||
        FAILED(convert->Initialize(frame.Get(),GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,
            nullptr,0,WICBitmapPaletteTypeCustom)))return {};
    auto bitmap=std::make_shared<WidgetBitmap>();bitmap->width=w;bitmap->height=h;bitmap->pixels.resize(static_cast<std::size_t>(w)*h);
    if(FAILED(convert->CopyPixels(nullptr,w*4,w*h*4,reinterpret_cast<BYTE*>(bitmap->pixels.data()))))return {};
    return bitmap;
}
std::wstring ProcessPath(DWORD pid){
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!process)return {};
    wchar_t path[32768]{};DWORD count=static_cast<DWORD>(std::size(path));
    const bool ok=QueryFullProcessImageNameW(process,0,path,&count)!=FALSE;CloseHandle(process);
    return ok?std::wstring(path,count):std::wstring{};
}
bool SamePath(const std::wstring& a,const std::wstring& b){
    return !a.empty()&&!b.empty()&&CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
struct NativeRect{std::size_t index;RECT bounds;HWND owner;DWORD pid;};
std::vector<NativeRect> NativeRects(const std::vector<Record>& rows,ULONGLONG deadline){
    std::vector<HWND> windows;std::map<DWORD,std::wstring> paths;
    if(std::any_of(rows.begin(),rows.end(),[](const auto& row){return IsEqualGUID(row.guid,GUID_NULL);})){
        EnumWindows([](HWND window,LPARAM value)->BOOL{
            auto& list=*reinterpret_cast<std::vector<HWND>*>(value);list.push_back(window);return list.size()<MaxWindows;
        },reinterpret_cast<LPARAM>(&windows));
        for(HWND hwnd=nullptr;windows.size()<MaxWindows&&(hwnd=FindWindowExW(HWND_MESSAGE,hwnd,nullptr,nullptr));)windows.push_back(hwnd);
        if(windows.size()>=MaxWindows)return {};
    }
    std::vector<NativeRect> result;unsigned queries=0;
    for(std::size_t i=0;i<rows.size();++i){
        if(GetTickCount64()>=deadline||queries>=MaxRectQueries)break;
        const auto& row=rows[i];std::vector<NativeRect> matches;
        const auto lookup=[&](HWND wnd){
            if(queries>=MaxRectQueries||GetTickCount64()>=deadline)return;
            ++queries;RECT bounds{};NOTIFYICONIDENTIFIER id{sizeof(id),wnd,row.uid,row.guid};
            if(SUCCEEDED(Shell_NotifyIconGetRect(&id,&bounds))&&!IsRectEmpty(&bounds))matches.push_back({i,bounds,wnd,TrayWindowProcess(wnd)});
        };
        if(!IsEqualGUID(row.guid,GUID_NULL))lookup(nullptr);
        else for(const auto wnd:windows){
            if(GetTickCount64()>=deadline||queries>=MaxRectQueries)break;
            const auto pid=TrayWindowProcess(wnd);if(!pid)continue;
            auto it=paths.find(pid);if(it==paths.end())it=paths.emplace(pid,ProcessPath(pid)).first;
            if(SamePath(it->second,row.exe))lookup(wnd);
        }
        if(matches.size()==1&&GetTickCount64()<deadline&&queries<MaxRectQueries)result.push_back(matches.front());
    }
    return result;
}
struct Peer { RECT bounds;ComPtr<IUIAutomationElement> element;std::wstring name; };
HWND ExplorerTray(){
    const auto owner=TrayWindowProcess(GetShellWindow());if(!owner)return nullptr;
    for(HWND hwnd=nullptr;(hwnd=FindWindowExW(nullptr,hwnd,L"Shell_TrayWnd",nullptr));)
        if(TrayWindowProcess(hwnd)==owner)return hwnd;
    return nullptr;
}
std::vector<Peer> NativePeers(HWND tray,ULONGLONG deadline){
    const auto owner=TrayWindowProcess(tray);if(!owner)return {};
    ComPtr<IUIAutomation> automation;
    if(FAILED(CoCreateInstance(__uuidof(CUIAutomation8),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))))return {};
    ComPtr<IUIAutomation2> limits;
    if(FAILED(automation.As(&limits))||FAILED(limits->put_AutoSetFocus(FALSE))||
       FAILED(limits->put_ConnectionTimeout(250))||FAILED(limits->put_TransactionTimeout(350)))return {};
    VARIANT type{};type.vt=VT_BSTR;type.bstrVal=SysAllocString(L"SystemTray.NormalButton");
    ComPtr<IUIAutomationCondition> condition;const auto conditionResult=automation->CreatePropertyCondition(UIA_ClassNamePropertyId,type,&condition);VariantClear(&type);
    ComPtr<IUIAutomationCacheRequest> cache;
    if(FAILED(conditionResult)||!condition||FAILED(automation->CreateCacheRequest(&cache)))return {};
    for(auto property:{UIA_ProcessIdPropertyId,UIA_ControlTypePropertyId,UIA_BoundingRectanglePropertyId,UIA_AutomationIdPropertyId,UIA_NamePropertyId,UIA_IsEnabledPropertyId})
        if(FAILED(cache->AddProperty(property)))return {};
    std::vector<HWND> hosts;
    for(HWND bridge=nullptr;(bridge=FindWindowExW(tray,bridge,L"Windows.UI.Composition.DesktopWindowContentBridge",nullptr));){
        if(hosts.size()>=4)return {};
        if(TrayWindowProcess(bridge)==owner)hosts.push_back(bridge);
    }
    // A bridge owns the actual native XAML peers. Avoid duplicate root peers
    // and never fall through to unrelated windows or the overflow popup.
    if(hosts.empty())hosts.push_back(tray);
    std::vector<Peer> result;
    for(const auto host:hosts){
        if(GetTickCount64()>=deadline||TrayWindowProcess(host)!=owner)return {};
        ComPtr<IUIAutomationElement> root;ComPtr<IUIAutomationElementArray> buttons;int count=0;
        if(FAILED(automation->ElementFromHandle(host,&root))||!root||
           FAILED(root->FindAllBuildCache(TreeScope_Descendants,condition.Get(),cache.Get(),&buttons))||!buttons||
           FAILED(buttons->get_Length(&count))||count<0||count>128)return {};
        for(int i=0;i<count;++i){
            if(GetTickCount64()>=deadline)return {};
            ComPtr<IUIAutomationElement> button;RECT bounds{};int pid=0;CONTROLTYPEID control=0;BOOL enabled=FALSE;
            Text id,label;
            if(FAILED(buttons->GetElement(i,&button))||!button||FAILED(button->get_CachedProcessId(&pid))||
               FAILED(button->get_CachedControlType(&control))||FAILED(button->get_CachedBoundingRectangle(&bounds))||
               FAILED(button->get_CachedAutomationId(&id.value))||FAILED(button->get_CachedIsEnabled(&enabled)))return {};
            if(static_cast<DWORD>(pid)!=owner||control!=UIA_ButtonControlTypeId||!enabled||IsRectEmpty(&bounds)||id.String()!=L"NotifyItemIcon")continue;
            button->get_CachedName(&label.value);
            ComPtr<IUIAutomationInvokePattern> invoke;
            if(FAILED(button->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke)))||!invoke)continue;
            result.push_back({bounds,std::move(button),label.String()});
        }
    }
    return result;
}
struct Matched{std::size_t row;Peer* peer;NativeRect native;};
std::vector<Matched> Match(const std::vector<NativeRect>& rects,std::vector<Peer>& peers){
    std::vector<Matched> matches;
    for(const auto& rect:rects){
        const auto same=[&](const auto& other){return EqualRect(&rect.bounds,&other.bounds)!=FALSE;};
        if(std::count_if(rects.begin(),rects.end(),same)!=1||std::count_if(peers.begin(),peers.end(),same)!=1)continue;
        matches.push_back({rect.index,&*std::find_if(peers.begin(),peers.end(),same),rect});
    }
    std::sort(matches.begin(),matches.end(),[](const auto& a,const auto& b){return a.peer->bounds.left<b.peer->bounds.left;});
    return matches;
}
std::uint64_t RegistryStamp(const std::vector<Record>& rows){
    std::uint64_t stamp=14695981039346656037ull;
    const auto mix=[&](std::uint64_t value){stamp=(stamp^value)*1099511628211ull;};
    for(const auto& row:rows){
        for(const auto ch:row.identity)mix(static_cast<unsigned>(ch));
        mix(row.png.size());for(const auto b:row.png)mix(b);
    }
    return stamp;
}
std::vector<PromotedTrayIcon> ReadIcons(std::vector<Record> rows){
    Apartment apartment;DpiScope dpi;if(FAILED(apartment.result)||!dpi.previous)return {};
    const auto deadline=GetTickCount64()+1200;
    const auto tray=ExplorerTray();if(!tray)return {};
    auto native=NativeRects(rows,deadline);if(native.empty())return {};auto peers=NativePeers(tray,deadline);
    if(ExplorerTray()!=tray||GetTickCount64()>=deadline)return {};
    std::vector<PromotedTrayIcon> icons;
    for(const auto& match:Match(native,peers)){
        auto& row=rows[match.row];auto bitmap=Decode(row.png);
        if(bitmap)icons.push_back({std::move(row.identity),match.peer->name,std::move(bitmap)});
    }
    return icons;
}
bool ActivateNative(const std::wstring& identity,bool contextMenu,const std::function<bool()>& active){
    Apartment apartment;DpiScope dpi;if(FAILED(apartment.result)||!dpi.previous)return false;
    const auto deadline=GetTickCount64()+1200;const auto tray=ExplorerTray();if(!tray)return false;
    const auto rows=ReadRecords();const auto native=NativeRects(rows,deadline);if(native.empty())return false;auto peers=NativePeers(tray,deadline);
    for(const auto& match:Match(native,peers)){
        if(rows[match.row].identity!=identity)continue;
        RECT live{};int pid=0;Text id;
        auto& peer=match.peer->element;
        if(ExplorerTray()!=tray||GetTickCount64()>=deadline||
           FAILED(peer->get_CurrentBoundingRectangle(&live))||!EqualRect(&live,&match.peer->bounds)||
           FAILED(peer->get_CurrentProcessId(&pid))||static_cast<DWORD>(pid)!=TrayWindowProcess(tray)||
           FAILED(peer->get_CurrentAutomationId(&id.value))||id.String()!=L"NotifyItemIcon")return false;
        const auto& row=rows[match.row];const auto& location=match.native;
        if(location.owner&&(!IsWindow(location.owner)||TrayWindowProcess(location.owner)!=location.pid||
            !SamePath(ProcessPath(location.pid),row.exe)))return false;
        NOTIFYICONIDENTIFIER nativeId{sizeof(nativeId),location.owner,row.uid,row.guid};
        RECT nativeNow{};
        if(FAILED(Shell_NotifyIconGetRect(&nativeId,&nativeNow))||!EqualRect(&nativeNow,&live)||!active())return false;
        // Use the actual native provider, not an app launch or guessed owner
        // callback. Unsupported access stays available through native reveal.
        if(contextMenu){ComPtr<IUIAutomationElement3> menu;return SUCCEEDED(peer.As(&menu))&&active()&&SUCCEEDED(menu->ShowContextMenu());}
        ComPtr<IUIAutomationInvokePattern> invoke;
        return SUCCEEDED(peer->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke)))&&invoke&&active()&&SUCCEEDED(invoke->Invoke());
    }
    return false;
}
}
struct PromotedTrayBridge::State:std::enable_shared_from_this<State>{
    struct Action{std::wstring id;bool menu=false;std::uint64_t request=0;};
    std::mutex mutex;std::vector<PromotedTrayIcon> icons;
    bool active=false,busy=false,reveal=false;std::uint64_t generation=0;
    ULONGLONG next=0,earliest=0,requestDeadline=0;std::uint64_t requestEpoch=0;std::optional<Action> pending;
    std::optional<std::uint64_t> registryStamp;
    Key key;HANDLE changed=nullptr;
    ~State(){StopWatch();if(changed)CloseHandle(changed);}
    void Watch(){
        if(!changed)changed=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!key.handle)RegOpenKeyExW(HKEY_CURRENT_USER,SettingsKey,0,KEY_NOTIFY,&key.handle);
        if(changed&&key.handle){
            ResetEvent(changed);
            RegNotifyChangeKeyValue(key.handle,TRUE,REG_NOTIFY_CHANGE_NAME|REG_NOTIFY_CHANGE_LAST_SET,changed,TRUE);
        }
    }
    void StopWatch(){if(key.handle){RegCloseKey(key.handle);key.handle=nullptr;}if(changed)ResetEvent(changed);}
    void Cancel(){++requestEpoch;requestDeadline=0;pending.reset();reveal=false;}
    void Launch(std::optional<Action> action,bool periodic=false){
        busy=true;const auto version=generation;const auto oldStamp=registryStamp;auto self=shared_from_this();
        try{std::thread([self,version,oldStamp,periodic,action=std::move(action)]()mutable{
            for(;;){
                bool invoked=false;std::vector<PromotedTrayIcon> nextIcons;std::optional<std::uint64_t> stamp;
                const auto stillActive=[&]{std::lock_guard lock(self->mutex);return self->active&&self->generation==version;};
                if(!stillActive()){std::lock_guard lock(self->mutex);self->busy=false;return;}
                try{
                    if(action){
                        const auto current=[&]{std::lock_guard lock(self->mutex);return self->active&&self->generation==version&&
                            action->request==self->requestEpoch&&GetTickCount64()<self->requestDeadline;};
                        if(current())invoked=ActivateNative(action->id,action->menu,current);
                    }
                    else{
                        auto rows=ReadRecords();const auto value=RegistryStamp(rows);
                        // Changes to hidden or historical registry entries
                        // do not need a new UIA scan. Regular reconciliation
                        // still detects active icons whose settings did not change.
                        if(periodic||!oldStamp||*oldStamp!=value){stamp=value;nextIcons=ReadIcons(std::move(rows));}
                    }
                }catch(...){}
                std::lock_guard lock(self->mutex);
                if(self->active&&self->generation==version){
                    if(action){if(action->request==self->requestEpoch){self->requestDeadline=0;if(!invoked)self->reveal=true;}}
                    else if(stamp){self->registryStamp=stamp;if(self->icons!=nextIcons)self->icons=std::move(nextIcons);}
                    if(self->pending){action=std::exchange(self->pending,std::nullopt);continue;}
                }
                self->busy=false;return;
            }
        }).detach();}catch(...){busy=false;if(requestDeadline){requestDeadline=0;reveal=true;}}
    }
};
PromotedTrayBridge::PromotedTrayBridge():state_(std::make_shared<State>()){}
PromotedTrayBridge::~PromotedTrayBridge(){Poll(false);}
PromotedTraySnapshot PromotedTrayBridge::Poll(bool active){
    auto& s=*state_;std::lock_guard lock(s.mutex);
    if(active!=s.active){
        s.active=active;++s.generation;s.Cancel();s.icons.clear();s.registryStamp.reset();s.next=s.earliest=0;
        if(active)s.Watch();else s.StopWatch();
    }
    if(!active)return {};
    const auto now=GetTickCount64();
    if(s.requestDeadline&&now>=s.requestDeadline){s.Cancel();s.reveal=true;}
    const bool changed=s.changed&&WaitForSingleObject(s.changed,0)==WAIT_OBJECT_0;
    if(!s.busy&&now>=s.earliest&&(changed||now>=s.next)){
        const bool periodic=now>=s.next;
        if(changed)s.Watch();s.earliest=now+1500;if(periodic)s.next=now+10000;s.Launch({},periodic);
    }
    return {s.icons,std::exchange(s.reveal,false)};
}
bool PromotedTrayBridge::Activate(const std::wstring& id,bool menu){
    auto& s=*state_;std::lock_guard lock(s.mutex);
    if(!s.active||s.requestDeadline||std::none_of(s.icons.begin(),s.icons.end(),[&](const auto& i){return i.id==id;})){s.Cancel();return false;}
    s.reveal=false;s.requestDeadline=GetTickCount64()+2000;
    State::Action action{id,menu,++s.requestEpoch};
    if(s.busy)s.pending=std::move(action);
    else s.Launch(std::move(action));
    return true;
}
void PromotedTrayBridge::CancelActivation(){auto& s=*state_;std::lock_guard lock(s.mutex);s.Cancel();}
}
