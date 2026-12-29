#include "platform/windows/dock/window_tray.h"
#include "platform/windows/organizer/organizer_text.h"
#include <shellapi.h>
#include <objbase.h>
#include "vendor/nlohmann/json.hpp"
#include <algorithm>
#include <array>
#include <utility>
#include <vector>
#include <chrono>

namespace lume::platform::windows {
namespace {
constexpr wchar_t TrayClass[] = L"Glimm.Dock.WindowTray";
constexpr wchar_t MarkerPrefix[] = L"Glimm.Dock.Tray.";
constexpr UINT TrayMessage = WM_APP + 0x700;
constexpr UINT_PTR PollTimer = 1;
constexpr std::size_t MaxEntries = 32, MaxJournalBytes = 32 * 1024;
constexpr UINT RestoreCommand = 1, CloseCommand = 2;
constexpr auto MarkerValue = static_cast<ULONG_PTR>(1);

HWND Handle(const DockWindowIdentity& value) {
    return reinterpret_cast<HWND>(static_cast<ULONG_PTR>(value.handle));
}
std::wstring Marker() {
    GUID id{};
    std::array<wchar_t, 40> text{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text.data(), static_cast<int>(text.size()))) return {};
    return std::wstring(MarkerPrefix) + text.data();
}
bool ValidMarker(std::wstring_view value) {
    const std::wstring_view prefix(MarkerPrefix);
    if (value.size() != prefix.size() + 38 || value.substr(0, prefix.size()) != prefix) return false;
    GUID parsed{};
    const std::wstring guid(value.substr(prefix.size()));
    return SUCCEEDED(CLSIDFromString(guid.c_str(), &parsed));
}
bool SameWindow(const DockWindowIdentity& value, const std::wstring& marker) {
    const auto hwnd = Handle(value);
    if (!ValidMarker(marker) || GetPropW(hwnd, marker.c_str()) != reinterpret_cast<HANDLE>(MarkerValue)) return false;
    const auto current = IdentifyDockWindow(hwnd);
    return current && *current == value;
}
bool Eligible(HWND hwnd) {
    return hwnd && IsWindowVisible(hwnd) && !IsHungAppWindow(hwnd) && GetAncestor(hwnd, GA_ROOT) == hwnd;
}
}

std::optional<DockWindowIdentity> IdentifyDockWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return {};
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
    if (!thread || !pid) return {};
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool valid = GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(process);
    if (!valid) return {};
    const auto ticks = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    return DockWindowIdentity{reinterpret_cast<std::uintptr_t>(hwnd), ticks, pid, thread};
}

WindowTray::WindowTray(HINSTANCE instance, settings::IFileStore& files, std::string path, std::function<void()> failed)
    : instance_(instance), files_(files), path_(std::move(path)), failed_(std::move(failed)) { Recover(); }
WindowTray::~WindowTray() { RestoreAll(); }

bool WindowTray::Create() {
    if (window_) return true;
    WNDCLASSW wc{};
    wc.hInstance = instance_; wc.lpfnWndProc = WindowProc; wc.lpszClassName = TrayClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // A hidden top-level window receives Explorer's TaskbarCreated broadcast.
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, TrayClass, L"Glimm minimized windows", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, instance_, this);
    if (!window_) return false;
    if (SetTimer(window_, PollTimer, 500, nullptr)) return true;
    DestroyWindow(window_); window_ = nullptr; return false;
}

bool WindowTray::Save() {
    if (blocked_ || path_.empty()) return false;
    const auto presence = files_.Inspect(path_);
    if (presence != settings::FilePresence::Regular && presence != settings::FilePresence::Missing) return false;
    if (entries_.empty()) return files_.RemoveRegular(path_);
    auto records = nlohmann::json::array();
    for (const auto& [id, entry] : entries_) {
        const auto& v = entry.identity;
        records.push_back({{"window", v.handle}, {"pid", v.process}, {"thread", v.thread},
            {"created", v.processCreated}, {"marker", OrganizerUtf8(entry.marker)}});
    }
    const auto text = nlohmann::json{{"version", 1}, {"windows", records}}.dump();
    const auto suffix = Marker();
    if (suffix.empty() || text.size() > MaxJournalBytes) return false;
    const auto temporary = path_ + ".tmp-" + OrganizerUtf8(suffix);
    if (!files_.CreateNew(temporary, text)) return false;
    if (files_.Rename(temporary, path_)) return true;
    files_.RemoveRegular(temporary);
    return false;
}

void WindowTray::Recover() {
    if (path_.empty()) { blocked_ = true; return; }
    const auto presence = files_.Inspect(path_);
    if (presence == settings::FilePresence::Missing) return;
    std::string text;
    if (presence != settings::FilePresence::Regular || !files_.ReadBounded(path_, MaxJournalBytes, text)) {
        blocked_ = true; return;
    }
    try {
        const auto record = nlohmann::json::parse(text);
        if (record.at("version") != 1 || !record.at("windows").is_array() ||
            record.at("windows").size() > MaxEntries) { blocked_ = true; return; }
        for (const auto& item : record.at("windows")) {
            DockWindowIdentity value{item.at("window").get<std::uint64_t>(), item.at("created").get<std::uint64_t>(),
                item.at("pid").get<DWORD>(), item.at("thread").get<DWORD>()};
            const auto marker = OrganizerWide(item.at("marker").get<std::string>());
            if (!ValidMarker(marker)) { blocked_ = true; entries_.clear(); return; }
            if (!SameWindow(value, marker)) continue;
            Entry entry; entry.identity = value; entry.marker = marker;
            entry.restoring = true;
            entries_.emplace(nextId_++, std::move(entry));
        }
    } catch (...) { blocked_ = true; entries_.clear(); return; }
    // Never re-hide a recovered window. A previously hidden window is made
    // visible and minimized, even when Glimm was restarted with Dock disabled.
    if (!entries_.empty()) {
        Create();
        for (const auto& [id, entry] : entries_) {
            if (SameWindow(entry.identity, entry.marker)) ShowWindowAsync(Handle(entry.identity), SW_SHOWMINNOACTIVE);
        }
        Poll();
    } else Save();
}

bool WindowTray::AddIcon(UINT id, const Entry& entry) {
    if (!window_ || !entry.icon) return false;
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data); data.hWnd = window_; data.uID = id;
    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; data.uCallbackMessage = TrayMessage;
    data.hIcon = entry.icon->icon.get();
    lstrcpynW(data.szTip, entry.title.c_str(), static_cast<int>(std::size(data.szTip)));
    return Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}
void WindowTray::DeleteIcon(UINT id) {
    if (!window_) return;
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data); data.hWnd = window_; data.uID = id;
    Shell_NotifyIconW(NIM_DELETE, &data);
}
void WindowTray::Remove(UINT id) {
    const auto found = entries_.find(id);
    if (found == entries_.end()) return;
    if (SameWindow(found->second.identity, found->second.marker))
        RemovePropW(Handle(found->second.identity), found->second.marker.c_str());
    DeleteIcon(id); entries_.erase(found);
    // A failed removal leaves a harmless stale journal; its marker is gone.
    Save();
}

bool WindowTray::Hide(HWND hwnd, bool english) {
    if (blocked_ || stopped_ || entries_.size() >= MaxEntries || !Eligible(hwnd) ||
        std::any_of(entries_.begin(), entries_.end(), [hwnd](const auto& entry) {
            return Handle(entry.second.identity) == hwnd;
        })) return false;
    const auto identity = IdentifyDockWindow(hwnd);
    if (!identity || identity->process == GetCurrentProcessId() || pending_.valid() || !Create()) return false;
    pendingIdentity_ = *identity; pendingEnglish_ = english;
    try { pending_ = std::async(std::launch::async, [hwnd] { return ReadWindowIcon(hwnd); }); }
    catch (...) { return false; }
    return true;
}

bool WindowTray::CompleteHide(DockWindowIdentity identity, std::optional<WindowIcon> icon, bool english) {
    const HWND hwnd = Handle(identity);
    if (stopped_ || !icon || !Eligible(hwnd) || IdentifyDockWindow(hwnd) != identity) return false;
    Entry entry; entry.identity = identity; entry.marker = Marker();
    std::array<wchar_t, 256> title{};
    GetWindowTextW(hwnd, title.data(), static_cast<int>(title.size()));
    if (!title[0] || entry.marker.empty()) return false;
    entry.title = title.data(); entry.icon = std::move(icon); entry.english = english;
    WINDOWPLACEMENT placement{}; placement.length = sizeof(placement);
    entry.wasMaximized = IsZoomed(hwnd) || (GetWindowPlacement(hwnd, &placement) &&
        (placement.flags & WPF_RESTORETOMAXIMIZED));
    if (!SetPropW(hwnd, entry.marker.c_str(), reinterpret_cast<HANDLE>(MarkerValue))) return false;
    const auto id = nextId_++;
    auto& stored = entries_.emplace(id, std::move(entry)).first->second;
    if (!AddIcon(id, stored) || !Save()) { Remove(id); return false; }
    // Both the visible tray entry and durable recovery record exist before
    // changing the foreign window. Never post WM_CLOSE during minimization.
    stored.requestedAt = GetTickCount64();
    if (!SameWindow(stored.identity, stored.marker) ||
        !ShowWindowAsync(hwnd, SW_SHOWMINNOACTIVE) || !ShowWindowAsync(hwnd, SW_HIDE)) {
        Remove(id); return false;
    }
    return true;
}

void WindowTray::Restore(UINT id, bool activate, bool close) {
    const auto found = entries_.find(id);
    if (found == entries_.end()) return;
    auto& entry = found->second;
    const HWND hwnd = Handle(entry.identity);
    if (!SameWindow(entry.identity, entry.marker)) { Remove(id); return; }
    entry.restoring = true; entry.closeAfterRestore = close; entry.activateAfterRestore = activate; entry.requestedAt = GetTickCount64();
    // User chooses Restore or Close explicitly. Closing first shows the
    // original window so any application-owned save prompt remains reachable.
    if (activate || close) {
        ShowWindowAsync(hwnd, entry.wasMaximized ? SW_SHOWMAXIMIZED : SW_RESTORE);
        SetForegroundWindow(hwnd);
    } else ShowWindowAsync(hwnd, SW_SHOWMINNOACTIVE);
}
void WindowTray::Poll() {
    if (!stopped_ && pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        bool success = false;
        try { success = CompleteHide(pendingIdentity_, pending_.get(), pendingEnglish_); }
        catch (...) {}
        if (!success && failed_) failed_();
    }
    std::vector<UINT> removed;
    const auto now = GetTickCount64();
    for (auto& [id, entry] : entries_) {
        const HWND hwnd = Handle(entry.identity);
        if (!SameWindow(entry.identity, entry.marker)) { removed.push_back(id); continue; }
        if (entry.restoring) {
            if (!IsWindowVisible(hwnd)) {
                if (now - entry.requestedAt >= 3000 && !IsHungAppWindow(hwnd)) {
                    entry.requestedAt = now; ShowWindowAsync(hwnd, SW_SHOWMINNOACTIVE);
                }
                continue;
            }
            if (entry.activateAfterRestore && !IsIconic(hwnd)) SetForegroundWindow(hwnd);
            if (entry.closeAfterRestore) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            removed.push_back(id);
        } else if (!IsWindowVisible(hwnd) && IsIconic(hwnd)) {
            entry.hiddenConfirmed = true;
        } else if (now - entry.requestedAt > 1500) {
            // A failed minimize/hide or an app that shows itself is not
            // forced offscreen. Never leave an unminimized hidden window.
            if (!IsWindowVisible(hwnd)) Restore(id, false, false);
            else removed.push_back(id);
            if (!entry.hiddenConfirmed && failed_) failed_();
        }
    }
    for (const auto id : removed) Remove(id);
}

void WindowTray::RestoreAll() {
    if (stopped_) return;
    stopped_ = true;
    for (auto& [id, entry] : entries_) {
        entry.restoring = true; entry.closeAfterRestore = false; entry.activateAfterRestore = false;
        if (SameWindow(entry.identity, entry.marker)) ShowWindowAsync(Handle(entry.identity), SW_SHOWMINNOACTIVE);
    }
    for (unsigned attempt = 0; attempt < 20 && !entries_.empty(); ++attempt) {
        Poll();
        if (!entries_.empty()) Sleep(10);
    }
    // Leave journal entries for any async restoration that has not yet
    // become visible; the next Glimm start will retry with marker checks.
    for (const auto& [id, entry] : entries_) DeleteIcon(id);
    if (window_) { KillTimer(window_, PollTimer); DestroyWindow(window_); window_ = nullptr; }
}

LRESULT CALLBACK WindowTray::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self = reinterpret_cast<WindowTray*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
    if (message == RegisterWindowMessageW(L"TaskbarCreated")) {
        for (const auto& [id, entry] : self->entries_)
            if (entry.icon && !self->AddIcon(id, entry)) self->Restore(id, false, false);
        return 0;
    }
    if (message == WM_TIMER && wparam == PollTimer) { self->Poll(); return 0; }
    if (message == TrayMessage) {
        const auto id = static_cast<UINT>(wparam);
        if (!self->entries_.count(id)) return 0;
        if (lparam == WM_LBUTTONUP || lparam == WM_LBUTTONDBLCLK)
            self->Restore(id, true, false);
        else if (lparam == WM_RBUTTONUP || lparam == WM_CONTEXTMENU) {
            const auto menu = CreatePopupMenu();
            if (!menu) return 0;
            const bool english = self->entries_.at(id).english;
            AppendMenuW(menu, MF_STRING, RestoreCommand, english ? L"Restore" : L"恢复");
            AppendMenuW(menu, MF_STRING, CloseCommand, english ? L"Close window" : L"关闭窗口");
            POINT point{}; GetCursorPos(&point); SetForegroundWindow(hwnd);
            const auto action = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                point.x, point.y, hwnd, nullptr);
            DestroyMenu(menu); PostMessageW(hwnd, WM_NULL, 0, 0);
            if (action == RestoreCommand || action == CloseCommand)
                self->Restore(id, true, action == CloseCommand);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
}