#include "platform/windows/dock/dock_target_repair.h"
#include "platform/windows/dock/dock_sources.h"
#include "platform/windows/shell_location.h"
#include "platform/windows/organizer/organizer_text.h"
#include <windows.h>
#include <shlobj.h>
#include <propkey.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace lume::platform::windows::dock_sources {
namespace {
namespace fs = std::filesystem;

bool Equal(const fs::path& a, const fs::path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool FixedPath(const fs::path& path, const wchar_t* extension = L".exe") {
    const auto& s = path.native();
    if (s.size() < 4 || s.size() >= 32768 || s[1] != L':' || s[2] != L'\\' ||
        s.find_first_of(L":/*?\"<>|", 2) != std::wstring::npos || s.find(L'\0') != std::wstring::npos ||
        !Equal(path.extension(), extension) || path.lexically_normal() != path) return false;
    for (const auto& part : path.relative_path())
        if (part.empty() || part.native().back() == L'.' || part.native().back() == L' ') return false;
    return GetDriveTypeW(path.root_path().c_str()) == DRIVE_FIXED;
}

bool Ordinary(const fs::path& path, bool directory) {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM)) &&
           ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory;
}

bool Installed(const fs::path& candidate) {
    if (!FixedPath(candidate)) return false;
    auto path = candidate.root_path();
    for (const auto& part : candidate.parent_path().relative_path()) {
        path /= part;
        if (!Ordinary(path, true)) return false;
    }
    DWORD type = 0;
    return Ordinary(candidate, false) && GetBinaryTypeW(candidate.c_str(), &type) &&
        (type == SCS_32BIT_BINARY || type == SCS_64BIT_BINARY);
}

// App Paths can point to an entirely different installation drive. Require
// the exact product folder and relative file, not just a common executable name.
fs::path RegisteredLocation(const fs::path& old) {
    auto product = old.parent_path();
    if (Equal(product.filename(), L"bin") || Equal(product.filename(), L"Application"))
        product = product.parent_path();
    if (old.stem().native().size() < 3 || !Equal(product.filename(), old.stem())) return {};
    const auto suffix = old.lexically_relative(product.parent_path());
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + old.filename().native();
    fs::path selected;
    for (const auto hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        std::array<wchar_t, 32768> buffer{};
        DWORD size = sizeof(buffer);
        const auto status = RegGetValueW(hive, key.c_str(), nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                                         nullptr, buffer.data(), &size);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) continue;
        if (status != ERROR_SUCCESS || size < sizeof(wchar_t) || size % sizeof(wchar_t)) return {};
        std::wstring raw(buffer.data(), size / sizeof(wchar_t) - 1);
        if (raw.size() >= 2 && raw.front() == L'"' && raw.back() == L'"') raw = raw.substr(1, raw.size() - 2);
        const fs::path absolute(raw);
        if (!FixedPath(absolute)) return {};
        auto base = absolute;
        for (auto part = suffix.begin(); part != suffix.end(); ++part) base = base.parent_path();
        if (!Equal(base / suffix, absolute) || !Installed(absolute) ||
            (!selected.empty() && !Equal(selected, absolute))) return {};
        selected = absolute;
    }
    return selected;
}

// Recognize explicit install version directories only, not digits embedded
// in a username, application name, workspace, drive, or executable name.
using Version = std::array<unsigned, 4>;
struct Release {
    std::wstring prefix;
    Version number{};
};
std::optional<Release> ParseRelease(const fs::path& directory) {
    const auto& name = directory.native();
    const auto start = name.find_first_of(L"0123456789");
    if (start == std::wstring::npos) return {};
    Release release{name.substr(0, start)};
    if (start && !Equal(release.prefix, L"app-") && !Equal(release.prefix, L"v")) return {};
    size_t field = 0;
    for (size_t pos = start; pos < name.size();) {
        const auto end = name.find_first_not_of(L"0123456789", pos);
        if (field == release.number.size() || end == pos) return {};
        const auto count = (end == std::wstring::npos ? name.size() : end) - pos;
        if (count > 9) return {};
        release.number[field++] = std::wcstoul(name.c_str() + pos, nullptr, 10);
        if (end == std::wstring::npos) break;
        if (name[end] != L'.' || end + 1 == name.size()) return {};
        pos = end + 1;
    }
    if (field < 2) return {};
    return release;
}

fs::path Upgrade(const fs::path& old, const fs::path& directory, const Release& previous) {
    const auto parent = directory.parent_path();
    // Require the executable's own product root, not any folder with a
    // similarly named binary under a numerically higher directory.
    if (old.stem().native().size() < 3 || !Equal(parent.filename(), old.stem())) return {};
    if (parent == parent.root_path() || !Ordinary(parent, true)) return {};
    const auto suffix = old.lexically_relative(directory);
    fs::path selected;
    auto latest = previous.number;
    bool ambiguous = false;
    std::error_code ec;
    size_t scanned = 0;
    for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        if (++scanned > 512) return {};
        const auto next = ParseRelease(it->path().filename());
        if (!next || !Equal(next->prefix, previous.prefix) || next->number <= previous.number ||
            next->number < latest || !Installed(it->path() / suffix)) continue;
        ambiguous = next->number == latest;
        latest = next->number;
        selected = it->path() / suffix;
    }
    return ec || ambiguous ? fs::path{} : selected;
}

bool Missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool SharedHost(const fs::path& path) {
    for (const auto* host : {L"update", L"updater", L"setup", L"uninstall", L"cmd", L"rundll32",
                             L"powershell", L"pwsh", L"explorer", L"wscript", L"cscript", L"mshta",
                             L"wsl", L"wslg", L"wslhost", L"chrome", L"chrome_proxy", L"msedge",
                             L"msedge_proxy", L"firefox", L"brave", L"brave_proxy", L"opera",
                             L"runtimebroker", L"applicationframehost", L"systemsettings"})
        if (Equal(path.stem(), host)) return true;
    return false;
}
fs::path Replacement(const fs::path& old) {
    if (!FixedPath(old) || !Missing(old) || SharedHost(old)) return {};
    // Glimm's existing package-to-AUMID migration is authoritative.
    for (const auto& part : old.relative_path())
        if (Equal(part, L"WindowsApps")) return {};
    auto dir = old.parent_path();
    for (int depth = 0; depth < 3 && dir != old.root_path(); ++depth, dir = dir.parent_path()) {
        if (const auto release = ParseRelease(dir.filename())) return Upgrade(old, dir, *release);
    }
    return RegisteredLocation(old);
}
}

std::string RepairDockTarget(const std::string& pinnedPath) {
    const auto candidate = Replacement(OrganizerWide(pinnedPath));
    if (candidate.empty() || !Missing(OrganizerWide(pinnedPath))) return pinnedPath;
    const auto utf8 = OrganizerUtf8(candidate.native());
    return utf8.empty() ? pinnedPath : utf8;
}

namespace {
using Microsoft::WRL::ComPtr;
using RegisteredApp = DockShortcutCache::RegisteredApp;

bool ValidId(const std::wstring& id) {
    return !AppsFolderItem(id).empty();
}

bool IsRegisteredAppLink(IShellLinkW& link) {
    PIDLIST_ABSOLUTE target = nullptr, folder = nullptr;
    const auto gotTarget = link.GetIDList(&target);
    const auto gotFolder = SHGetKnownFolderIDList(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, &folder);
    const bool child = SUCCEEDED(gotTarget) && target && SUCCEEDED(gotFolder) && folder && ILIsParent(folder, target, TRUE);
    CoTaskMemFree(target);
    CoTaskMemFree(folder);
    return child;
}

// Inspect the pin's own launch contract while the link exists. Neither an
// arbitrary argument nor a profile-specific ID can be represented by a bare EXE.
RegisteredApp LinkIdentity(const fs::path& path) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    ComPtr<IShellLinkDataList> data;
    DWORD flags = 0;
    int show = 0;
    if (!Ordinary(path, false) ||
        FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ)) ||
        FAILED(link.As(&data)) || FAILED(data->GetFlags(&flags)) ||
        (flags & (SLDF_RUNAS_USER | SLDF_HAS_DARWINID)) ||
        FAILED(link->GetShowCmd(&show)) || show != SW_SHOWNORMAL) return {};
    wchar_t target[32768]{}, args[32768]{}, directory[32768]{};
    if (FAILED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH)) ||
        FAILED(link->GetArguments(args, ARRAYSIZE(args))) ||
        FAILED(link->GetWorkingDirectory(directory, ARRAYSIZE(directory)))) return {};
    if (*args) return {};
    const auto identity = ShortcutIdentity(OrganizerUtf8(path.native()));
    if (!identity.launchVariantKnown || identity.requiresOriginalLaunch || !identity.comparisonIdentity.empty()) return {};
    const auto appId = OrganizerWide(identity.appId);
    if (!*target)
        return !*directory && ValidId(appId) && IsRegisteredAppLink(*link.Get()) ? RegisteredApp{appId, {}} : RegisteredApp{};
    const fs::path executable(target);
    if (!FixedPath(executable) || wcslen(target) == ARRAYSIZE(target)-1 ||
        (*directory && !Equal(executable.parent_path(), directory))) return {};
    if (SharedHost(executable) || (!appId.empty() && !ValidId(appId))) return {};
    return {appId, target};
}

std::wstring Property(IShellItem2* item, REFPROPERTYKEY key) {
    PWSTR text = nullptr;
    const HRESULT hr = item->GetString(key, &text);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> value(text, CoTaskMemFree);
    return SUCCEEDED(hr) && text ? text : L"";
}

// A full enumeration is required to reject two registrations for one file.
// On timeout or error, never select from a partial set.
std::vector<RegisteredApp> RegisteredApps() {
    const auto deadline = GetTickCount64() + 450;
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> entries;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&entries)))) return {};
    std::vector<RegisteredApp> apps;
    for (unsigned scanned = 0; scanned < 4096 && GetTickCount64() < deadline; ++scanned) {
        ComPtr<IShellItem> raw;
        ULONG fetched = 0;
        const auto status = entries->Next(1, &raw, &fetched);
        if (status == S_FALSE) return apps;
        ComPtr<IShellItem2> item;
        if (status != S_OK || fetched != 1 || !raw || FAILED(raw.As(&item))) return {};
        auto id = Property(item.Get(), PKEY_AppUserModel_ID);
        if (!ValidId(id)) continue;
        PROPVARIANT args{};
        const auto read = item->GetProperty(PKEY_Link_Arguments, &args);
        const bool noArgs = SUCCEEDED(read) && (args.vt == VT_EMPTY ||
            (args.vt == VT_LPWSTR && args.pwszVal && !*args.pwszVal));
        PropVariantClear(&args);
        if (!noArgs) continue;
        apps.push_back({std::move(id), Property(item.Get(), PKEY_Link_TargetParsingPath)});
    }
    return {};
}
}

DockShortcutCache::DockShortcutCache() : catalog_(RegisteredApps) {}
DockShortcutCache::DockShortcutCache(Catalog catalog) : catalog_(std::move(catalog)) {}

void DockShortcutCache::Refresh(const std::vector<std::string>& pins) {
    decltype(links_) next;
    for (const auto& pin : pins) {
        const fs::path path(OrganizerWide(pin));
        if (!FixedPath(path, L".lnk")) continue;
        const auto key = OrganizerPathKey(pin);
        if (Missing(path)) {
            if (const auto known = links_.find(key); known != links_.end()) next.emplace(*known);
            continue;
        }
        auto entry = LinkIdentity(path);
        if (!entry.appId.empty() || !entry.executable.empty()) next.emplace(key, std::move(entry));
    }
    links_.swap(next);
}

std::string DockShortcutCache::MatchingTarget(const std::string& pin, const std::string& target) const {
    if (pin == target) return RepairDockTarget(target);
    const auto found = links_.find(OrganizerPathKey(pin));
    if (found == links_.end() || found->second.executable.empty() ||
        !Equal(found->second.executable, OrganizerWide(target))) return target;
    return RepairDockTarget(target);
}

std::string DockShortcutCache::LaunchPath(const std::string& pin) const {
    const fs::path path(OrganizerWide(pin));
    if (FixedPath(path) && Missing(path)) {
        const auto repaired = RepairDockTarget(pin);
        return repaired == pin ? std::string{} : repaired;
    }
    if (!FixedPath(path, L".lnk") || !Missing(path)) return pin;
    const auto found = links_.find(OrganizerPathKey(pin));
    if (found == links_.end() || !catalog_) return {};
    const auto& known = found->second;
    std::wstring selected;
    for (const auto& app : catalog_()) {
        if (!ValidId(app.appId)) continue;
        if (!known.appId.empty() && !Equal(known.appId, app.appId)) continue;
        if (!known.executable.empty() && (!Equal(known.executable, app.executable) ||
            SharedHost(app.executable) || !Installed(app.executable))) continue;
        if (!selected.empty()) return {};
        selected = app.appId;
    }
    if (!Missing(path)) return pin;
    return selected.empty() ? std::string{} : OrganizerUtf8(AppsFolderItem(selected));
}
}
