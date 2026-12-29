#pragma once
#include "core/settings/file_store.h"
#include "platform/windows/dock/window_icon.h"
#include <windows.h>
#include <shellapi.h>
#include <cstdint>
#include <map>
#include <future>
#include <functional>
#include <optional>
#include <string>

namespace lume::platform::windows {
// A process lifetime plus the thread/window handle. Recovery adds a unique
// window property, so a recycled HWND cannot match an old recovery entry.
struct DockWindowIdentity {
    std::uint64_t handle = 0, processCreated = 0;
    DWORD process = 0, thread = 0;
    bool operator==(const DockWindowIdentity& other) const {
        return handle == other.handle && processCreated == other.processCreated &&
               process == other.process && thread == other.thread;
    }
    bool operator!=(const DockWindowIdentity& other) const { return !(*this == other); }
};
std::optional<DockWindowIdentity> IdentifyDockWindow(HWND);

class WindowTray final {
public:
    using NotifyIcon = std::function<BOOL(DWORD, NOTIFYICONDATAW*)>;
    using ShowWindowPort = std::function<BOOL(HWND, int)>;
    WindowTray(HINSTANCE, settings::IFileStore&, std::string journalPath, std::function<void()> failed = {}, NotifyIcon port = {}, ShowWindowPort show = {});
    ~WindowTray();
    WindowTray(const WindowTray&) = delete;
    WindowTray& operator=(const WindowTray&) = delete;
    bool Hide(HWND, bool english = false);
    void RestoreAll();
private:
    struct Entry {
        DockWindowIdentity identity;
        std::wstring marker;
        std::wstring title;
        std::optional<WindowIcon> icon;
        ULONGLONG requestedAt = 0;
        bool restoring = false, closeAfterRestore = false, english = false, activateAfterRestore = false, wasMaximized = false;
        bool hidePending = true;
        std::shared_future<void> operation;
    };
    HINSTANCE instance_;
    settings::IFileStore& files_;
    std::string path_;
    HWND window_ = nullptr;
    UINT nextId_ = 1;
    bool blocked_ = false, stopped_ = false;
    std::map<UINT, Entry> entries_;
    std::function<void()> failed_;
    NotifyIcon notifyIcon_;
    ShowWindowPort showWindow_;
    std::future<std::optional<WindowIcon>> pending_;
    DockWindowIdentity pendingIdentity_;
    bool pendingEnglish_ = false;
    bool CompleteHide(DockWindowIdentity, std::optional<WindowIcon>, bool english);
    bool StartOperation(Entry&, bool hide);
    bool Create();
    bool Save();
    void Recover();
    bool AddIcon(UINT, const Entry&);
    void DeleteIcon(UINT);
    void Poll();
    void Restore(UINT, bool activate, bool close);
    void Remove(UINT);
    static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
};
}