#pragma once
#include "core/dock/dock_model.h"
#include <windows.h>
#include <objidl.h>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace lume::platform::windows::dock_sources {
// Case-insensitive path identity and NFKC lowercase search keys.
std::string PathKey(std::string_view);
std::string SearchKey(std::string_view);
bool IsWindowsSettings(const std::string& path);
// Files and folders on the user and public desktops, excluding hidden and
// system entries such as desktop.ini. Paths are normalized UTF-8.
std::vector<std::string> DesktopPaths();
// Readable legacy TaskBar links, sorted by path; never edit Windows pins.
std::vector<std::string> TaskbarPinnedPathsIn(std::wstring_view folder);
bool IsNativeTaskbarPath(const std::string& path);
struct NativePinSnapshot {
    dock::NativePins pins;
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> revisions;
};
std::optional<NativePinSnapshot> ReadNativeTaskbarPins(const NativePinSnapshot& previous = {}, bool force = false);
std::optional<NativePinSnapshot> ReadNativeTaskbarPinsIn(std::wstring_view folder,
                                                        const NativePinSnapshot& previous = {}, bool force = false);
// Copy an explicitly selected shortcut into Glimm's own storage, without
// resolving away its original app identity, icon or launch arguments.
std::optional<std::string> CopyTaskbarPin(const std::string& source, std::wstring_view destinationFolder);

// The program a shortcut starts, or the path itself for anything else.
dock::ProgramIdentity ShortcutIdentity(const std::string& path);
std::string ShortcutTarget(const std::string& path);
// Resolve a versioned WindowsApps executable only if one visible application
// in the current user's registered package declares that exact relative path.
std::wstring PackagePinId(const std::string& path);
std::wstring VisibleApplication(IStream& manifest, std::wstring_view relativeExecutable);
void InvalidatePackageDetails();
std::optional<std::string> InstalledAppShortcut(std::string_view appId, std::string_view comparisonIdentity = {});
// Proven Chrome profile resource comparison, never passed as a launch target.
std::string ChromeProfileIdentity(std::string_view executable, std::string_view appId,
                                  std::string_view iconPath, std::wstring_view requestedProfile = {});
// Exact Shell registrations, keyed by executable. Run off the UI thread.
using InstalledApps = std::map<std::string, dock::ProgramIdentity>;
InstalledApps DefaultInstalledApps(const std::set<std::string>& executableKeys);
// Programs with a taskbar-style window (visible, unowned, not a tool window,
// not cloaked), excluding this process and Explorer's shell windows.
std::vector<dock::RunningApp> RunningApps();
// Distinguish discovery from activation: a matched window must never cause
// another instance to launch if Windows rejects or delays the request.
// Requested describes asynchronous work, not a confirmed focus change.
enum class ActivationResult { NotFound, Confirmed, Requested, Denied };
// The foreground state at both ends of a single physical Dock click. A
// window brought forward in between must not be immediately minimized.
struct ActivationClick { HWND pressed = nullptr, foreground = nullptr; };
using ActivationAnchor = std::function<void(HWND)>;
HWND MinimizeCandidate(HWND foreground, std::optional<DWORD> pressedAt = {});
// Restores and focuses an existing window; a program already in front is
// minimized, and one with several windows cycles to the next.
ActivationResult ActivateProgram(const std::string& executable, bool animateActivation = false, std::string_view appId = {},
                                 std::optional<ActivationClick> click = {}, std::string_view comparisonIdentity = {},
                                 const ActivationAnchor& anchor = {});
bool CloseProgram(const std::string& executable, std::string_view appId = {}, std::string_view comparisonIdentity = {});
// Taskbar-style windows in first-seen order, each marked minimized or not.
std::vector<dock::ProgramWindow> ProgramWindows();
std::vector<dock::ProgramWindow> ProgramWindowsFor(const std::string& executable, std::string_view appId = {}, std::string_view comparisonIdentity = {});
// Restores and focuses a window; a window already in front is minimized.
ActivationResult ActivateWindow(std::uint64_t handle, bool animateActivation = false,
                                std::optional<ActivationClick> click = {}, const ActivationAnchor& anchor = {});
// Selecting a preview always restores/focuses; it never toggles minimization.
ActivationResult FocusWindow(std::uint64_t handle);
// True when `path` is the Recycle Bin, or a shortcut to it.
bool IsRecycleBin(const std::string& path);
// Accepts existing, real local targets. Managed Shell shortcuts and drive roots
// are never passed to the Recycle Bin.
bool CanRecycle(const std::string& path);
// Returns each source path that the Shell moved to the Recycle Bin.
std::vector<std::string> Recycle(HWND owner, const std::vector<std::string>& paths);
// Registers the desktop folders for shell change notifications to `window`.
ULONG WatchDesktop(HWND window, UINT message);
void StopWatching(ULONG registration);
}  // namespace lume::platform::windows::dock_sources
