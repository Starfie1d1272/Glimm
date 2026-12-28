// Runs the entire scenario process (including material worker threads) on an
// isolated desktop. No input-desktop switch or running Lume is involved.
#include "platform/windows/dock/dock_window.h"
#include "platform/windows/dock/dock_sources.h"
#include "platform/windows/organizer/organizer_text.h"
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/dock/dock_desktop_layer.h"
#include "platform/windows/menu_bar/top_status_bar.h"
#include "apps/shell/top_bar_session.h"
#include "platform/windows/widget_ui/island_layout_registry.h"
#include "platform/windows/widget_ui/desktop_level.h"
#include "platform/windows/widget_ui/windows_theme.h"
#include <objbase.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <winioctl.h>
#include <cstring>
#include <utility>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <dwmapi.h>

using namespace lume::platform::windows;
using lume::dock::Item;
using lume::dock::Kind;
namespace {
char* checkpoint=nullptr;
void Check(bool ok, const char* why) {
    if(checkpoint)strncpy_s(checkpoint,512,why,_TRUNCATE);
    if (!ok) { std::fprintf(stderr, "FAIL: %s (Win32=%lu)\n", why, GetLastError()); std::fflush(stderr); std::exit(1); }
}
LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_APP + 1 || message == WM_CLOSE) { DestroyWindow(window); PostQuitMessage(0); return 0; }
    if (message == WM_APP + 2) {
        const auto name = L"Local\\LumeDockBusyFixture-" + std::to_wstring(GetCurrentProcessId());
        if (const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
            SetEvent(ready);
            CloseHandle(ready);
        }
        Sleep(1800);  // Deliberately block the foreign window's message pump.
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}
HWND Window(const wchar_t* name, const RECT& bounds, DWORD style = WS_POPUP, HWND owner = nullptr) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = Procedure; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = name;
    Check(RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "register fixture class");
    HWND window = CreateWindowExW(0, name, name, style, bounds.left, bounds.top,
        bounds.right - bounds.left, bounds.bottom - bounds.top, owner, nullptr, wc.hInstance, nullptr);
    Check(window != nullptr, "create fixture window");
    return window;
}
void Pump(DWORD milliseconds = 0) {
    const auto end = GetTickCount64() + milliseconds;
    do {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (milliseconds) Sleep(2);
    } while (GetTickCount64() < end);
}
template<class Predicate> bool WaitFor(Predicate predicate, DWORD timeout = 1500) {
    const auto end = GetTickCount64() + timeout;
    do { Pump(5); if (predicate()) return true; } while (GetTickCount64() < end);
    return predicate();
}
std::wstring DesktopName() {
    wchar_t name[256]{}; DWORD bytes = 0;
    Check(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), &bytes),
          "read isolated desktop name");
    return std::wstring(L"WinSta0\\") + name;
}
struct Child {
    PROCESS_INFORMATION process{};
    HANDLE job = nullptr;
    Child(const wchar_t* mode, const std::wstring& desktop, const std::wstring& image = {}) {
        wchar_t executable[32768]{};
        Check(GetModuleFileNameW(nullptr, executable, 32768) != 0, "find fixture executable");
        const auto program = image.empty() ? std::wstring(executable) : image;
        std::wstring command = L"\"" + program + L"\" " + mode;
        STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.lpDesktop = const_cast<wchar_t*>(desktop.c_str());
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        job = CreateJobObjectW(nullptr, nullptr);
        Check(job != nullptr, "create fixture lifetime job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        Check(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)), "bound fixture lifetime");
        Check(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &process), "start isolated fixture process");
        Check(AssignProcessToJobObject(job, process.hProcess), "assign fixture lifetime job");
        Check(ResumeThread(process.hThread) != static_cast<DWORD>(-1), "resume fixture process");
    }
    ~Child() {
        if (job) CloseHandle(job);
        if (process.hThread) CloseHandle(process.hThread);
        if (process.hProcess) { WaitForSingleObject(process.hProcess, 1000); CloseHandle(process.hProcess); }
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
};
bool Topmost(HWND window) {
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}
void Toolbar(const DockWindow& dock) {
    Check(dock.LayersVisible() && IsWindowVisible(dock.Handle()) && IsWindowVisible(dock.BarHandle()),
          "both native layers stay visible");
    Check(Topmost(dock.Handle()), "icons occupy the toolbar band");
    Check(Topmost(dock.BarHandle()), "bar occupies the toolbar band");
    Check(desktop_level::Above(dock.Handle(), dock.BarHandle()), "icons remain above bar");
}
void AboveApplication(const DockWindow& dock, HWND app, const char* context) {
    Toolbar(dock);
    Check(desktop_level::Above(dock.BarHandle(), app), context);
}
HWND Surface(HWND owner) {
    struct Search { HWND owner, surface; } search{owner, nullptr};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(data);
        if (GetPropW(window, L"LumeGlassSurfaceOwner") == s.owner) { s.surface = window; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.surface;
}
struct IdleOrder {
    HWND icons, bar;
    unsigned changes = 0, inversions = 0, iconChanges = 0, barChanges = 0, requests = 0;
    static LRESULT CALLBACK Observe(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
        if (message == WM_WINDOWPOSCHANGING) ++reinterpret_cast<IdleOrder*>(data)->requests;
        const LRESULT result = DefSubclassProc(window, message, w, l);
        if (message == WM_WINDOWPOSCHANGED) {
            auto& self = *reinterpret_cast<IdleOrder*>(data);
            ++self.changes;
            if(window==self.icons)++self.iconChanges;
            if(window==self.bar)++self.barChanges;
            const HWND glass = Surface(self.bar);
            if (desktop_level::Above(self.bar, self.icons) ||
                (glass && IsWindowVisible(glass) && desktop_level::Above(glass, self.icons))) {
                ++self.inversions;
                if (self.inversions <= 6) {
                    const auto* p = reinterpret_cast<WINDOWPOS*>(l);
                    wchar_t after[80]{};
                    GetClassNameW(p->hwndInsertAfter, after, 80);
                    std::printf("inversion: changed=%s flags=%x after=%p barAbove=%d glassAbove=%d\n",
                        window == self.icons ? "icons" : "bar", p->flags, p->hwndInsertAfter,
                        desktop_level::Above(self.bar, self.icons), desktop_level::Above(glass, self.icons));
                    std::wprintf(L"  anchor=%ls\n", after);
                }
            }
        }
        return result;
    }
};
int LiveIdle(bool fixture, bool frosted = false) {
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize idle probe COM");
    const HWND previousForeground = GetForegroundWindow();
    MONITORINFO info{}; info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info);
    const HWND host = fixture ? Window(L"LumeProbeIdleDesktop", info.rcWork) : desktop_level::Host();
    const HWND view = fixture ? Window(L"SHELLDLL_DefView", {0, 0, 1, 1}, WS_CHILD, host) : nullptr;
    if (fixture) { ShowWindow(host, SW_SHOW); SetForegroundWindow(host); }
    Check(WaitFor([&] { return desktop_level::IsDesktopForegroundWindow(GetForegroundWindow(), host); }, fixture ? 30000 : 0),
        "activate desktop before starting live idle probe");
    desktop_level::Watcher watcher;
    Check(watcher.Start(GetModuleHandleW(nullptr)), "start idle desktop watcher");
    desktop_level::Watcher::ForegroundChanged(host);
    DockWindow dock(GetModuleHandleW(nullptr), {});
    Check(dock.Show({{Kind::Launchpad, {}, "Launchpad", false}, {Kind::Lume, {}, "Lume", false}}, frosted), "show idle Dock");
    const bool ready = WaitFor([&] { auto glass = Surface(dock.BarHandle()); return glass && IsWindowVisible(glass); }, 5000);
    if (!ready) {
        std::printf("idle startup: material=%d iconsVisible=%d barVisible=%d desktop=%d\n",
            static_cast<int>(dock.MaterialState()), IsWindowVisible(dock.Handle()), IsWindowVisible(dock.BarHandle()),
            desktop_level::DesktopForeground(host));
        EnumWindows([](HWND w, LPARAM) -> BOOL {
            if (!IsWindowVisible(w)) return TRUE;
            wchar_t name[128]{}; GetClassNameW(w, name, 128);
            std::wprintf(L"visible: %ls zoomed=%d\n", name, IsZoomed(w)); return TRUE;
        }, 0);
    }
    Check(ready, "idle glass becomes visible");
    Pump(500);
    IdleOrder order{dock.Handle(), dock.BarHandle()};
    SetWindowSubclass(order.icons, IdleOrder::Observe, 1, reinterpret_cast<DWORD_PTR>(&order));
    SetWindowSubclass(order.bar, IdleOrder::Observe, 1, reinterpret_cast<DWORD_PTR>(&order));
    unsigned samples = 0, unstable = 0;
    const auto until = GetTickCount64() + 8000;
    do {
        Pump(5);
        ++samples;
        const HWND glass = Surface(order.bar);
        if (!IsWindowVisible(order.icons) || !IsWindowVisible(order.bar) || !IsWindowVisible(glass) ||
            !desktop_level::Above(order.icons, order.bar) || !desktop_level::Above(order.bar, glass)) ++unstable;
    } while (GetTickCount64() < until);
    RemoveWindowSubclass(order.icons, IdleOrder::Observe, 1);
    RemoveWindowSubclass(order.bar, IdleOrder::Observe, 1);
    std::printf("idle Dock: frosted=%d window changes=%u transient inversions=%u samples=%u unstable=%u\n",
        frosted, order.changes, order.inversions, samples, unstable);
    watcher.Stop(); dock.Stop();
    if (fixture) { DestroyWindow(view); DestroyWindow(host); if (IsWindow(previousForeground)) SetForegroundWindow(previousForeground); }
    CoUninitialize();
    Check(order.inversions == 0, "idle restacking never places material above icons");
    Check(unstable == 0, "live material and icons remain visible and ordered while idle");
    return 0;
}
// Explicit live probe for the material renderer; inactive isolated desktops
// cannot reliably produce WGC frames. No Explorer or existing app is moved.
int LiveMaterial() {
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize live probe COM");
    MONITORINFO info{}; info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info);
    RECT bounds{info.rcWork.left, info.rcWork.top, info.rcWork.left + 100, info.rcWork.top + 100};
    HWND manager = Window(L"LumeProbeLiveApplication", bounds);
    SetWindowPos(manager, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const std::vector<Item> items{{Kind::Launchpad, {}, "Launchpad", false}, {Kind::Lume, {}, "Lume", false}};
    DockWindow dock(GetModuleHandleW(nullptr), {});
    Check(dock.Show(items, true), "show live material Dock");
    Check(WaitFor([&] {
        HWND surface = Surface(dock.BarHandle());
        return surface && IsWindowVisible(surface) && dock.MaterialState() == WidgetMaterialState::Ready;
    }, 5000), "live real material becomes ready and visible");
    unsigned samples = 0;
    for (int cycle = 0; cycle < 30; ++cycle) {
        const HWND foreground = GetForegroundWindow();
        if (cycle % 3 == 0) {
            ShowWindow(dock.Handle(), SW_HIDE);
            SendMessageW(dock.BarHandle(), desktop_level::Message(), 0, 0);
        } else Check(dock.Show(items, cycle % 2 == 0), "refresh live material");
        Check(GetForegroundWindow() == foreground, "live placement does not change foreground");
        AboveApplication(dock, manager, "live icons/bar stay above application");
        Pump(20);
        if (HWND surface = Surface(dock.BarHandle()); surface && IsWindowVisible(surface)) {
            ++samples;
            Check(desktop_level::Above(surface, manager) && desktop_level::Above(dock.BarHandle(), surface),
                  "visible rendered material stays between application and bar");
            Check(Topmost(surface), "live glass follows its toolbar");
        }
    }
    Check(samples > 0, "visible live material was sampled");
    dock.Stop(); DestroyWindow(manager); CoUninitialize();
    std::printf("live Dock material layer passed: visible samples=%u\n", samples);
    return 0;
}
bool CreatePrivateProfileJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
    if (!std::filesystem::create_directory(link)) return false;
    const HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    struct MountPoint {
        DWORD tag;
        WORD dataLength, reserved;
        WORD substituteOffset, substituteLength, printOffset, printLength;
        wchar_t path[2048];
    } data{};
    const auto substitute = std::wstring(L"\\??\\") + target.wstring();
    const auto print = target.wstring();
    if (substitute.size() + print.size() + 2 > ARRAYSIZE(data.path)) {
        CloseHandle(handle);
        return false;
    }
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.substituteLength = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
    data.printOffset = static_cast<WORD>(data.substituteLength + sizeof(wchar_t));
    data.printLength = static_cast<WORD>(print.size() * sizeof(wchar_t));
    data.dataLength = static_cast<WORD>(8 + data.printOffset + data.printLength + sizeof(wchar_t));
    std::memcpy(data.path, substitute.c_str(), data.substituteLength + sizeof(wchar_t));
    std::memcpy(reinterpret_cast<char*>(data.path) + data.printOffset, print.c_str(), data.printLength + sizeof(wchar_t));
    DWORD returned = 0;
    const bool created = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, 8 + data.dataLength,
        nullptr, 0, &returned, nullptr) != FALSE;
    CloseHandle(handle);
    return created;
}
void NativeTaskbarMirrorProbe() {
    using Microsoft::WRL::ComPtr;
    wchar_t temp[MAX_PATH]{}, executable[32768]{};
    Check(GetTempPathW(MAX_PATH, temp) != 0 && GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable)) != 0,
          "resolve private TaskBar fixture paths");
    const auto root = std::filesystem::path(temp) / (L"GlimmTaskbarMirrorProbe-" + std::to_wstring(GetCurrentProcessId()));
    const auto pins = root / L"pins";
    Check(std::filesystem::create_directories(pins), "create private TaskBar fixture");
    const auto browser = root / L"msedge.exe";
    std::ofstream(browser) << "fixture only; never executed";
    const auto link = [&](const wchar_t* name, const wchar_t* target, const wchar_t* appId, const wchar_t* arguments, const wchar_t* icon = nullptr) {
        ComPtr<IShellLinkW> shortcut;
        ComPtr<IPersistFile> file;
        ComPtr<IPropertyStore> properties;
        PROPVARIANT id{}; id.vt = VT_LPWSTR; id.pwszVal = const_cast<wchar_t*>(appId);
        Check(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shortcut))) &&
              SUCCEEDED(shortcut->SetPath(target)) && SUCCEEDED(shortcut->SetArguments(arguments)) &&
              SUCCEEDED(shortcut->SetIconLocation(icon ? icon : executable, 0)) && SUCCEEDED(shortcut.As(&properties)) &&
              SUCCEEDED(properties->SetValue(PKEY_AppUserModel_ID, id)) && SUCCEEDED(properties->Commit()) &&
              SUCCEEDED(shortcut.As(&file)) && SUCCEEDED(file->Save((pins / name).c_str(), TRUE)),
              "write private Shell shortcut with identity and launch arguments");
    };
    link(L"Arke.lnk", executable, L"Koimsurai.Arke", L"");
    link(L"Edge.lnk", browser.c_str(), L"MSEdge", L"--profile-directory=Default --source-shortcut-location=taskbar");
    link(L"Profile.LNK", browser.c_str(), L"MSEdge", L"--profile-directory=\"Profile 1\" --source-shortcut-location=taskbar");
    link(L"Zashboard.lnk", browser.c_str(), L"MSEdge._crx_abcdefghijklmnopabcdefghijklmnop", L"--app-id=abcdefghijklmnopabcdefghijklmnop --profile-directory=Default");
    std::ofstream(pins / L"not-a-pin.txt") << "not a shortcut";
    std::ofstream(pins / L"Unreadable.lnk") << "invalid shortcut";
    Check(std::filesystem::create_directory(pins / L"Folder.lnk"), "create invalid directory entry");
    const auto snapshot = dock_sources::ReadNativeTaskbarPinsIn(pins.wstring());
    Check(snapshot && snapshot->pins.size() == 4 &&
          snapshot->pins[0].second.appId == "Koimsurai.Arke" &&
          snapshot->pins[1].second.appId == "MSEdge" && snapshot->pins[1].second.launchVariant.empty() && !snapshot->pins[1].second.requiresOriginalLaunch &&
          snapshot->pins[2].second.appId == "MSEdge" && !snapshot->pins[2].second.launchVariant.empty() && snapshot->pins[2].second.requiresOriginalLaunch &&
          snapshot->pins[3].second.appId == "MSEdge._crx_abcdefghijklmnopabcdefghijklmnop" && !snapshot->pins[3].second.launchVariant.empty() && !snapshot->pins[3].second.requiresOriginalLaunch,
          "read only valid native shortcuts, with default and nondefault profile launch identities");
    const auto& original = snapshot->pins[2];
    const auto retained = dock_sources::CopyTaskbarPin(original.first, (root / L"kept").wstring());
    Check(retained.has_value() && *retained != original.first, "retaining a native pin creates a separate shortcut");
    const auto retainedIdentity = dock_sources::ShortcutIdentity(*retained);
    Check(retainedIdentity.appId == original.second.appId && retainedIdentity.launchVariant == original.second.launchVariant &&
          dock_sources::PathKey(retainedIdentity.path) == dock_sources::PathKey(original.second.path),
          "retained shortcut preserves the actual identity and launch arguments");
    const auto bytes = [](const std::filesystem::path& path) {
        std::ifstream stream(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    Check(!bytes(OrganizerWide(original.first)).empty() &&
          bytes(OrganizerWide(original.first)) == bytes(OrganizerWide(*retained)), "native file is copied intact without editing it");
    Sleep(5);
    link(L"Profile.LNK", browser.c_str(), L"MSEdge", L"--profile-directory=\"A longer changed profile\" --source-shortcut-location=taskbar");
    const auto refreshed = dock_sources::ReadNativeTaskbarPinsIn(pins.wstring(), *snapshot);
    Check(refreshed && refreshed->pins.size() == 4 &&
          refreshed->pins[2].second.launchVariant != original.second.launchVariant &&
          dock_sources::ShortcutIdentity(*retained).launchVariant == original.second.launchVariant,
          "modified native link refreshes while retained Dock shortcut stays independent");
    std::ofstream(pins / L"Profile.LNK", std::ios::trunc) << "temporarily unreadable";
    const auto unreadable = dock_sources::ReadNativeTaskbarPinsIn(pins.wstring(), *refreshed, true);
    Check(unreadable && unreadable->pins.size() == 4 &&
          unreadable->pins[2].second.launchVariant == refreshed->pins[2].second.launchVariant,
          "present but temporarily unreadable link keeps its last complete identity during a full refresh");
    std::filesystem::remove(pins / L"Profile.LNK");
    const auto deleted = dock_sources::ReadNativeTaskbarPinsIn(pins.wstring(), *unreadable);
    Check(deleted && deleted->pins.size() == 3, "deleted native link leaves the projection");
    const auto chrome = root / L"chrome.exe";
    std::ofstream(chrome) << "fixture only; never executed";
    const auto one = root / L"User Data" / L"Profile 1" / L"Google Profile.ico";
    const auto two = root / L"User Data" / L"Profile 2" / L"Google Profile.ico";
    const auto ordinary = root / L"User Data" / L"Default" / L"Google Profile.ico";
    for (const auto& iconPath : {one, two, ordinary}) {
        Check(std::filesystem::create_directories(iconPath.parent_path()), "create private profile resource directory");
        std::ofstream(iconPath) << "fixture profile resource";
    }
    link(L"ChromeProfile.lnk", chrome.c_str(), L"Chrome", L"--profile-directory=\"Profile 1\"", one.c_str());
    link(L"ChromeProfileConflict.lnk", chrome.c_str(), L"Chrome", L"--profile-directory=Default --profile-directory=\"Profile 1\"", one.c_str());
    link(L"ChromePwa.lnk", chrome.c_str(), L"Chrome._crx_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.Profile1",
        L"--profile-directory=\"Profile 1\" --app-id=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", one.c_str());
    const auto profile = dock_sources::ShortcutIdentity(OrganizerUtf8((pins / L"ChromeProfile.lnk").wstring()));
    const auto conflict = dock_sources::ShortcutIdentity(OrganizerUtf8((pins / L"ChromeProfileConflict.lnk").wstring()));
    const auto pwa = dock_sources::ShortcutIdentity(OrganizerUtf8((pins / L"ChromePwa.lnk").wstring()));
    const auto first = dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome.Profile1", OrganizerUtf8(one.wstring()));
    const auto second = dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome", OrganizerUtf8(two.wstring()));
    const bool profileMatches = !first.empty() && !second.empty() && first != second && profile.comparisonIdentity == first &&
        profile.appId == "Chrome" && profile.name == "ChromeProfile" && !profile.requiresOriginalLaunch;
    if (!profileMatches) std::fprintf(stderr,
        "Profile proof diagnostics: first=%zu second=%zu link=%zu same=%d app=%d label=%d launchOnly=%d target=%d\n",
        first.size(), second.size(), profile.comparisonIdentity.size(), profile.comparisonIdentity == first,
        profile.appId == "Chrome", profile.name == "ChromeProfile", profile.requiresOriginalLaunch,
        dock_sources::PathKey(profile.path) == dock_sources::PathKey(OrganizerUtf8(chrome.wstring())));
    Check(profileMatches,
          "explicit Chrome profile shortcut and actual window resource form one comparison key, not a launch AUMID");
    wchar_t shortExecutable[32768]{}, shortResource[32768]{};
    const DWORD exeAlias = GetShortPathNameW(chrome.c_str(), shortExecutable, ARRAYSIZE(shortExecutable));
    const DWORD iconAlias = GetShortPathNameW(one.c_str(), shortResource, ARRAYSIZE(shortResource));
    if (exeAlias && exeAlias < ARRAYSIZE(shortExecutable) && iconAlias && iconAlias < ARRAYSIZE(shortResource)) {
        const bool distinctAlias = dock_sources::PathKey(OrganizerUtf8(shortExecutable)) != dock_sources::PathKey(OrganizerUtf8(chrome.wstring())) ||
            dock_sources::PathKey(OrganizerUtf8(shortResource)) != dock_sources::PathKey(OrganizerUtf8(one.wstring()));
        Check(dock_sources::ChromeProfileIdentity(OrganizerUtf8(shortExecutable), "Chrome", OrganizerUtf8(shortResource)) == first,
              "existing DOS and long path representations prove the same profile");
        if (distinctAlias) std::puts("PASS: actual distinct DOS alias and long profile paths agree");
    }
    Check(SetEnvironmentVariableW(L"GLIMM_FIXTURE_PROFILE_ROOT", root.c_str()) != FALSE,
          "set a private process-only resource path fixture");
    const auto expanded = dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome",
        R"(%GLIMM_FIXTURE_PROFILE_ROOT%\User Data\Profile 1\Google Profile.ico)");
    SetEnvironmentVariableW(L"GLIMM_FIXTURE_PROFILE_ROOT", nullptr);
    Check(expanded == first, "environment-expanded local shortcut resource proves the same profile");
    const auto junctionTarget = root / L"junction-target";
    const auto junctionExe = junctionTarget / L"chrome.exe";
    const auto profileRelative = std::filesystem::path(L"User Data") / L"Profile 1" / L"Google Profile.ico";
    const auto junctionIcon = junctionTarget / profileRelative;
    Check(std::filesystem::create_directories(junctionIcon.parent_path()), "prepare local parent-junction target");
    std::filesystem::copy_file(chrome, junctionExe);
    std::filesystem::copy_file(one, junctionIcon);
    Check(!dock_sources::ChromeProfileIdentity(OrganizerUtf8(junctionExe.wstring()), "Chrome", OrganizerUtf8(junctionIcon.wstring())).empty(),
          "ordinary local target paths qualify before the alias check");
    const auto junctionAlias = root / L"junction-alias";
    const bool madeJunction = CreatePrivateProfileJunction(junctionAlias, junctionTarget);
    const bool rejectsExe = madeJunction && dock_sources::ChromeProfileIdentity(OrganizerUtf8((junctionAlias / L"chrome.exe").wstring()),
        "Chrome", OrganizerUtf8(junctionIcon.wstring())).empty();
    const bool rejectsIcon = madeJunction && dock_sources::ChromeProfileIdentity(OrganizerUtf8(junctionExe.wstring()),
        "Chrome", OrganizerUtf8((junctionAlias / profileRelative).wstring())).empty();
    // Remove the private alias itself before any assertion or recursive cleanup.
    const bool removedJunction = RemoveDirectoryW(junctionAlias.c_str()) != FALSE;
    Check(madeJunction && removedJunction, "create and unlink a private local directory junction without touching its target");
    Check(rejectsExe && rejectsIcon && std::filesystem::exists(junctionExe) && std::filesystem::exists(junctionIcon),
          "higher parent junction cannot supply executable or profile resource identity");
    std::puts("PASS: parent junction rejected before following local fixture path");
    Check(conflict.comparisonIdentity.empty() && conflict.requiresOriginalLaunch &&
          pwa.comparisonIdentity.empty() && !pwa.requiresOriginalLaunch,
          "ambiguous profile selectors launch the original shortcut and a proven PWA keeps its independent AUMID");
    const auto canonical = dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome.UserData.Profile1", OrganizerUtf8(one.wstring()));
    const auto alternateExe = root / L"alternate" / L"chrome.exe";
    Check(std::filesystem::create_directories(alternateExe.parent_path()), "create separate Chrome install fixture");
    std::ofstream(alternateExe) << "fixture only; never executed";
    const auto alternate = dock_sources::ChromeProfileIdentity(OrganizerUtf8(alternateExe.wstring()), "Chrome", OrganizerUtf8(one.wstring()));
    Check(canonical == first && !alternate.empty() && alternate != first &&
          dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome.UserData.Profile2", OrganizerUtf8(one.wstring())).empty() &&
          dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome.Unknown", OrganizerUtf8(one.wstring())).empty(),
          "canonical profile AUMID agrees with the icon, contradictory IDs and separate browser installs never join");
    Check(dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome", OrganizerUtf8(one.wstring()), L"Profile 2").empty() &&
          dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome._crx_fixture", OrganizerUtf8(one.wstring())).empty() &&
          dock_sources::ChromeProfileIdentity(OrganizerUtf8(browser.wstring()), "Chrome", OrganizerUtf8(one.wstring())).empty() &&
          dock_sources::ChromeProfileIdentity(OrganizerUtf8(chrome.wstring()), "Chrome", OrganizerUtf8(ordinary.wstring())).empty(),
          "wrong requested profile, PWA, wrong executable and ordinary default never acquire a profile key");
    std::filesystem::remove_all(root);
}
int Scenario(bool toolbarOnly) {
    wchar_t checkpointName[100]{};
    GetEnvironmentVariableW(L"LUME_TEST_LAYER_CHECKPOINT",checkpointName,100);
    HANDLE checkpointMap=*checkpointName?OpenFileMappingW(FILE_MAP_WRITE,FALSE,checkpointName):nullptr;
    if(checkpointMap)checkpoint=static_cast<char*>(MapViewOfFile(checkpointMap,FILE_MAP_WRITE,0,0,512));
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize isolated COM");
    NativeTaskbarMirrorProbe();
    MONITORINFO info{}; info.cbSize = sizeof(info);
    Check(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info), "read monitor");
    const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    HWND host = Window(L"LumeDockApplicationHost", info.rcMonitor);
    HWND view = Window(L"SHELLDLL_DefView", {0, 0, 1, 1}, WS_CHILD, host);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    HWND browser = Window(L"LumeProbeBrowser", info.rcWork, WS_OVERLAPPEDWINDOW);
    ShowWindow(browser, SW_SHOWMAXIMIZED);
    Check(dock_sources::MinimizeCandidate(browser) == browser, "a settled visible window can be minimized");
    Check(SetPropW(browser, lume::window_ids::AnimationOwnerProperty, reinterpret_cast<HANDLE>(1)) != FALSE,
          "mark the isolated fixture as owned by an incoming animation");
    Check(!dock_sources::MinimizeCandidate(browser), "an incoming animated window is not a minimize candidate");
    RemovePropW(browser, lume::window_ids::AnimationOwnerProperty);
    SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, flags);
    Check(desktop_level::Host() == host, "scenario uses its own desktop host");
    window_layer::desktopForeground=[] { return desktop_level::DesktopForeground(); };
    const std::vector<Item> items{{Kind::Launchpad, {}, "Launchpad", false}, {Kind::Lume, {}, "Lume", true},
                                  {Kind::Pinned, "C:\\fixture.exe", "Fixture", false}};
    DockWindow dock(GetModuleHandleW(nullptr), {});
    const HWND foreground = GetForegroundWindow();
    // CI can exercise the actual HWND lifecycle without a D3D11 capture device.
    const auto showDock = [&](bool frosted) {
        DockAppearance look;
        look.transparent = toolbarOnly;
        look.frosted = !toolbarOnly && frosted;
        return dock.Show(items, look);
    };
    Check(showDock(true), "show Dock with raised desktop host");
    AboveApplication(dock, browser, "Dock stays above maximized browser despite raised desktop host");
    Check(!dock.IsTemporarilySummoned(), "ordinary placement needs no summon");
    Check(dock.SummonTemporarily() && dock.IsTemporarilySummoned(), "configured summon starts a session");
    Toolbar(dock);
    dock.RestoreDesktopLayer();
    Check(!dock.IsTemporarilySummoned(), "dismissing summon ends the session");
    AboveApplication(dock, browser, "dismissing summon preserves normal toolbar placement");
    Check(GetForegroundWindow() == foreground, "initial placement preserves foreground");
    // The real native topbar uses two bounded fixture screens on this
    // isolated desktop. No AppBar or user settings are touched.
    {
        TopStatusBar status;
        DisplayMonitor left,right;
        left.bounds=info.rcWork;
        // Private fixture geometry, not the runner's physical resolution. A
        // narrow RDP display cannot fit two app cells beside the fixed status
        // controls when its width is split into two synthetic displays.
        const LONG fixtureWidth=std::max<LONG>((info.rcWork.right-info.rcWork.left)/2,MulDiv(1000,GetDpiForSystem(),96));
        left.bounds.right=left.bounds.left+fixtureWidth;
        left.work=left.bounds;left.primary=true;left.device=L"fixture-left";
        right.bounds=info.rcWork;right.bounds.left=left.bounds.right;right.bounds.right=right.bounds.left+fixtureWidth;
        right.work=right.bounds;right.device=L"fixture-right";
        unsigned clicks=0,nativeReveals=0;
        const auto firstArtwork=std::make_shared<WidgetBitmap>(WidgetBitmap{1,1,{0xff336699}});
        const auto secondArtwork=std::make_shared<WidgetBitmap>(WidgetBitmap{1,1,{0xff993366}});
        std::vector<control_center::PromotedTrayIcon> trayRows{{L"fixture-a",L"first fixture",firstArtwork},{L"fixture-b",L"second fixture",secondArtwork}};
        std::vector<std::pair<std::wstring,bool>> trayClicks;
        bool acceptTray=true,trayDemand=false;
        Check(status.Apply(GetModuleHandleW(nullptr),{left,right},true,false,
              [&](TopStatusBar::Action action,HWND,RECT){++clicks;if(action==TopStatusBar::Action::NativeTray)++nativeReveals;},{},
              [&](bool active){trayDemand=active;return control_center::PromotedTraySnapshot{active?trayRows:std::vector<control_center::PromotedTrayIcon>{},false};},
              [&](const std::wstring& id,bool context){trayClicks.emplace_back(id,context);return acceptTray;}),
              "create optional native top status bars with isolated tray icon source");
        status.Observe({});
        Check(status.Covers(left,TopStatusBar::Action::Tray)&&status.Covers(right,TopStatusBar::Action::Controls),
              "visible status controls cover each corresponding Dock display");
        std::vector<HWND> bars;
        EnumThreadWindows(GetCurrentThreadId(),[](HWND window,LPARAM data)->BOOL {
            wchar_t name[64]{};GetClassNameW(window,name,64);
            if (!wcscmp(name,L"GlimmTopStatusBar")) reinterpret_cast<std::vector<HWND>*>(data)->push_back(window);
            return TRUE;
        },reinterpret_cast<LPARAM>(&bars));
        Check(bars.size()==2&&GetForegroundWindow()==foreground,"both status bars are created without stealing focus");
        RECT screen0{},screen1{};GetWindowRect(bars[0],&screen0);GetWindowRect(bars[1],&screen1);
        if (screen0.left>screen1.left) {std::swap(bars[0],bars[1]);std::swap(screen0,screen1);}
        auto bar=bars[0],other=bars[1];
        const auto region=CreateRectRgn(0,0,0,0);
        RECT occupied{},client{};
        Check(region&&status.Owns(bar)&&GetClientRect(bar,&client)&&GetWindowRgn(bar,region)!=ERROR&&
              GetRgnBox(region,&occupied)!=ERROR&&!IsRectEmpty(&occupied)&&
              !PtInRegion(region,client.right/2,client.bottom/2),
              "the bar owns only visible controls, with the middle pass-through");
        const POINT hit{occupied.right-1,(occupied.top+occupied.bottom)/2};
        Check(PtInRegion(region,hit.x,hit.y),"native region contains a real control");
        SendMessageW(bar,WM_LBUTTONUP,0,MAKELPARAM(hit.x,hit.y));
        Check(clicks==0,"a release arriving without a press does not activate a control");
        SendMessageW(bar,WM_LBUTTONDOWN,0,MAKELPARAM(hit.x,hit.y));
        SendMessageW(bar,WM_LBUTTONUP,0,MAKELPARAM(hit.x,hit.y));
        Check(clicks==1,"a press and release in the same control activate once");
        Check(status.Covers(left,TopStatusBar::Action::PromotedTray)&&!status.Covers(right,TopStatusBar::Action::PromotedTray),
            "promoted tray icons belong to only the primary native bar");
        const POINT firstTray{occupied.left+MulDiv(14,GetDpiForWindow(bar),96),hit.y};
        const POINT secondTray{firstTray.x+MulDiv(28,GetDpiForWindow(bar),96),hit.y};
        Check(PtInRegion(region,firstTray.x,firstTray.y)&&PtInRegion(region,secondTray.x,secondTray.y),
            "both promoted app icons have real native hit targets");
        const auto press=[&](POINT point,bool context){SendMessageW(bar,context?WM_RBUTTONDOWN:WM_LBUTTONDOWN,0,MAKELPARAM(point.x,point.y));};
        const auto release=[&](POINT point,bool context){SendMessageW(bar,context?WM_RBUTTONUP:WM_LBUTTONUP,0,MAKELPARAM(point.x,point.y));};
        press(firstTray,false);release(firstTray,false);
        press(secondTray,true);release(secondTray,true);
        Check(trayClicks==std::vector<std::pair<std::wstring,bool>>{{L"fixture-a",false},{L"fixture-b",true}},
            "each promoted icon sends its own identity and left/right action");
        press(firstTray,false);release(secondTray,false);
        Check(trayClicks.size()==2,"press and release on different promoted icons never dispatches");
        acceptTray=false;press(firstTray,true);release(firstTray,true);acceptTray=true;
        Check(nativeReveals==1,"unavailable native icon action exposes complete native tray");
        press(firstTray,false);trayRows.erase(trayRows.begin());SendMessageW(bar,WM_TIMER,1,0);release(firstTray,false);
        Check(trayClicks.size()==3,"removed or shifted icon cannot receive a stale press");
        trayRows.clear();SendMessageW(bar,WM_TIMER,1,0);
        Check(!status.Covers(left,TopStatusBar::Action::PromotedTray)&&status.Covers(left,TopStatusBar::Action::Tray),
            "empty live projection removes app targets without losing native overflow");
        const auto island=Window(L"GlimmIslandLayoutFixture",screen0);
        island_layout::Publish(island,screen0);
        Check(GetWindowRgn(bar,region)!=ERROR&&!PtInRegion(region,hit.x,hit.y)&&
              !status.Covers(left,TopStatusBar::Action::Tray)&&!status.Covers(left,TopStatusBar::Action::Controls)&&
              status.Covers(right,TopStatusBar::Action::Tray),
              "an expanded Island withdraws intersecting controls and dedup coverage only on that display");
        RECT otherRegion{};
        Check(GetWindowRgn(other,region)!=ERROR&&GetRgnBox(region,&otherRegion)!=ERROR&&!IsRectEmpty(&otherRegion),
              "the Island cannot hide controls on the unaffected display");
        const RECT compact{screen0.left,screen0.top,screen0.left+20,screen0.bottom};
        island_layout::Publish(island,compact);
        Check(GetWindowRgn(bar,region)!=ERROR&&PtInRegion(region,hit.x,hit.y),
              "shrinking the Island restores controls immediately");
        island_layout::Release(island);DestroyWindow(island);
        trayRows={{L"fixture-a",L"first fixture",firstArtwork},{L"fixture-b",L"second fixture",secondArtwork}};SendMessageW(bar,WM_TIMER,1,0);
        Check(trayDemand&&status.Covers(left,TopStatusBar::Action::PromotedTray),"fixture restores promoted projection before fullscreen");
        window_layer::Context full;full.fullscreen.push_back(left.bounds);
        status.Observe(full);
        Check(!IsWindowVisible(bar)&&IsWindowVisible(other)&&!status.Covers(left,TopStatusBar::Action::Tray)&&
              status.Covers(right,TopStatusBar::Action::Tray)&&!trayDemand,"fullscreen hides only the covered display and immediately cancels primary tray demand");
        trayRows.clear();status.Observe({});
        Check(IsWindowVisible(bar)&&IsWindowVisible(other)&&trayDemand&&!status.Covers(left,TopStatusBar::Action::PromotedTray)&&
            GetWindowRgn(bar,region)!=ERROR&&!PtInRegion(region,firstTray.x,firstTray.y),"primary restore with empty source cannot display a stale native icon");
        trayRows={{L"fixture-a",L"first fixture",firstArtwork},{L"fixture-b",L"second fixture",secondArtwork}};SendMessageW(bar,WM_TIMER,1,0);
        Check(status.Covers(left,TopStatusBar::Action::PromotedTray),"restore projection before both displays hide");
        window_layer::Context all;all.allDisplays=true;status.Observe(all);
        Check(!IsWindowVisible(bar)&&!IsWindowVisible(other)&&!trayDemand,"all-hidden cancels native tray demand");
        trayRows.clear();status.Observe({});
        Check(IsWindowVisible(bar)&&IsWindowVisible(other)&&!status.Covers(left,TopStatusBar::Action::PromotedTray)&&
            GetWindowRgn(bar,region)!=ERROR&&!PtInRegion(region,firstTray.x,firstTray.y),"all-hidden restore clears stale native region even without label change");
        DeleteObject(region);
        status.Stop();
        Check(!status.Running()&&!IsWindow(bar)&&!IsWindow(other),"disabling releases both native HWNDs");
        DisplayMonitor narrow=left;narrow.bounds.right=narrow.bounds.left+MulDiv(240,GetDpiForSystem(),96);narrow.work=narrow.bounds;
        trayRows={{L"fixture-a",L"first fixture",firstArtwork},{L"fixture-b",L"second fixture",secondArtwork}};
        Check(status.Apply(GetModuleHandleW(nullptr),{narrow},true,false,{}, {},
            [&](bool active){return control_center::PromotedTraySnapshot{active?trayRows:std::vector<control_center::PromotedTrayIcon>{},false};}),
            "select narrow primary status display");
        status.Observe({});
        Check(status.Covers(narrow,TopStatusBar::Action::Tray)&&!status.Covers(right,TopStatusBar::Action::Tray)&&
              !status.Covers(narrow,TopStatusBar::Action::PromotedTray),
              "narrow primary keeps overflow access rather than displacing fixed controls or deduplicating a secondary display");
        status.Stop();

        // Exercise the actual session's independent resource owner: primary
        // selection, coverage preference, queued observer and restart.
        using lume::shell::TopBarSession;
        unsigned panelCloses=0;
        HWND panel=nullptr;
        TopBarSession session(GetModuleHandleW(nullptr),true,{
            {},[&]{return panel&&IsWindowVisible(panel);},[&]{return panel;},
            [&]{++panelCloses;if(panel)ShowWindow(panel,SW_HIDE);}});
        TopBarSession::Preferences prefs{true,true,false,true};
        Check(session.Configure(prefs,{right,left}),"session selects primary independently of inventory order");
        session.Observe({});Pump(20);
        Check(session.Running()&&session.CoversControls(left)&&session.DedupCoverage(left)!=0&&
              session.DedupCoverage(right)==0,"only primary contributes current dedup coverage");
        prefs.autoDedup=false;
        Check(session.Configure(prefs,{right,left})&&session.CoversControls(left)&&session.DedupCoverage(left)==0,
              "automatic dedup is independent of native bar visibility");
        prefs.allDisplays=true;prefs.autoDedup=true;
        Check(session.Configure(prefs,{right,left}),"session applies both independent display instances");
        session.Observe({});Pump(20);
        Check(session.DedupCoverage(left)!=0&&session.DedupCoverage(right)!=0,"secondary bar has its own coverage");
        bars.clear();
        EnumThreadWindows(GetCurrentThreadId(),[](HWND window,LPARAM data)->BOOL {
            wchar_t name[64]{};GetClassNameW(window,name,64);
            if (!wcscmp(name,L"GlimmTopStatusBar")) reinterpret_cast<std::vector<HWND>*>(data)->push_back(window);
            return TRUE;
        },reinterpret_cast<LPARAM>(&bars));
        Check(bars.size()==2,"session owns two native bars");
        for(auto window:bars){RECT bounds{};GetWindowRect(window,&bounds);if(bounds.left==left.bounds.left)bar=window;}
        panel=Window(L"GlimmTopBarPanelFixture",{30,30,100,80});
        SetWindowLongPtrW(panel,GWLP_HWNDPARENT,reinterpret_cast<LONG_PTR>(bar));
        ShowWindow(panel,SW_SHOWNOACTIVATE);
        auto hides=panelCloses;
        session.Observe(full);Pump(20);
        Check(session.DedupCoverage(left)==0&&session.DedupCoverage(right)!=0&&panelCloses==hides+1,
              "observer hides one bar and dismisses its shared panel only");
        session.Observe({});
        session.Observe(all);
        prefs.enabled=false;
        Check(session.Configure(prefs,{right,left})&&!session.Running()&&!IsWindow(bars[0])&&!IsWindow(bars[1]),
              "disable releases both instances and pending observation");
        DestroyWindow(panel);panel=nullptr;
        prefs.enabled=true;prefs.allDisplays=false;
        Check(session.Configure(prefs,{right,left}),"restart with primary only");
        Pump(20);
        Check(session.CoversControls(left)&&!session.CoversControls(right),
              "old pending fullscreen observation cannot suppress a new session");
        session.Stop();
    }
    HWND settings=Window(L"LumeProbeWindowedSettings",{100,100,700,600},WS_OVERLAPPEDWINDOW);
    ShowWindow(settings,SW_SHOW);SetForegroundWindow(settings);
    desktop_level::Watcher::ForegroundChanged(settings);
    SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
    Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle()),
          "windowed foreground with a maximized browser in background never hides Dock");
    AboveApplication(dock,settings,"Dock stays above windowed settings");
    ShowWindow(settings,SW_HIDE);DestroyWindow(settings);
    ShowWindow(browser, SW_HIDE);

    // A genuine different-process application exercises the same policy.
    Child external(L"--application", DesktopName());
    HWND app = nullptr;
    Check(WaitFor([&] { app = FindWindowW(L"LumeProbeExternalApplication", nullptr); return app != nullptr; }),
          "wait for different-process application");
    DWORD appPid = 0; GetWindowThreadProcessId(app, &appPid);
    Check(appPid == external.process.dwProcessId && appPid != GetCurrentProcessId(), "fixture is a separate process");
    const auto listed = [&] {
        for (const auto& window : dock_sources::ProgramWindows())
            if (window.handle == reinterpret_cast<std::uint64_t>(app)) return true;
        return false;
    };
    // The HWND can be found while CreateWindowEx is still completing its
    // initial show. Wait for the actual taskbar provider to observe it.
    Check(WaitFor(listed), "open taskbar application is enumerated");
    const auto helperStyle = GetWindowLongPtrW(app, GWL_STYLE);
    SetWindowLongPtrW(app, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowPos(app, nullptr, 190, 190, 2, 2, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RECT helperBounds{};
    GetWindowRect(app, &helperBounds);
    Check(helperBounds.right - helperBounds.left == 2 && helperBounds.bottom - helperBounds.top == 2 && !IsIconic(app),
          "fixture reproduces a titled visible 2x2 launcher helper");
    Check(!listed(), "a tiny nonminimized helper is not a running application");
    SetWindowLongPtrW(app, GWL_STYLE, helperStyle);
    SetWindowPos(app, nullptr, 100, 100, 800, 600, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    Check(listed(), "restored normal-size application is still eligible");
    SetWindowLongPtrW(app, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(host));
    Check(!listed(), "ordinary owned popup is excluded");
    SetWindowLongPtrW(app, GWL_EXSTYLE, WS_EX_APPWINDOW | WS_EX_NOACTIVATE);
    Check(listed(), "explicit taskbar window is included despite owner and noactivate");
    SetWindowLongPtrW(app, GWL_EXSTYLE, WS_EX_TOOLWINDOW);
    Check(!listed(), "tool window remains excluded");
    SetWindowLongPtrW(app, GWL_EXSTYLE, 0);
    SetWindowLongPtrW(app, GWLP_HWNDPARENT, 0);
    ShowWindow(app, SW_HIDE);
    Check(!listed(), "hidden application has no running entry");
    ShowWindow(app, SW_SHOWMINNOACTIVE);
    Check(listed(), "minimized application retains its running entry");
    ShowWindow(app, SW_RESTORE);
    SetWindowPos(app, HWND_BOTTOM, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    Pump(20);
    AboveApplication(dock, app, "Dock remains above external application without refresh");

    // Use an ordinary application above the desktop, before the later
    // Show Desktop scenarios deliberately raise the host over applications.
    SetWindowPos(host,HWND_BOTTOM,0,0,0,0,flags|SWP_SHOWWINDOW);
    SetWindowPos(app,HWND_TOP,0,0,0,0,flags|SWP_SHOWWINDOW);
    desktop_level::Watcher::ForegroundChanged(app);
    SendMessageW(dock.Handle(),DockDesktopLayer::Message,0,0);
    AboveApplication(dock,app,"navigation fixture begins above the real application");
    Check(desktop_level::Above(dock.BarHandle(),host),"navigation fixture begins above the desktop host");
    // Explorer's navigation sink can briefly be visible and nonempty below
    // the desktop. Old ceiling scans selected it as the last application.
    HWND sink=Window(L"CtrlNotifySink",{10,10,110,110},WS_POPUP|WS_VISIBLE);
    SetWindowPos(sink,HWND_BOTTOM,0,0,0,0,flags|SWP_SHOWWINDOW);
    RECT sinkBounds{};
    Check(IsWindowVisible(sink)&&GetWindowRect(sink,&sinkBounds)&&!IsRectEmpty(&sinkBounds)&&
          desktop_level::Above(app,host)&&desktop_level::Above(host,sink),
          "navigation sink is visible and nonempty below both the real app and desktop");
    Check(desktop_level::ApplicationCeiling(host)==app,"shared ceiling ignores navigation sink and retains the real application");
    SendMessageW(dock.Handle(),DockDesktopLayer::Message,0,0);
    AboveApplication(dock,app,"navigation sink cannot move Dock below the real application");
    Check(desktop_level::Above(dock.BarHandle(),host)&&GetWindow(dock.Handle(),GW_HWNDNEXT)==dock.BarHandle(),
          "navigation sink cannot move Dock below desktop or split its pair");
    DestroyWindow(sink);
    // What a navigating folder window does on a real desktop (probe of
    // 2026-11-30): for 20-35 ms a sink is a hidden top-level window at the top
    // of the z-order and parents a SHELLDLL_DefView. Taken for the desktop
    // host, it lifted the Dock above every application until it went away.
    HWND navigating=Window(L"CtrlNotifySink",{268,0,1172,429});
    HWND navigatingView=Window(L"SHELLDLL_DefView",{0,0,1,1},WS_CHILD,navigating);
    HWND aboveApp=GetWindow(app,GW_HWNDPREV);
    while(aboveApp&&(GetWindowLongPtrW(aboveApp,GWL_EXSTYLE)&WS_EX_TOPMOST))aboveApp=GetWindow(aboveApp,GW_HWNDPREV);
    SetWindowPos(navigating,aboveApp?aboveApp:HWND_TOP,0,0,0,0,flags);
    Check(!IsWindowVisible(navigating),"navigating folder sink is hidden");
    Check(desktop_level::Above(navigating,app),"navigating folder sink is above the application");
    Check(FindWindowExW(navigating,nullptr,L"SHELLDLL_DefView",nullptr)==navigatingView,
          "navigating folder sink parents an icon view");
    Check(desktop_level::Host()==host,"a navigating folder window's sink is not the desktop host");
    SendMessageW(dock.Handle(),DockDesktopLayer::Message,0,0);
    AboveApplication(dock,app,"navigating folder sink cannot lower the Dock below the application");
    Check(desktop_level::Above(dock.BarHandle(),host)&&GetWindow(dock.Handle(),GW_HWNDNEXT)==dock.BarHandle(),
          "navigating folder sink cannot move Dock below desktop or split its pair");
    DestroyWindow(navigating);

    if (!toolbarOnly) Check(WaitFor([&] { return Surface(dock.BarHandle()) != nullptr; }, 3000), "real asynchronous glass surface exists on test desktop");
    unsigned materialSamples = 0, visibleMaterialSamples = 0;
    // Exercise geometry changes with protection disabled. The injected
    // foreground policy below separately exercises protected fullscreen.
    for (int cycle = 0; cycle < 40; ++cycle) {
        ShowWindow(app, SW_RESTORE);
        if (cycle % 2 == 0) {
            SetWindowLongPtrW(app, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            SetWindowPos(app, HWND_TOP, info.rcMonitor.left, info.rcMonitor.top,
                info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top,
                SWP_NOACTIVATE | SWP_FRAMECHANGED);
        } else {
            SetWindowLongPtrW(app, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
            ShowWindow(app, SW_SHOWMAXIMIZED);
        }
        SetWindowPos(host, cycle % 3 ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0, flags);
        if (cycle % 4 == 0) {
            ShowWindow(dock.Handle(), SW_HIDE);
            // A message to the remaining bar must restore the whole pair.
            SendMessageW(dock.BarHandle(), desktop_level::Message(), 0, 0);
        } else {
            const HWND before = GetForegroundWindow();
            Check(showDock(cycle % 2 != 0), "background Dock refresh");
            Check(GetForegroundWindow() == before, "refresh never steals foreground");
        }
        AboveApplication(dock, app, "refresh/recovery stays above unprotected external app");
        Pump(20);
        AboveApplication(dock, app, "asynchronous events preserve toolbar order");
        if (HWND glass = Surface(dock.BarHandle())) {
            ++materialSamples;
            if (IsWindowVisible(glass)) {
                ++visibleMaterialSamples;
                Check(Topmost(glass) && desktop_level::Above(glass, app) && desktop_level::Above(dock.BarHandle(), glass),
                      "asynchronous real glass stays between bar and application");
            }
        }
    }
    // A shell transition may demote either member independently.
    for (HWND window : {dock.Handle(), dock.BarHandle()}) {
        SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
        dock.RefreshDesktopLayer();
        AboveApplication(dock, app, "one restack repairs a demoted toolbar member");
    }
    HWND manager = Window(L"LumeOriginalPageWindow", info.rcMonitor);
    ShowWindow(manager, SW_SHOWNOACTIVATE);
    HWND managerGlass = Window(L"LumeProbeManagerGlass", info.rcMonitor);
    SetPropW(managerGlass, L"LumeGlassSurfaceOwner", manager);
    SetWindowPos(managerGlass, manager, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    ShowWindow(browser, SW_HIDE);
    ShowWindow(app, SW_HIDE);
    SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, flags);
    Check(showDock(false), "refresh above own music/manager window");
    AboveApplication(dock, managerGlass, "same-process manager glass stays below toolbar");
    // Win+D may raise Explorer without minimizing every visible application.
    SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, flags);
    desktop_level::Watcher::ForegroundChanged(host);
    Check(desktop_level::DesktopForeground(host), "receive isolated Show Desktop foreground event");
    Check(WaitFor([&] { return IsWindowVisible(dock.Handle()) && desktop_level::Above(dock.BarHandle(), host); }),
          "desktop activation restores both Dock layers above raised host");
    Check(desktop_level::Above(dock.Handle(), dock.BarHandle()), "Show Desktop preserves Dock pair order");
    // Simulate Show Desktop's own minimization on this isolated desktop. A
    // normal application must not restore the pair; a desktop transition does.
    desktop_level::Watcher::ForegroundChanged(manager);
    ShowWindow(dock.Handle(),SW_MINIMIZE);ShowWindow(dock.BarHandle(),SW_MINIMIZE);
    SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
    Check(IsIconic(dock.Handle())&&IsIconic(dock.BarHandle()),
          "ordinary application foreground does not unminimize desktop Dock layers");
    SetWindowPos(host,HWND_TOP,0,0,0,0,flags);
    desktop_level::Watcher::ForegroundChanged(host);
    Check(WaitFor([&] { return dock.LayersVisible()&&!IsIconic(dock.Handle())&&!IsIconic(dock.BarHandle()); }),
          "desktop activation unminimizes both Dock layers without toggling the component");
    Check(desktop_level::Above(dock.Handle(),dock.BarHandle())&&desktop_level::Above(dock.BarHandle(),host),
          "unminimized Dock retains pair order above the desktop host");
    ShowWindow(dock.Handle(),SW_HIDE);ShowWindow(dock.BarHandle(),SW_HIDE);
    desktop_level::RequestAll();
    Check(WaitFor([&] { return dock.LayersVisible(); }),
          "desktop restack restores a system-hidden Dock pair even when both layers were hidden");
    Toolbar(dock);
    // Other topmost tools may be above the Dock. Never compete with them.
    HWND topmost = Window(L"LumeProbeTopmostOverlay", {0, 0, 100, 40});
    SetWindowPos(topmost, HWND_TOPMOST, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    IdleOrder idle{dock.Handle(), dock.BarHandle()};
    SetWindowSubclass(idle.icons, IdleOrder::Observe, 1, reinterpret_cast<DWORD_PTR>(&idle));
    SetWindowSubclass(idle.bar, IdleOrder::Observe, 1, reinterpret_cast<DWORD_PTR>(&idle));
    // Settle the new overlay's band once before measuring redundant requests.
    // No message pumping in this loop: genuine app/animation transitions are
    // tested separately below and must not be mistaken for no-op restacks.
    SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
    Check(IsWindowVisible(idle.icons)&&IsWindowVisible(idle.bar)&&
          GetWindow(idle.icons,GW_HWNDNEXT)==idle.bar&&desktop_level::Above(idle.bar,host),
          "repeated restack fixture begins visible and correctly ordered above desktop");
    Check(desktop_level::Above(topmost, idle.icons), "restack respects newer topmost overlay");
    const HWND stableAbove=GetWindow(idle.icons,GW_HWNDPREV);
    const HWND stableBelow=GetWindow(idle.bar,GW_HWNDNEXT);
    idle.requests=idle.changes=idle.iconChanges=idle.barChanges=0;
    for (int cycle = 0; cycle < 20; ++cycle) {
        SendMessageW(dock.Handle(), desktop_level::Message(), 0, 0);
        SendMessageW(dock.Handle(), DockDesktopLayer::Message, 0, 0);
        Toolbar(dock);
        Check(desktop_level::Above(dock.BarHandle(), host), "idle Dock stays above desktop");
        Check(IsWindowVisible(idle.icons)&&IsWindowVisible(idle.bar)&&
              GetWindow(idle.icons,GW_HWNDNEXT)==idle.bar&&
              GetWindow(idle.icons,GW_HWNDPREV)==stableAbove&&GetWindow(idle.bar,GW_HWNDNEXT)==stableBelow,
              "repeated desktop and event restacks preserve the visible pair and surrounding order");
    }
    if(idle.iconChanges||idle.barChanges)
        std::printf("redundant restack position messages: icons=%u bar=%u\n",idle.iconChanges,idle.barChanges);
    Check(idle.requests == 0, "stable restacks issue no redundant window placement requests");
    Check(idle.iconChanges==0&&idle.barChanges==0,
          "correctly ordered repeated restacks send no unnecessary icon or bar WM_WINDOWPOSCHANGED");
    DestroyWindow(topmost);
    ShowWindow(manager,SW_HIDE);ShowWindow(managerGlass,SW_HIDE);
    // Changes in the normal application band should not move the toolbar.
    HWND lower = Window(L"LumeProbeLoweredApplication", {0, 0, 100, 40});
    for (int cycle = 0; cycle < 10; ++cycle) {
        SetWindowPos(lower, HWND_BOTTOM, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
        desktop_level::Watcher::ForegroundChanged(lower);
        SendMessageW(dock.Handle(), desktop_level::Message(), 0, 0);
        AboveApplication(dock, lower, "lowered application remains below toolbar");
        ShowWindow(lower, SW_HIDE);
        desktop_level::Watcher::ForegroundChanged(host);
        SendMessageW(dock.Handle(), desktop_level::Message(), 0, 0);
    }
    DestroyWindow(lower);
    RemoveWindowSubclass(idle.icons, IdleOrder::Observe, 1);
    RemoveWindowSubclass(idle.bar, IdleOrder::Observe, 1);
    Check(idle.inversions == 0, "application events never invert icon and glass layers");
    ShowWindow(browser, SW_SHOWMAXIMIZED);
    SetWindowPos(browser, host, 0, 0, 0, 0, flags);
    SendMessageW(dock.Handle(), desktop_level::Message(), 0, 0);
    Check(IsWindowVisible(dock.Handle()) && desktop_level::Above(dock.BarHandle(), host),
          "maximized window behind active desktop does not hide Dock");
    ShowWindow(browser, SW_HIDE);
    // Full-monitor passive layered tools (GPU HUD/cursor overlays) are not
    // fullscreen applications. Their bounds may span every display.
    MONITORINFO overlayMonitor{sizeof(overlayMonitor)};
    Check(GetMonitorInfoW(MonitorFromWindow(dock.BarHandle(),MONITOR_DEFAULTTOPRIMARY),&overlayMonitor),"read overlay monitor");
    HWND passive=Window(L"LumeProbePassiveOverlay",overlayMonitor.rcMonitor);
    for(const DWORD extra:{DWORD{0},DWORD{WS_EX_TRANSPARENT}}){
        SetWindowLongPtrW(passive,GWL_EXSTYLE,WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|extra);
        SetLayeredWindowAttributes(passive,0,1,LWA_ALPHA);
        SetWindowPos(passive,HWND_TOP,0,0,0,0,flags|SWP_SHOWWINDOW);
        SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle()),
              "passive full-monitor overlay must not hide Dock");
    }
    ShowWindow(passive,SW_HIDE);DestroyWindow(passive);
    SetForegroundWindow(manager);
    desktop_level::Watcher::ForegroundChanged(manager);
    SetWindowPos(manager, HWND_TOP, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    SendMessageW(dock.Handle(), desktop_level::Message(), 0, 0);
    Check(IsWindowVisible(dock.Handle()) && IsWindowVisible(dock.BarHandle()), "own manager never hides the Dock pair");
    AboveApplication(dock, manager, "switching back to application preserves toolbar");
    ShowWindow(manager, SW_HIDE); ShowWindow(managerGlass, SW_HIDE);

    SetWindowPos(host, HWND_BOTTOM, 0, 0, 0, 0, flags);
    ShowWindow(browser, SW_SHOWMAXIMIZED);
    Check(showDock(true), "show above maximized browser");
    ShowWindow(browser, SW_MINIMIZE);
    Check(WaitFor([&] { return desktop_level::Above(dock.Handle(), host); }), "minimize returns Dock to desktop");
    ShowWindow(browser, SW_RESTORE);
    SetWindowPos(browser, HWND_BOTTOM, 0, 0, 0, 0, flags);
    AboveApplication(dock, browser, "restored application remains below toolbar");
    ShowWindow(browser, SW_HIDE);
    ShowWindow(app, SW_SHOWNOACTIVATE);
    SetWindowPos(app, HWND_TOPMOST, 0, 0, 0, 0, flags);
    Check(showDock(false), "refresh with topmost application");
    Toolbar(dock);
    ShowWindow(app, SW_HIDE);

    HWND launchpad = Window(L"LumeDockLaunchpad", info.rcWork);
    SetWindowPos(launchpad, HWND_TOP, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    HWND search = Window(L"LumeProbeLaunchpadSearch", {0, 0, 200, 40}, WS_POPUP | WS_VISIBLE, launchpad);
    Check(showDock(true), "show during launchpad interaction");
    Check(desktop_level::Above(dock.Handle(), launchpad) && desktop_level::Above(dock.Handle(), search),
          "launchpad and its owned search do not suppress Dock interaction");
    ShowWindow(browser, SW_SHOWNOACTIVATE);
    SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, flags);
    desktop_level::Watcher::ForegroundChanged(host);
    SendMessageW(dock.Handle(), DockDesktopLayer::Message, 0, 0);
    Check(desktop_level::Above(host, browser) && desktop_level::Above(dock.BarHandle(), host),
          "raised desktop covers browser and keeps Dock above it");
    SetWindowPos(launchpad, HWND_TOP, 0, 0, 0, 0, flags);
    for (const HWND launchpadForeground : {launchpad, search}) {
        desktop_level::Watcher::ForegroundChanged(launchpadForeground);
        SendMessageW(dock.Handle(), DockDesktopLayer::Message, 0, 0);
        Check(desktop_level::Above(dock.Handle(), dock.BarHandle()) && desktop_level::Above(dock.BarHandle(), host),
              "launchpad and its search keep both Dock layers above the raised desktop");
    }
    SetWindowPos(browser, HWND_TOP, 0, 0, 0, 0, flags);
    desktop_level::Watcher::ForegroundChanged(browser);
    SendMessageW(dock.Handle(), DockDesktopLayer::Message, 0, 0);
    AboveApplication(dock, browser, "returning to a browser preserves toolbar");
    DestroyWindow(search); DestroyWindow(launchpad);
    DestroyWindow(view); DestroyWindow(host);
    ShowWindow(browser, SW_SHOWNOACTIVATE);
    Check(showDock(false), "refresh while desktop host is missing");
    AboveApplication(dock, browser, "missing host cannot lower Dock below application");
    host = Window(L"LumeDockApplicationHost", info.rcMonitor);
    view = Window(L"SHELLDLL_DefView", {0, 0, 1, 1}, WS_CHILD, host);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    SetWindowPos(host, HWND_BOTTOM, 0, 0, 0, 0, flags);
    ShowWindow(browser, SW_HIDE);
    Check(WaitFor([&] { return desktop_level::Above(dock.Handle(), host); }), "recreated desktop host restores Dock");
    Check(dock.LayersVisible(), "Dock remains available on desktop");
    {
        using namespace window_layer;
        Context policy;contextReader=[&]{return policy;};Start(false);  // Shell keeps general widget hiding off.
        if (!toolbarOnly) Check(WaitFor([&]{return Surface(dock.BarHandle())!=nullptr;},3000),
              "shell transition fixture waits for its asynchronous material worker");
        const HWND retainedGlass=Surface(dock.BarHandle());
        policy.foreignForeground = true;
        policy.foregroundBounds = info.rcMonitor;
        Update(policy);
        AboveApplication(dock, host, "ordinary window covering the Dock keeps the toolbar visible");
        Check(!ContentOccluded(dock.Handle()) && !ContentOccluded(dock.BarHandle()),
              "ordinary windows do not suspend toolbar rendering");
        Check(!dock.IsTemporarilySummoned(),
              "ordinary toolbar placement never bypasses fullscreen protection");
        for(unsigned cycle=0;cycle<12;++cycle){
            // Grouped taskbar previews can cover a monitor and inherit a
            // notification state from the previously active game. Neither
            // opening the preview nor selecting a window may retire the Dock
            // pair or its asynchronous material worker.
            policy={};policy.foreignForeground=true;policy.fullscreen={info.rcMonitor};
            desktop_context::ApplyForegroundProtection(policy,true,cycle%2?QUNS_RUNNING_D3D_FULL_SCREEN:QUNS_PRESENTATION_MODE);
            Update(policy);SendMessageW(dock.Handle(),desktop_level::Message(),0,0);Pump(20);
            Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle())&&
                  !Suppressed(dock.Handle())&&Surface(dock.BarHandle())==retainedGlass,
                  "grouped taskbar preview preserves both Dock windows and the same material worker");
            policy={};policy.foreignForeground=true;Update(policy);
            SendMessageW(dock.Handle(),desktop_level::Message(),0,0);Pump(20);
            Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle())&&
                  Surface(dock.BarHandle())==retainedGlass,
                  "selecting a window from grouped taskbar preview never recreates the material");
        }
        policy.foreground = browser;
        policy.foreignForeground = true;
        RECT otherDisplay = info.rcMonitor;
        OffsetRect(&otherDisplay, info.rcMonitor.right - info.rcMonitor.left + 4096, 0);
        policy.fullscreen = {otherDisplay};
        Update(policy);
        dock.RefreshDesktopLayer();
        Toolbar(dock);
        policy.fullscreen = {info.rcMonitor};
        Update(policy);
        SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Check(!IsWindowVisible(dock.Handle())&&!IsWindowVisible(dock.BarHandle()),
              "foreground fullscreen protection still hides the Dock pair");
        SetWindowLongPtrW(browser,GWL_STYLE,WS_POPUP);
        SetWindowPos(browser,HWND_TOP,info.rcMonitor.left,info.rcMonitor.top,
            info.rcMonitor.right-info.rcMonitor.left,info.rcMonitor.bottom-info.rcMonitor.top,
            SWP_FRAMECHANGED|SWP_SHOWWINDOW|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        Check(!dock.SummonTemporarily(false) && !IsWindowVisible(dock.Handle()) && !IsWindowVisible(dock.BarHandle()),
              "mouse-edge summon leaves fullscreen protection active for both Dock layers");
        Check(dock.SummonTemporarily(),"temporary summon bypasses fullscreen protection");
        Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle())&&
              (GetWindowLongPtrW(dock.Handle(),GWL_EXSTYLE)&WS_EX_TOPMOST)&&
              (GetWindowLongPtrW(dock.BarHandle(),GWL_EXSTYLE)&WS_EX_TOPMOST)&&
              !Suppressed(dock.Handle())&&!Suppressed(dock.BarHandle())&&
              desktop_level::Above(dock.Handle(),browser)&&desktop_level::Above(dock.BarHandle(),browser),
              "summoned Dock layers rise above the fullscreen browser");
        dock.RestoreDesktopLayer();SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Check(!IsWindowVisible(dock.Handle())&&!IsWindowVisible(dock.BarHandle()),
              "dismissing summon restores fullscreen protection");
        Check(dock.SummonTemporarily(), "a new explicit summon can start after dismissal");
        policy.foreground = app;
        Update(policy);
        dock.RefreshDesktopLayer();
        Check(!IsWindowVisible(dock.Handle()) && !IsWindowVisible(dock.BarHandle()),
              "a summon cannot carry over to a different fullscreen foreground");
        dock.RestoreDesktopLayer();
        ShowWindow(browser,SW_HIDE);
        policy={};Update(policy);
        SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Check(IsWindowVisible(dock.Handle())&&IsWindowVisible(dock.BarHandle()),
              "returning from fullscreen restores Dock without toggling its preference");
        Check(dock.SummonTemporarily(false) && dock.IsTemporarilySummoned(),
              "mouse-edge summon starts a session outside fullscreen");
        Toolbar(dock);
        dock.RestoreDesktopLayer();
        Toolbar(dock);
        policy.foreground = app;
        policy.foreignForeground = true;
        policy.fullscreen = {info.rcMonitor};
        policy.exclusive = true;
        Update(policy);
        SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Check(!IsWindowVisible(dock.Handle())&&!IsWindowVisible(dock.BarHandle()),"exclusive fullscreen protection remains active");
        Check(!dock.SummonTemporarily() && !dock.IsTemporarilySummoned() &&
              !IsWindowVisible(dock.Handle()) && !IsWindowVisible(dock.BarHandle()),
              "even an explicit summon cannot override exclusive protection");
        policy.fullscreen.clear();
        policy.allDisplays = true;
        Update(policy);
        dock.RefreshDesktopLayer();
        Check(!IsWindowVisible(dock.Handle()) && !IsWindowVisible(dock.BarHandle()),
              "exclusive protection without a known monitor covers all displays");
        policy={};Update(policy);SendMessageW(dock.Handle(),desktop_level::Message(),0,0);
        Toolbar(dock);
        Stop();contextReader={};
    }
    if (!toolbarOnly) Check(WaitFor([&] { return Surface(dock.BarHandle())!=nullptr; },3000),
          "real glass is recreated after fullscreen suppression");
    dock.Stop();
    Check(!dock.Visible() && !IsWindow(dock.Handle()), "stop retires windows and event hooks");
    Check(showDock(true), "restart registers a new toolbar family");
    Toolbar(dock);
    dock.Stop();
    using dock_sources::ActivationResult;
    const auto handle = reinterpret_cast<std::uint64_t>(app);
    ShowWindow(app, SW_MINIMIZE);
    const auto firstFocus = dock_sources::FocusWindow(handle);
    Check(firstFocus != ActivationResult::NotFound && WaitFor([&] { return !IsIconic(app); }),
          "preview selection asynchronously restores the selected external window");
    const auto secondFocus = dock_sources::FocusWindow(handle);
    Pump(20);
    Check(secondFocus != ActivationResult::NotFound && !IsIconic(app),
          "selecting the same preview again never minimizes it");
    const dock_sources::ActivationClick focusChanged{nullptr, app};
    Check(dock_sources::ActivateWindow(handle, false, focusChanged) != ActivationResult::NotFound && !IsIconic(app),
          "one Dock click cannot minimize a real window brought forward after mouse-down");
    std::string executable;
    for (const auto& window : dock_sources::ProgramWindows())
        if (window.handle == reinterpret_cast<std::uint64_t>(app)) executable = window.executable;
    Check(!executable.empty() && dock_sources::ProgramWindowsFor(executable).size() == 1,
          "preview provider enumerates the external program window");
    Check(dock_sources::ActivateProgram(executable, false, {}, focusChanged) != ActivationResult::NotFound && !IsIconic(app),
          "a newly focused program click is handled without a second launch or minimize");
    Check(dock_sources::ActivateProgram("C:\\not-a-real-dock-activation-fixture.exe") == ActivationResult::NotFound,
          "only absence of a matching window permits a pinned launch");
    ShowWindow(app, SW_MAXIMIZE);
    Check(IsZoomed(app), "maximize the external test window before restore");
    ShowWindow(app, SW_MINIMIZE);
    Check(IsIconic(app), "external test window is minimized before becoming busy");
    const auto eventName = L"Local\\LumeDockBusyFixture-" + std::to_wstring(appPid);
    HANDLE busy = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    Check(busy != nullptr && PostMessageW(app, WM_APP + 2, 0, 0), "schedule a busy external GUI thread");
    Check(WaitForSingleObject(busy, 1000) == WAIT_OBJECT_0, "foreign GUI thread entered its busy interval");
    CloseHandle(busy);
    const auto start = GetTickCount64();
    const auto activation = dock_sources::ActivateProgram(executable, true);
    Check(GetTickCount64() - start < 1000, "switching a busy window never blocks the Dock on its message pump");
    Check(activation == ActivationResult::Requested || activation == ActivationResult::Denied,
          "a matched but still minimized window is neither absent nor confirmed");
    Check(WaitFor([&] { return !IsIconic(app) && IsZoomed(app); }, 4000),
          "queued restore preserves its previous maximized state after the GUI resumes");
    Check(dock_sources::CloseProgram(executable), "close-window posts WM_CLOSE to the external application");
    Check(WaitForSingleObject(external.process.hProcess, 1500) == WAIT_OBJECT_0, "fixture exits cleanly");
    const auto relaunchRoot = std::filesystem::temp_directory_path() / (L"Glimm-Relaunch-" + std::to_wstring(GetCurrentProcessId()));
    Check(std::filesystem::create_directories(relaunchRoot / L"helper"), "create private relaunch fixture directory");
    wchar_t fixtureImage[32768]{};
    Check(GetModuleFileNameW(nullptr, fixtureImage, ARRAYSIZE(fixtureImage)) != 0, "read fixture image");
    const auto launcher = relaunchRoot / L"launcher.exe", helper = relaunchRoot / L"helper" / L"window.exe";
    std::filesystem::copy_file(fixtureImage, launcher, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(fixtureImage, helper, std::filesystem::copy_options::overwrite_existing);
    const auto checkRelaunch = [&](const std::wstring& command, bool accepted) {
        // The command is a fixture window property, never executed.
        const auto mode = L"--relaunch-fixture \"" + command + L"\"";
        Child child(mode.c_str(), DesktopName(), helper.wstring());
        bool found = false;
        Check(WaitFor([&] {
            for (const auto& running : dock_sources::RunningApps()) {
                if (running.appId != "Glimm.Test.Relaunch" || running.windows.empty() ||
                    !IsIconic(reinterpret_cast<HWND>(running.windows.front()))) continue;
                const bool selected = dock_sources::PathKey(running.iconPath) == dock_sources::PathKey(launcher.u8string()) ||
                    dock_sources::PathKey(running.fallbackIconPath) == dock_sources::PathKey(launcher.u8string());
                found = selected == accepted;
                return true;
            }
            return false;
        }), "find actual minimized relaunch application");
        Check(found, "only a verified simple relaunch executable may supply artwork");
        const HWND relaunchWindow = FindWindowW(L"LumeProbeRelaunchApplication", nullptr);
        DWORD pid = 0;
        Check(relaunchWindow && GetWindowThreadProcessId(relaunchWindow, &pid) && pid == child.process.dwProcessId &&
              PostMessageW(relaunchWindow, WM_CLOSE, 0, 0), "close only relaunch fixture");
        Check(WaitForSingleObject(child.process.hProcess, 1500) == WAIT_OBJECT_0, "relaunch fixture exits");
    };
    checkRelaunch(launcher.wstring(), true);
    checkRelaunch(launcher.wstring() + L" --app-id=test", false);
    std::filesystem::remove_all(relaunchRoot);
    std::puts("PASS: native tiny helper filter and verified relaunch artwork");
    Check(true,"cleanup browser");DestroyWindow(browser);
    Check(true,"cleanup manager glass");DestroyWindow(managerGlass);
    Check(true,"cleanup manager");DestroyWindow(manager);
    Check(true,"cleanup desktop view");DestroyWindow(view);
    Check(true,"cleanup desktop host");DestroyWindow(host);
    Check(true,"cleanup COM apartment");CoUninitialize();
    // Inactive desktops may not produce WGC frames. Live glass visibility is
    // also covered by the existing material/widget layer packaging probes.
    std::printf("dock application layer passed: 40 fullscreen/maximized cycles, real surface samples=%u, visible=%u\n",
                materialSamples, visibleMaterialSamples);
    if(checkpoint){UnmapViewOfFile(checkpoint);checkpoint=nullptr;}if(checkpointMap)CloseHandle(checkpointMap);
    return 0;
}
COLORREF StatusBackdropColor(int phase, int i) {
    return phase==0?RGB(31+i*2,45+i*2,68+i*2):
        phase==1?RGB(224+i*2,230+i,237):i%2?RGB(220,166,95):RGB(25,54,87);
}
// Narrow tiles guarantee several transitions within both a percentage
// label and the longer clock label, independent of locale/font metrics.
int StatusBackdropTile(int phase,LONG x,LONG width) {
    return phase==3?static_cast<int>(x/14):static_cast<int>(std::clamp(x*8/width,0L,7L));
}
LRESULT CALLBACK BackdropProcedure(HWND window,UINT msg,WPARAM w,LPARAM l) {
    if (msg==WM_PAINT) {
        PAINTSTRUCT ps{}; HDC dc=BeginPaint(window,&ps);
        RECT client{};GetClientRect(window,&client);
        const int phase=static_cast<int>(GetWindowLongPtrW(window,GWLP_USERDATA));
        const int count=phase==3?(client.right+13)/14:8;
        for(int i=0;i<count;++i) {
            RECT tile{phase==3?i*14:client.right*i/8,0,
                phase==3?std::min(client.right,LONG((i+1)*14)):client.right*(i+1)/8,client.bottom};
            const HBRUSH brush=CreateSolidBrush(StatusBackdropColor(phase,i));
            FillRect(dc,&tile,brush);DeleteObject(brush);
        }
        EndPaint(window,&ps);
        return 0;
    }
    return DefWindowProcW(window,msg,w,l);
}
std::vector<std::uint32_t> SaveBarBitmap(const std::filesystem::path& path, const RECT& bounds) {
    HDC screen=GetDC(nullptr);
    HDC dc=CreateCompatibleDC(screen);
    const LONG w=bounds.right-bounds.left,h=bounds.bottom-bounds.top;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth=w; bmi.bmiHeader.biHeight=-h;
    bmi.bmiHeader.biPlanes=1; bmi.bmiHeader.biBitCount=32;
    void* data=nullptr;
    HBITMAP dib=CreateDIBSection(dc,&bmi,DIB_RGB_COLORS,&data,nullptr,0);
    Check(dib && data,"create status capture DIB");
    const auto old=SelectObject(dc,dib);
    Check(BitBlt(dc,0,0,w,h,screen,bounds.left,bounds.top,SRCCOPY|CAPTUREBLT),"capture actual composed status bar");
    GdiFlush();
    BITMAPFILEHEADER file{};
    file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);
    file.bfSize=file.bfOffBits+w*h*4;
    std::ofstream output(path,std::ios::binary);
    output.write(reinterpret_cast<const char*>(&file),sizeof(file));
    output.write(reinterpret_cast<const char*>(&bmi.bmiHeader),sizeof(BITMAPINFOHEADER));
    output.write(static_cast<const char*>(data),w*h*4);
    Check(output.good(),"save actual composition screenshot");
    const auto* pixels=static_cast<const std::uint32_t*>(data);
    std::vector<std::uint32_t> result(pixels,pixels+w*h);
    SelectObject(dc,old);DeleteObject(dib);DeleteDC(dc);ReleaseDC(nullptr,screen);
    return result;
}
int StatusBarPreview(bool opaque = false) {
    if(!std::getenv("GITHUB_ACTIONS"))return 1;
    wchar_t runner[32768]{};
    const DWORD length=GetEnvironmentVariableW(L"LUME_STATUS_BAR_PREVIEW",runner,ARRAYSIZE(runner));
    Check(length&&length<ARRAYSIZE(runner),"explicit runner screenshot output");
    Check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"initialize status preview COM");
    const auto theme=WindowsTheme();
    HIGHCONTRASTW contrast{sizeof(contrast)};
    Check(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0)&&
        !(contrast.dwFlags&HCF_HIGHCONTRASTON),"preview runner uses normal contrast");
    Check(theme.transparency!=opaque,"runner explicitly selected requested transparency policy");
    std::filesystem::create_directories(runner);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MONITORINFO info{sizeof(info)};Check(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&info),"status monitor");
    const auto bg=Window(L"GlimmStatusBackdropFixture",info.rcWork);
    SetWindowLongPtrW(bg,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(BackdropProcedure));
    ShowWindow(bg,SW_SHOWNOACTIVATE);UpdateWindow(bg);Pump(100);
    {
        TopStatusBar status;
        DisplayMonitor monitor;monitor.bounds=monitor.work=info.rcWork;monitor.primary=true;monitor.device=L"fixture-light-dark";
        TopStatusLabels sample;sample.networkAvailable=sample.wifiConnected=true;sample.audioAvailable=true;sample.volume=65;
        sample.batteryAvailable=true;sample.batteryPercent=83;
        std::vector<TopStatusBar::Action> clicks;
        Check(status.Apply(GetModuleHandleW(nullptr),{monitor},false,false,
            [&](TopStatusBar::Action action,HWND,RECT){clicks.push_back(action);},[&](HWND){return sample;}),"show current native status presentation");
        status.Observe({});
        HWND bar=nullptr;
        EnumThreadWindows(GetCurrentThreadId(),[](HWND hwnd,LPARAM data)->BOOL{
            wchar_t name[64]{};GetClassNameW(hwnd,name,64);
            if(!wcscmp(name,L"GlimmTopStatusBar")){*reinterpret_cast<HWND*>(data)=hwnd;return FALSE;}return TRUE;
        },reinterpret_cast<LPARAM>(&bar));
        Check(bar&&IsWindowVisible(bar),"current bar visible");
        RECT bounds{};GetWindowRect(bar,&bounds);
        const LONG width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
        Check(width*96/GetDpiForWindow(bar)>=700&&height>=20,"status bar fits runner monitor");
        const auto region=CreateRectRgn(0,0,0,0);Check(region&&GetWindowRgn(bar,region)!=ERROR,"native hit region readback");
        LONG marginX=width-1;
        while(marginX>width/2&&!PtInRegion(region,marginX,1))--marginX;
        marginX-=5;
        Check(marginX>width/2&&PtInRegion(region,marginX,1),"clear sample is inside an actual control's native hit region");
        for(int phase=0;phase<(opaque?1:4);++phase){
            SetWindowLongPtrW(bg,GWLP_USERDATA,phase);InvalidateRect(bg,nullptr,TRUE);UpdateWindow(bg);Pump(150);DwmFlush();
            SendMessageW(bar,WM_TIMER,1,0);Pump(200);DwmFlush();SendMessageW(bar,WM_TIMER,1,0);Pump(120);DwmFlush();
            const auto pixels=SaveBarBitmap(std::filesystem::path(runner)/(opaque?L"opaque.bmp":phase==0?L"dark.bmp":phase==1?L"light.bmp":phase==2?L"mixed.bmp":L"cross-boundary.bmp"),bounds);
            const auto pixelAt=[&](LONG x,LONG y){const auto p=pixels[(y-bounds.top)*width+x-bounds.left];return RGB((p>>16)&255,(p>>8)&255,p&255);};
            const POINT gap{bounds.left+marginX,bounds.top+1};
            Check(GetWindowRgn(bar,region)!=ERROR&&PtInRegion(region,marginX,1),"capture point remains inside native control region");
            const auto background=StatusBackdropColor(phase,StatusBackdropTile(phase,gap.x-info.rcWork.left,info.rcWork.right-info.rcWork.left));
            const auto expected=opaque?RGB((theme.background>>16)&255,(theme.background>>8)&255,theme.background&255):background;
            const auto actual=pixelAt(gap.x,gap.y);
            Check(abs(int(GetRValue(actual))-int(GetRValue(expected)))<=2&&abs(int(GetGValue(actual))-int(GetGValue(expected)))<=2&&
                abs(int(GetBValue(actual))-int(GetBValue(expected)))<=2,opaque?"disabled transparency paints actual theme background inside controls":"clear margin preserves real backdrop pixels inside controls");
            if(opaque)continue;
            unsigned contrastPixels=0,inkPixels=0;
            for(LONG y=bounds.top+5;y<bounds.bottom-4;y+=2)for(LONG x=bounds.right-180;x<bounds.right-16;x+=2){
                const auto pixel=pixelAt(x,y);const auto sampleBackdrop=StatusBackdropColor(phase,StatusBackdropTile(phase,x-info.rcWork.left,info.rcWork.right-info.rcWork.left));
                if(abs(int(GetRValue(pixel))-int(GetRValue(sampleBackdrop)))>40)++contrastPixels;
                const auto nearInk=[&](int r,int g,int b){return abs(int(GetRValue(pixel))-r)<=10&&abs(int(GetGValue(pixel))-g)<=10&&abs(int(GetBValue(pixel))-b)<=10;};
                if(nearInk(22,24,28)||nearInk(250,250,250))++inkPixels;
            }
            Check(contrastPixels>10&& (phase!=3||inkPixels>10),"real native status ink contrasts with background");
        }
        Check(GetWindowRgn(bar,region)!=ERROR,"refresh native hit region");
        Check(!PtInRegion(region,width/2,height/2),"central region stays genuinely pass-through");
        for(LONG x=width-10;x>width/2;x-=2){
            if(!PtInRegion(region,x,height/2))continue;
            SendMessageW(bar,WM_LBUTTONDOWN,0,MAKELPARAM(x,height/2));SendMessageW(bar,WM_LBUTTONUP,0,MAKELPARAM(x,height/2));
        }
        DeleteObject(region);
        for(const auto action:{TopStatusBar::Action::Clock,TopStatusBar::Action::Tray,TopStatusBar::Action::Controls,TopStatusBar::Action::Input,
                               TopStatusBar::Action::Volume,TopStatusBar::Action::Battery,TopStatusBar::Action::Network})
            Check(std::find(clicks.begin(),clicks.end(),action)!=clicks.end(),"each status control has its own action");
        status.Stop();
    }
    DestroyWindow(bg);CoUninitialize();std::puts("Current top status bar contrast and transparency verified");return 0;
}
}  // namespace
int wmain(int argc, wchar_t** argv) {
    if(argc>1&&wcscmp(argv[1],L"--status-preview")==0)return StatusBarPreview(argc>2&&wcscmp(argv[2],L"--opaque")==0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 && wcscmp(argv[1], L"--live-material") == 0) return LiveMaterial();
    if (argc > 1 && wcscmp(argv[1], L"--live-idle") == 0) return LiveIdle(false);
    if (argc > 1 && wcscmp(argv[1], L"--live-idle-fixture") == 0) return LiveIdle(true);
    if (argc > 1 && wcscmp(argv[1], L"--live-idle-frosted") == 0) return LiveIdle(true, true);
    if (argc > 2 && wcscmp(argv[1], L"--relaunch-fixture") == 0) {
        Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "relaunch fixture COM");
        const HWND window = Window(L"LumeProbeRelaunchApplication", {100, 100, 800, 600}, WS_OVERLAPPEDWINDOW);
        using Microsoft::WRL::ComPtr;
        ComPtr<IPropertyStore> store;
        Check(SUCCEEDED(SHGetPropertyStoreForWindow(window, IID_PPV_ARGS(&store))), "window application identity store");
        for (const auto& property : {std::pair<const PROPERTYKEY*, const wchar_t*>{&PKEY_AppUserModel_ID, L"Glimm.Test.Relaunch"},
                                     {&PKEY_AppUserModel_RelaunchCommand, argv[2]}}) {
            PROPVARIANT value{};
            Check(SUCCEEDED(InitPropVariantFromString(property.second, &value)) &&
                  SUCCEEDED(store->SetValue(*property.first, value)), "publish actual window relaunch identity");
            PropVariantClear(&value);
        }
        ShowWindow(window, SW_SHOWMINNOACTIVE);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
        store.Reset();
        CoUninitialize();
        return 0;
    }
    if (argc > 1 && wcscmp(argv[1], L"--application") == 0) {
        Window(L"LumeProbeExternalApplication", {0, 0, 800, 600}, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
        return 0;
    }
    const bool toolbarOnly = argc > 1 && wcscmp(argv[1], L"--toolbar-only") == 0;
    if (argc > 1 && wcscmp(argv[1], L"--scenario") == 0)
        return Scenario(argc > 2 && wcscmp(argv[2], L"--toolbar-only") == 0);
    const std::wstring name = L"LumeDockApplicationTest-" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    Check(desktop != nullptr, "create isolated desktop");
    DWORD code = 1;
    {
        const auto checkpointName=L"Local\\LumeLayerCheckpoint-"+std::to_wstring(GetCurrentProcessId());
        HANDLE map=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,512,checkpointName.c_str());
        char* last=map?static_cast<char*>(MapViewOfFile(map,FILE_MAP_READ,0,0,512)):nullptr;
        SetEnvironmentVariableW(L"LUME_TEST_LAYER_CHECKPOINT",checkpointName.c_str());
        Child scenario(toolbarOnly ? L"--scenario --toolbar-only" : L"--scenario", std::wstring(L"WinSta0\\") + name);
        SetEnvironmentVariableW(L"LUME_TEST_LAYER_CHECKPOINT",nullptr);
        const bool finished=WaitForSingleObject(scenario.process.hProcess, 25000) == WAIT_OBJECT_0;
        if(!finished&&last)std::fprintf(stderr,"last scenario checkpoint: %s\n",last);
        if(last)UnmapViewOfFile(last);if(map)CloseHandle(map);
        Check(finished, "scenario finishes within timeout");
        Check(GetExitCodeProcess(scenario.process.hProcess, &code), "read scenario result");
    }
    CloseDesktop(desktop);
    return static_cast<int>(code);
}
