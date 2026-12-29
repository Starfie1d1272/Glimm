#include "platform/windows/dock/window_tray.h"
#include "platform/windows/dock/window_icon_schedule.h"
#include "platform/windows/organizer/organizer_text.h"
#include "vendor/nlohmann/json.hpp"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace {
using namespace lume::platform::windows;
void Check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
struct Files final : lume::settings::IFileStore {
    std::map<std::string, std::string> data;
    bool allowCreate = true;
    bool Read(const std::string& path, std::string& out) const override {
        const auto i = data.find(path);
        if (i == data.end()) return false;
        out = i->second; return true;
    }
    bool Exists(const std::string& path) const override { return data.count(path) != 0; }
    bool CreateNew(const std::string& path, const std::string& text) override {
        return allowCreate && data.emplace(path, text).second;
    }
    bool Write(const std::string& path, const std::string& text) override {
        data[path] = text; return true;
    }
    bool Rename(const std::string& from, const std::string& to) override {
        const auto i = data.find(from);
        if (i == data.end()) return false;
        data[to] = std::move(i->second); data.erase(i); return true;
    }
    bool Remove(const std::string& path) override { data.erase(path); return true; }
};
bool WaitFor(const std::function<bool()>& ready, DWORD timeout = 5000) {
    const auto start = GetTickCount64();
    do {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (ready()) return true;
        Sleep(10);
    } while (GetTickCount64() - start < timeout);
    return false;
}
constexpr wchar_t FixtureClass[] = L"Glimm.WindowTray.Fixture";
bool slow = false, noIcon = false, delayOnIcon = false, delayScheduled = false;
LRESULT CALLBACK FixtureProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_GETICON) {
        if (slow) Sleep(1200);
        if (noIcon) return 0;
        if (delayOnIcon && !delayScheduled) {
            delayScheduled = true; PostMessageW(hwnd, WM_APP + 42, 0, 0);
        }
        return reinterpret_cast<LRESULT>(LoadIconW(nullptr, IDI_WARNING));
    }
    if (message == WM_APP + 42) { Sleep(3500); return 0; }
    if (message == WM_CLOSE || message == WM_TIMER) { DestroyWindow(hwnd); return 0; }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, message, w, l);
}
int Fixture(bool slowFixture, bool empty = false, bool delayed = false) {
    slow = slowFixture; noIcon = empty; delayOnIcon = delayed;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = instance; wc.lpfnWndProc = FixtureProc; wc.lpszClassName = FixtureClass;
    if (!RegisterClassW(&wc)) return 1;
    // New process, non-activating offscreen fixture only. No real application
    // or other windows are inspected/changed by these automated cases.
    const auto left = GetSystemMetrics(SM_XVIRTUALSCREEN) - 500;
    const auto top = GetSystemMetrics(SM_YVIRTUALSCREEN) - 500;
    const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, FixtureClass, L"Glimm tray test window",
        WS_OVERLAPPEDWINDOW, left, top, 150, 120, nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetTimer(hwnd, 1, 30000, nullptr);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
struct Child {
    PROCESS_INFORMATION process{};
    HWND window = nullptr;
    explicit Child(bool hung = false, bool empty = false, bool delayed = false) {
        std::wstring path(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        Check(size && size < path.size(), "fixture executable");
        path.resize(size);
        auto command = L"\"" + path + L"\" " + (hung ? L"--fixture-slow" : empty ? L"--fixture-empty" : delayed ? L"--fixture-delay" : L"--fixture");
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        Check(CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE, "launch fixture");
        Check(WaitFor([&] {
            EnumWindows([](HWND hwnd, LPARAM l) -> BOOL {
                auto& self = *reinterpret_cast<Child*>(l);
                DWORD pid = 0; GetWindowThreadProcessId(hwnd, &pid);
                wchar_t name[64]{};
                if (pid == self.process.dwProcessId && GetClassNameW(hwnd, name, 64) &&
                    !wcscmp(name, FixtureClass) && IsWindowVisible(hwnd)) self.window = hwnd;
                return self.window ? FALSE : TRUE;
            }, reinterpret_cast<LPARAM>(this));
            return window != nullptr;
        }), "fixture window visible");
    }
    void Close() {
        if (window) { PostMessageW(window, WM_CLOSE, 0, 0); window = nullptr; }
        if (process.hProcess) {
            WaitForSingleObject(process.hProcess, 5000);
            CloseHandle(process.hThread); CloseHandle(process.hProcess); process = {};
        }
    }
    ~Child() { Close(); }
};
std::string Journal(const DockWindowIdentity& identity, std::wstring_view marker, bool pending = true) {
    return nlohmann::json{{"version", 2}, {"windows", nlohmann::json::array({
        {{"window", identity.handle}, {"pid", identity.process}, {"thread", identity.thread},
         {"created", identity.processCreated}, {"marker", OrganizerUtf8(marker)}, {"hidePending", pending}}})}}.dump();
}
void Recovery() {
    Child child;
    const auto identity = IdentifyDockWindow(child.window);
    Check(identity.has_value(), "identify actual fixture");
    const std::wstring marker = L"Glimm.Dock.Tray.{29C10E6A-7209-4F55-B8B2-D3EBA421D199}";
    Check(SetPropW(child.window, marker.c_str(), reinterpret_cast<HANDLE>(1)) != FALSE, "recovery marker");
    Check(ShowWindowAsync(child.window, SW_HIDE) && WaitFor([&] { return !IsWindowVisible(child.window); }), "simulate prior hide");
    Files files;
    auto stale = *identity; ++stale.processCreated;
    files.Write("journal", Journal(stale, marker));
    {
        WindowTray tray(GetModuleHandleW(nullptr), files, "journal");
        Check(!IsWindowVisible(child.window), "stale identity must not show another window");
    }
    Check(GetPropW(child.window, marker.c_str()) == reinterpret_cast<HANDLE>(1), "stale recovery leaves foreign marker alone");
    files.Write("journal", Journal(*identity, marker));
    {
        WindowTray tray(GetModuleHandleW(nullptr), files, "journal");
        Check(WaitFor([&] { return IsWindowVisible(child.window) && IsIconic(child.window) && !files.Exists("journal"); }),
            "crash recovery restores original window and retires durable record");
    }
    Check(!GetPropW(child.window, marker.c_str()), "recovery removes marker");
}
bool Pending(const Files& files) {
    const auto it = files.data.find("journal");
    return it != files.data.end() && nlohmann::json::parse(it->second).at("windows").at(0).at("hidePending").get<bool>();
}
struct TrayPort {
    HWND owner = nullptr;
    UINT id = 0;
    bool failAdds = false;
    BOOL operator()(DWORD command, NOTIFYICONDATAW* data) {
        if (command == NIM_ADD) { owner = data->hWnd; id = data->uID; return failAdds ? FALSE : TRUE; }
        return TRUE;
    }
};
void DelayedHide() {
    Child child(false, false, true);
    Files files; TrayPort port;
    WindowTray tray(GetModuleHandleW(nullptr), files, "journal", {}, [&](DWORD c, NOTIFYICONDATAW* d) { return port(c, d); });
    Check(tray.Hide(child.window, true), "delayed hide queued");
    Check(WaitFor([&] { return Pending(files) && IsWindowVisible(child.window); }), "hide durable before blocked window responds");
    WaitFor([] { return false; }, 1700);
    Check(Pending(files) && IsWindowVisible(child.window), "late hide retains journal past former 1.5s timeout");
    Check(port.owner && port.id, "recovery entry remains reachable");
    PostMessageW(port.owner, WM_APP + 0x700, port.id, WM_LBUTTONUP);
    Check(WaitFor([&] { return !files.Exists("journal") && IsWindowVisible(child.window); }, 7000),
        "requested restore waits for delayed hide then actual visibility");
}
void RetryRecovered() {
    Child child;
    const auto identity = IdentifyDockWindow(child.window);
    Check(identity.has_value(), "retry identity");
    const std::wstring marker = L"Glimm.Dock.Tray.{29C10E6A-7209-4F55-B8B2-D3EBA421D197}";
    Check(SetPropW(child.window, marker.c_str(), reinterpret_cast<HANDLE>(1)) != FALSE, "retry marker");
    Files files; TrayPort port;
    files.Write("journal", Journal(*identity, marker));
    WindowTray tray(GetModuleHandleW(nullptr), files, "journal", {}, [&](DWORD c, NOTIFYICONDATAW* d) { return port(c, d); });
    Check(tray.Hide(child.window, true), "explicit retry of preexisting visible unresolved record");
    Check(WaitFor([&] { return !IsWindowVisible(child.window) && IsIconic(child.window) && !Pending(files); }),
          "synchronous ordered minimize and hide completes recovered record");
    Check(port.owner && port.id && GetPropW(child.window, marker.c_str()) == reinterpret_cast<HANDLE>(1),
          "reuse exact durable marker and create one tray icon");
    PostMessageW(port.owner, WM_APP + 0x700, port.id, WM_LBUTTONUP);
    Check(WaitFor([&] { return IsWindowVisible(child.window) && !IsIconic(child.window) && !files.Exists("journal"); }),
          "synchronous show and restore resolves exact original window");
}
void RejectedHide() {
    Child child;
    Files files; TrayPort port; int failures = 0;
    WindowTray tray(GetModuleHandleW(nullptr), files, "journal", [&] { ++failures; },
        [&](DWORD c, NOTIFYICONDATAW* d) { return port(c, d); },
        [](HWND hwnd, int command) -> BOOL {
            if (command == SW_MINIMIZE) { Sleep(800); return TRUE; }
            if (command == SW_HIDE) return TRUE; // completed but ineffective
            return ShowWindow(hwnd, command);
        });
    Check(tray.Hide(child.window, true), "attempt rejected hide");
    Check(WaitFor([&] { return failures == 1 && !files.Exists("journal"); }),
          "completed visible hide failure retires tray record");
    Check(IsWindowVisible(child.window), "failed hide leaves original visible");
    Check(tray.Hide(child.window, true), "retry after completed rejection");
    Check(WaitFor([&] { return port.owner && port.id && Pending(files); }), "retry registered");
    PostMessageW(port.owner, WM_APP + 0x700, port.id, WM_LBUTTONUP);
    Check(WaitFor([&] { return failures == 2 && !files.Exists("journal") && IsWindowVisible(child.window); }),
          "restore requested while failed hide pending is not stranded");
}
void PendingStartup() {
    Child child;
    const auto identity = IdentifyDockWindow(child.window);
    Check(identity.has_value(), "startup pending identity");
    const std::wstring marker = L"Glimm.Dock.Tray.{29C10E6A-7209-4F55-B8B2-D3EBA421D198}";
    Check(SetPropW(child.window, marker.c_str(), reinterpret_cast<HANDLE>(1)) != FALSE, "startup marker");
    Files files; files.Write("journal", Journal(*identity, marker));
    {
        WindowTray recovery(GetModuleHandleW(nullptr), files, "journal");
        WaitFor([] { return false; }, 700);
        Check(Pending(files) && IsWindowVisible(child.window), "restart does not discard currently visible pending hide");
        Check(ShowWindowAsync(child.window, SW_SHOWMINNOACTIVE) && ShowWindowAsync(child.window, SW_HIDE),
            "simulate late queued hide");
        Check(WaitFor([&] { return !files.Exists("journal") && IsWindowVisible(child.window) && IsIconic(child.window); }),
            "restart catches late hide and recovers same window");
    }
}
void PendingExit() {
    Child child(false, false, true);
    Files files; TrayPort port;
    {
        WindowTray tray(GetModuleHandleW(nullptr), files, "journal", {}, [&](DWORD c, NOTIFYICONDATAW* d) { return port(c, d); });
        Check(tray.Hide(child.window, true), "exit pending hide queued");
        Check(WaitFor([&] { return Pending(files) && IsWindowVisible(child.window); }), "exit pending durable");
        tray.RestoreAll();
        Check(Pending(files), "exit keeps pending recovery record");
    }
    {
        WindowTray recovery(GetModuleHandleW(nullptr), files, "journal");
        Check(Pending(files), "new startup does not discard visible pending record");
        WaitFor([] { return false; }, 4000);
        Check(IsWindowVisible(child.window), "late hide on exit does not strand target");
        child.Close();
        Check(WaitFor([&] { return !files.Exists("journal"); }), "closed target retires pending record");
    }
}
void ExplorerFailure() {
    Child child;
    Files files; TrayPort port;
    WindowTray tray(GetModuleHandleW(nullptr), files, "journal", {}, [&](DWORD c, NOTIFYICONDATAW* d) { return port(c, d); });
    Check(tray.Hide(child.window, true), "Explorer case queued");
    Check(WaitFor([&] { return files.Exists("journal") && !Pending(files) && !IsWindowVisible(child.window); }), "Explorer case hide confirmed");
    port.failAdds = true;
    PostMessageW(port.owner, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    Check(WaitFor([&] { return !files.Exists("journal") && IsWindowVisible(child.window); }),
        "failed notification rebuild restores original window");
}
void FairSchedule() {
    std::vector<WindowIconRequest> candidates;
    for (int i = 0; i < 8; ++i) candidates.push_back({"failed-" + std::to_string(i), 1000, false});
    candidates.push_back({"untested", 0, false});
    candidates.push_back({"recent-good", 1000, true});
    const auto selected = DueWindowIcons(candidates, 10000, 4);
    Check(selected.size() == 4 && selected.front() == "untested" &&
        std::find(selected.begin(), selected.end(), "recent-good") == selected.end(),
        "untested identity is not starved by eight expired failed lookups");
}
void Icon() {
    Child child;
    auto icon = ReadWindowIcon(child.window);
    Check(icon && icon->icon.get() && icon->bitmap && icon->bitmap->width && icon->bitmap->height, "actual HWND icon");
    child.Close();
    ICONINFO info{};
    Check(GetIconInfo(icon->icon.get(), &info) != FALSE, "owned icon survives original window/process exit");
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (info.hbmColor) DeleteObject(info.hbmColor);
    Child empty(false, true);
    Check(!ReadWindowIcon(empty.window), "empty icon must not invent generic artwork");
    Child hung(true);
    const auto start = GetTickCount64();
    Check(!ReadWindowIcon(hung.window) && GetTickCount64() - start < 650, "bounded hung icon lookup");
}
void TraySmoke() {
    Child child;
    Files files; bool failed = false;
    files.allowCreate = false;
    {
        WindowTray denied(GetModuleHandleW(nullptr), files, "journal", [&] { failed = true; });
        Check(denied.Hide(child.window, true), "journal failure trial queued");
        Check(WaitFor([&] { return failed; }) && IsWindowVisible(child.window) && !files.Exists("journal"),
            "cannot hide when durable recovery record fails");
    }
    failed = false; files.allowCreate = true;
    {
        WindowTray tray(GetModuleHandleW(nullptr), files, "journal", [&] { failed = true; });
        Check(tray.Hide(child.window, true), "real Shell tray command queued");
        Check(WaitFor([&] { return failed || (!IsWindowVisible(child.window) && IsIconic(child.window)); }), "tray command resolves");
        Check(!failed && !IsWindowVisible(child.window) && IsIconic(child.window) && files.Exists("journal"), "real Shell notification precedes durable hide");
        Check(IdentifyDockWindow(child.window).has_value(), "same target alive while hidden");
        tray.RestoreAll();
    }
    Check(WaitFor([&] { return IsWindowVisible(child.window) && IsIconic(child.window); }), "shutdown restores visible minimized fixture");
    { WindowTray recovery(GetModuleHandleW(nullptr), files, "journal"); }
    Check(!files.Exists("journal"), "journal retired after restoration");
}
}
int wmain(int argc, wchar_t** argv) {
    // Optional read-only actual desktop probe; never changes an application.
    if (argc == 3 && !wcscmp(argv[1], L"--live-title")) {
        struct Match { const wchar_t* title; HWND hwnd = nullptr; unsigned count = 0; } match{argv[2]};
        EnumWindows([](HWND hwnd, LPARAM l) -> BOOL {
            auto& m = *reinterpret_cast<Match*>(l);
            wchar_t text[512]{};
            GetWindowTextW(hwnd, text, 512);
            if (!wcscmp(text, m.title)) { m.hwnd = hwnd; ++m.count; }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&match));
        Check(match.count == 1, "exact live title unique");
        const auto icon = ReadWindowIcon(match.hwnd);
        Check(icon && icon->bitmap, "actual live icon pixels");
        std::printf("live HWND icon %ux%u, %zu pixels\n", icon->bitmap->width,
                    icon->bitmap->height, icon->bitmap->pixels.size());
        return 0;
    }
    if (argc > 1 && !wcscmp(argv[1], L"--fixture")) return Fixture(false);
    if (argc > 1 && !wcscmp(argv[1], L"--fixture-slow")) return Fixture(true);
    if (argc > 1 && !wcscmp(argv[1], L"--fixture-empty")) return Fixture(false, true);
    if (argc > 1 && !wcscmp(argv[1], L"--fixture-delay")) return Fixture(false, false, true);
    if (argc > 1 && !wcscmp(argv[1], L"--tray-smoke")) { TraySmoke(); return 0; }
    Icon(); Recovery(); DelayedHide(); RetryRecovered(); RejectedHide(); PendingStartup(); PendingExit(); ExplorerFailure(); FairSchedule(); return 0;
}