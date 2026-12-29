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
#include <thread>

namespace lume::platform::windows {
namespace {
constexpr wchar_t TrayClass[] = L"Glimm.Dock.WindowTray";
constexpr wchar_t MarkerPrefix[] = L"Glimm.Dock.Tray.";
constexpr UINT TrayMessage = WM_APP + 0x700;
constexpr UINT_PTR PollTimer = 1;
constexpr std::size_t MaxEntries = 32, MaxJournalBytes = 32 * 1024;
constexpr UINT RestoreCommand = 1, CloseCommand = 2;
constexpr auto MarkerValue = static_cast<ULONG_PTR>(1);
// All tray sessions live on the shell thread. Retain in-flight workers across
// Dock shutdown/recreation in that process; the worker never touches this map.
std::map<std::wstring, std::shared_future<void>> liveOperations;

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
enum class Match { Invalid, Unknown, Exact };
Match WindowMatch(const DockWindowIdentity& value, const std::wstring& marker) {
    const auto hwnd = Handle(value);
    if (!ValidMarker(marker) || !IsWindow(hwnd)) return Match::Invalid;
    SetLastError(ERROR_SUCCESS);
    if (GetPropW(hwnd, marker.c_str()) != reinterpret_cast<HANDLE>(MarkerValue))
        return GetLastError() == ERROR_ACCESS_DENIED ? Match::Unknown : Match::Invalid;
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || !thread) return IsWindow(hwnd) ? Match::Unknown : Match::Invalid;
    if (pid != value.process || thread != value.thread) return Match::Invalid;
    const auto current = IdentifyDockWindow(hwnd);
    if (!current) return Match::Unknown;
    return *current == value ? Match::Exact : Match::Invalid;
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

WindowTray::WindowTray(HINSTANCE instance, settings::IFileStore& files, std::string path, std::function<void()> failed, NotifyIcon port, ShowWindowPort show)
    : instance_(instance), files_(files), path_(std::move(path)), failed_(std::move(failed)),
      notifyIcon_(port ? std::move(port) : NotifyIcon{Shell_NotifyIconW}),
      showWindow_(show ? std::move(show) : ShowWindowPort{ShowWindow}) { Recover(); }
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
            {"created", v.processCreated}, {"marker", OrganizerUtf8(entry.marker)}, {"hidePending", entry.hidePending}});
    }
    const auto text = nlohmann::json{{"version", 2}, {"windows", records}}.dump();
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
        if ((record.at("version") != 1 && record.at("version") != 2) || !record.at("windows").is_array() ||
            record.at("windows").size() > MaxEntries) { blocked_ = true; return; }
        for (const auto& item : record.at("windows")) {
            DockWindowIdentity value{item.at("window").get<std::uint64_t>(), item.at("created").get<std::uint64_t>(),
                item.at("pid").get<DWORD>(), item.at("thread").get<DWORD>()};
            const auto marker = OrganizerWide(item.at("marker").get<std::string>());
            if (!ValidMarker(marker)) { blocked_ = true; entries_.clear(); return; }
            if (WindowMatch(value, marker) == Match::Invalid) continue;
            Entry entry; entry.identity = value; entry.marker = marker;
            entry.restoring = true;
            // Old records lack a hide completion proof. Conservatively adopt
            // them as pending; a currently visible window may hide later.
            entry.hidePending = item.value("hidePending", true);
            if (const auto operation = liveOperations.find(marker); operation != liveOperations.end())
                entry.operation = operation->second;
            entries_.emplace(nextId_++, std::move(entry));
        }
    } catch (...) { blocked_ = true; entries_.clear(); return; }
    // Never re-hide a recovered window. A previously hidden window is made
    // visible and minimized, even when Glimm was restarted with Dock disabled.
    if (!entries_.empty()) {
        Create();
        // Poll proves that a pending hide actually took effect before
        // requesting recovery. Merely visible is not completion evidence.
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
    return notifyIcon_(NIM_ADD, &data) != FALSE;
}
void WindowTray::DeleteIcon(UINT id) {
    if (!window_) return;
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data); data.hWnd = window_; data.uID = id;
    notifyIcon_(NIM_DELETE, &data);
}
void WindowTray::Remove(UINT id) {
    const auto found = entries_.find(id);
    if (found == entries_.end()) return;
    if (WindowMatch(found->second.identity, found->second.marker) == Match::Exact)
        RemovePropW(Handle(found->second.identity), found->second.marker.c_str());
    liveOperations.erase(found->second.marker);
    DeleteIcon(id); entries_.erase(found);
    // A failed removal leaves a harmless stale journal; its marker is gone.
    Save();
}

bool WindowTray::StartOperation(Entry& entry, bool hide) {
    if (entry.operation.valid() || WindowMatch(entry.identity, entry.marker) != Match::Exact) return false;
    const auto identity = entry.identity;
    const auto marker = entry.marker;
    const bool activate = entry.activateAfterRestore || entry.closeAfterRestore;
    const bool maximize = entry.wasMaximized;
    // ShowWindow synchronizes with the target UI, unlike two queued ShowWindowAsync
    // requests which a remote application can ignore or reorder. A packaged task
    // does not block the Dock thread or future destruction if that UI stalls.
    // The worker owns only values, never WindowTray or any live Entry reference.
    // The durable journal is written before launch and retained across exit.
    try {
        std::packaged_task<void()> task([identity, marker, hide, activate, maximize, show = showWindow_] {
            const auto hwnd = Handle(identity);
            if (WindowMatch(identity, marker) != Match::Exact) return;
            if (hide) {
                show(hwnd, SW_MINIMIZE);
                if (WindowMatch(identity, marker) == Match::Exact) show(hwnd, SW_HIDE);
            } else {
                show(hwnd, SW_SHOW);
                if (WindowMatch(identity, marker) == Match::Exact)
                    show(hwnd, activate ? (maximize ? SW_SHOWMAXIMIZED : SW_RESTORE) : SW_SHOWMINNOACTIVE);
            }
        });
        auto result = task.get_future().share();
        liveOperations.insert_or_assign(marker, result);
        std::thread(std::move(task)).detach();
        entry.operation = std::move(result);
        entry.requestedAt = GetTickCount64();
        return true;
    } catch (...) { liveOperations.erase(marker); return false; }
}

bool WindowTray::Hide(HWND hwnd, bool english) {
    if (blocked_ || stopped_ || !Eligible(hwnd)) return false;
    const auto identity = IdentifyDockWindow(hwnd);
    if (!identity || identity->process == GetCurrentProcessId() || pending_.valid() || !Create()) return false;
    const auto existing = std::find_if(entries_.begin(), entries_.end(), [hwnd](const auto& entry) {
        return Handle(entry.second.identity) == hwnd;
    });
    if (existing != entries_.end()) {
        const auto& entry = existing->second;
        // Explicit retry of a visible unresolved record, including one made
        // by the previous asynchronous implementation. Keep its original
        // marker and recovery record; never create a duplicate notification.
        if (!entry.hidePending || entry.operation.valid() || WindowMatch(*identity, entry.marker) != Match::Exact)
            return false;
    } else if (entries_.size() >= MaxEntries) return false;
    pendingIdentity_ = *identity; pendingEnglish_ = english;
    try { pending_ = std::async(std::launch::async, [hwnd] { return ReadWindowIcon(hwnd); }); }
    catch (...) { return false; }
    return true;
}

bool WindowTray::CompleteHide(DockWindowIdentity identity, std::optional<WindowIcon> icon, bool english) {
    const HWND hwnd = Handle(identity);
    if (stopped_ || !icon || !Eligible(hwnd) || IdentifyDockWindow(hwnd) != identity) return false;
    const auto existing = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) {
        return entry.second.identity == identity;
    });
    if (existing != entries_.end()) {
        auto& entry = existing->second;
        if (!entry.hidePending || entry.operation.valid() || WindowMatch(identity, entry.marker) != Match::Exact)
            return false;
        std::array<wchar_t, 256> title{};
        GetWindowTextW(hwnd, title.data(), static_cast<int>(title.size()));
        if (!title[0]) return false;
        if (!entry.icon) {
            entry.title = title.data(); entry.icon = std::move(icon); entry.english = english;
            if (!AddIcon(existing->first, entry)) { entry.icon.reset(); return false; }
        }
        WINDOWPLACEMENT placement{}; placement.length = sizeof(placement);
        entry.wasMaximized = IsZoomed(hwnd) || (GetWindowPlacement(hwnd, &placement) &&
            (placement.flags & WPF_RESTORETOMAXIMIZED));
        entry.restoring = entry.closeAfterRestore = entry.activateAfterRestore = false;
        return Save() && StartOperation(entry, true);
    }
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
    if (!AddIcon(id, stored) || !Save() || !StartOperation(stored, true)) { Remove(id); return false; }
    return true;
}
void WindowTray::Restore(UINT id, bool activate, bool close) {
    const auto found = entries_.find(id);
    if (found == entries_.end()) return;
    auto& entry = found->second;
    const auto match = WindowMatch(entry.identity, entry.marker);
    if (match == Match::Invalid) { Remove(id); return; }
    entry.restoring = true; entry.closeAfterRestore = close; entry.activateAfterRestore = activate;
    // A pending asynchronous hide may be delivered long after this call.
    // Wait for actual hidden state; otherwise a restore could race the hide.
    if (match != Match::Exact || entry.hidePending) return;
    StartOperation(entry, false);
}
void WindowTray::Poll() {
    if (!stopped_ && pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        bool success = false;
        try { success = CompleteHide(pendingIdentity_, pending_.get(), pendingEnglish_); }
        catch (...) {}
        if (!success && failed_) failed_();
    }
    std::vector<UINT> removed, restore;
    const auto now = GetTickCount64();
    for (auto& [id, entry] : entries_) {
        const HWND hwnd = Handle(entry.identity);
        const auto match = WindowMatch(entry.identity, entry.marker);
        if (match == Match::Invalid) { removed.push_back(id); continue; }
        if (match == Match::Unknown) continue; // query failure is not window destruction
        bool completed = false;
        if (entry.operation.valid()) {
            if (entry.operation.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
            try { entry.operation.get(); } catch (...) {}
            entry.operation = {};
            liveOperations.erase(entry.marker);
            completed = true;
        }
        if (entry.hidePending) {
            // Legacy pending records have no completion evidence: a currently
            // visible window could still receive a queued hide. A completed
            // synchronous worker has no more window operations to deliver.
            if (IsWindowVisible(hwnd)) {
                if (completed) {
                    if (entry.icon && failed_ && !stopped_) failed_();
                    if (entry.restoring && (entry.activateAfterRestore || entry.closeAfterRestore)) {
                        entry.hidePending = false;
                        Save();
                        restore.push_back(id);
                    } else removed.push_back(id);
                }
                continue;
            }
            entry.hidePending = false;
            Save(); // a failed write leaves the conservative pending record
            if (!IsIconic(hwnd)) {
                entry.restoring = true;
                if (entry.icon && failed_ && !stopped_) failed_();
            }
            if (entry.restoring) restore.push_back(id);
            continue;
        }
        if (entry.restoring) {
            if (!IsWindowVisible(hwnd)) {
                if (now - entry.requestedAt >= 3000 && !IsHungAppWindow(hwnd)) {
                    StartOperation(entry, false);
                }
                continue;
            }
            if (entry.activateAfterRestore && !IsIconic(hwnd)) SetForegroundWindow(hwnd);
            if (entry.closeAfterRestore) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            removed.push_back(id);
        } else if (IsWindowVisible(hwnd)) {
            // A confirmed hidden app has independently shown itself.
            removed.push_back(id);
        }
    }
    for (const auto id : removed) Remove(id);
    for (const auto id : restore) {
        const auto found = entries_.find(id);
        if (found != entries_.end()) Restore(id, found->second.activateAfterRestore, found->second.closeAfterRestore);
    }
}

void WindowTray::RestoreAll() {
    if (stopped_) return;
    stopped_ = true;
    for (auto& [id, entry] : entries_) {
        entry.restoring = true; entry.closeAfterRestore = false; entry.activateAfterRestore = false;
        if (!entry.hidePending) StartOperation(entry, false);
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
        std::vector<UINT> failed;
        for (const auto& [id, entry] : self->entries_)
            if (entry.icon && !self->AddIcon(id, entry)) failed.push_back(id);
        for (const auto id : failed) self->Restore(id, false, false);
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