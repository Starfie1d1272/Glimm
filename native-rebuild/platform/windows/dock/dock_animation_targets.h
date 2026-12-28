#pragma once
#include "platform/windows/dock/dock_slots.h"
#include <algorithm>
#include <string_view>
#include <shellapi.h>
#include <shobjidl.h>
#include <propkey.h>
#include <vector>

namespace lume::platform::windows::dock_animation {
struct Destination { RECT rect{}; LONG edge = 0; };
constexpr LONG Capacity = 512;
constexpr LONG CollectionWindow = 3, CollectionProgram = 4, AppIdSlot = 5;
constexpr LONG RunningArea = 1; // Slot.reserved in the animation table.
inline UINT ActivatedMessage() {
    static const UINT message = RegisterWindowMessageW(L"Lume.Dock.Activated.v1");
    return message;
}
struct Targets {
    volatile LONG sequence;
    LONG count, bar, icons, edge;
    dock_slots::Slot slots[Capacity];
    volatile LONG click;
    DWORD clickTime;
    ULONGLONG clickProgram, clickWindow;
    Destination clickDestination;
    ULONGLONG clickAppId;
};
// Only package-family!application AUMIDs are independent cold-launch identities here.
// Generic Chromium AUMIDs may describe multiple profiles; their comparison-only
// identity must never be replaced with a process or app-ID guess.
inline ULONGLONG AppIdKey(std::wstring_view id) {
    const auto bang = id.find(L'!');
    if (bang == id.npos || bang <= 14 || bang + 1 == id.size() || id.find(L'!', bang + 1) != id.npos ||
        id[bang - 14] != L'_') return 0;
    const auto isAlphaNumeric = [](wchar_t c) { return (c >= L'a' && c <= L'z') ||
        (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'); };
    if (!std::all_of(id.begin(), id.begin() + bang - 14, [&](wchar_t c) {
            return isAlphaNumeric(c) || c == L'.' || c == L'-'; }) ||
        !std::all_of(id.begin() + bang - 13, id.begin() + bang, isAlphaNumeric)) return 0;
    ULONGLONG hash = 1469598103934665603ULL;
    for (const auto c : id) { hash ^= static_cast<unsigned short>(c); hash *= 1099511628211ULL; }
    return hash ? hash : 1;
}
inline ULONGLONG WindowAppId(HWND window) {
    // Apps can set the window property before show. Never use
    // process identity as a substitute for an independent browser app.
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return 0;
    IPropertyStore* properties = nullptr;
    ULONGLONG key = 0;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(window, IID_PPV_ARGS(&properties)))) {
        PROPVARIANT value{};
        if (SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &value)) && value.vt == VT_LPWSTR && value.pwszVal)
            key = AppIdKey(value.pwszVal);
        PropVariantClear(&value);
        properties->Release();
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return key;
}
inline std::wstring Mapping(HMONITOR monitor, DWORD owner) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return {};
    return L"Local\\Lume.Dock.Genie.v3." + std::to_wstring(owner) + L"." +
           std::to_wstring(dock_slots::ProgramKey(info.szDevice));
}
class Publisher {
public:
    Publisher() = default;
    Publisher(const Publisher&) = delete;
    ~Publisher() { Reset(); }

    void Reset() {
        if (table_) {
            // A monitor reassignment may already have published the other
            // projection here. Only withdraw the bar we last published.
            if (table_->bar == bar_) {
                InterlockedIncrement(&table_->sequence);
                table_->count = 0;
                InterlockedExchange(&table_->click, 0);
                InterlockedIncrement(&table_->sequence);
            }
            UnmapViewOfFile(table_);
        }
        if (mapping_) CloseHandle(mapping_);
        monitor_ = nullptr;
        table_ = nullptr;
        mapping_ = nullptr;
    }
    void Publish(HMONITOR monitor, const Targets& source) {
        if (monitor_ != monitor) Reset();
        if (!table_) {
            const auto name = Mapping(monitor, GetCurrentProcessId());
            if (name.empty()) return;
            mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Targets), name.c_str());
            if (!mapping_) return;
            table_ = static_cast<Targets*>(MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(Targets)));
            if (!table_) { Reset(); return; }
            monitor_ = monitor;
        }
        InterlockedIncrement(&table_->sequence);
        table_->bar = bar_ = source.bar;
        table_->icons = source.icons;
        table_->edge = source.edge;
        table_->count = std::clamp(source.count, 0L, Capacity);
        std::copy_n(source.slots, table_->count, table_->slots);
        InterlockedIncrement(&table_->sequence);
    }
    bool RecordClick(ULONGLONG program, ULONGLONG window, RECT rect, ULONGLONG appId = 0) {
        if (!table_) return false;
        InterlockedExchange(&table_->click, 0);
        if ((!program && !window && !appId) || IsRectEmpty(&rect)) return false;
        const POINT center{(rect.left + rect.right)/2, (rect.top + rect.bottom)/2};
        const HWND hit = GetAncestor(WindowFromPhysicalPoint(center), GA_ROOT);
        if (hit != LongToHandle(table_->icons) && hit != LongToHandle(table_->bar)) return false;
        table_->clickProgram = program;
        table_->clickWindow = window;
        table_->clickAppId = appId;
        table_->clickDestination = {rect, table_->edge};
        table_->clickTime = GetTickCount();
        if (!++clickSerial_) ++clickSerial_;
        InterlockedExchange(&table_->click, static_cast<LONG>(clickSerial_));
        return true;
    }
private:
    DWORD clickSerial_ = 0;
    HANDLE mapping_ = nullptr;
    Targets* table_ = nullptr;
    HMONITOR monitor_ = nullptr;
    LONG bar_ = 0;
};

// The executable is a fallback, never a substitute for a known window.
// Within the same identity keep the existing running/direct/collection order.
inline int TargetPriority(const dock_slots::Slot& slot, ULONGLONG window, ULONGLONG program, ULONGLONG appId = 0) {
    const bool exact = window && slot.key == window &&
        (slot.kind == dock_slots::WindowSlot || slot.kind == CollectionWindow);
    const bool executable = program && slot.key == program &&
        (slot.kind == dock_slots::ProgramSlot || slot.kind == CollectionProgram);
    const bool application = appId && slot.key == appId && slot.kind == AppIdSlot;
    if (!exact && !application && !executable) return -1;
    const bool group = slot.kind == CollectionWindow || slot.kind == CollectionProgram;
    return (exact ? 0 : application ? 3 : 6) + (group ? 2 : slot.reserved == RunningArea ? 0 : 1);
}
inline bool ProgramClickMatchesWindow(const Targets& table, ULONGLONG window, ULONGLONG appId, const RECT& rect) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        const LONG before = table.sequence;
        if (before & 1) { Sleep(1); continue; }
        bool exact = false, same = false;
        for (LONG i = 0, count = std::clamp(table.count, 0L, Capacity); i < count; ++i) {
            const auto slot = table.slots[i];
            if (TargetPriority(slot, window, 0, appId) < 0) continue;
            exact = true;
            const RECT target{slot.left, slot.top, slot.right, slot.bottom};
            same = same || EqualRect(&target, &rect);
        }
        MemoryBarrier();
        if (before == table.sequence) return (!appId && !exact) || same;
    }
    return false;
}
inline bool VisibleTarget(const Targets& table, HMONITOR monitor, DWORD owner,
                          HWND source, ULONGLONG program, Destination& result, bool minimizing, ULONGLONG appId = 0) {
    const auto window = reinterpret_cast<UINT_PTR>(source);
    for (int attempt = 0; attempt < 3; ++attempt) {
        const LONG before = table.sequence;
        if (before & 1) { Sleep(1); continue; }
        const HWND bar = static_cast<HWND>(LongToHandle(table.bar));
        const HWND icons = static_cast<HWND>(LongToHandle(table.icons));
        std::vector<dock_slots::Slot> candidates;
        const LONG edge = table.edge;
        for (LONG i = 0, count = std::clamp(table.count, 0L, Capacity); i < count; ++i) {
            const auto slot = table.slots[i];
            if (TargetPriority(slot, window, program, appId) >= 0) candidates.push_back(slot);
        }
        MemoryBarrier();
        if (before != table.sequence) continue;
        if (candidates.empty() || edge < 0 || edge > 3) return false;
        DWORD iconPid = 0, barPid = 0;
        GetWindowThreadProcessId(icons, &iconPid);
        GetWindowThreadProcessId(bar, &barPid);
        if (iconPid != owner || barPid != owner || !IsWindowVisible(icons) || IsIconic(icons) ||
            !IsWindowVisible(bar) || IsIconic(bar)) return false;
        std::stable_sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) {
            return TargetPriority(a, window, program, appId) < TargetPriority(b, window, program, appId);
        });
        const bool exact = TargetPriority(candidates.front(), window, program, appId) < 6;
        for (const auto& match : candidates) {
            if (exact && TargetPriority(match, window, program, appId) >= 6) break;
            const RECT rect{match.left, match.top, match.right, match.bottom};
            if (IsRectEmpty(&rect)) continue;
            const POINT center{(rect.left + rect.right)/2, (rect.top + rect.bottom)/2};
            const HWND hit = GetAncestor(WindowFromPhysicalPoint(center), GA_ROOT);
            // A normal desktop-layer Dock is behind the window being minimized.
            // Its own window (or an owned shadow) can cover the landing point.
            const bool leaving = minimizing && hit &&
                (hit == source || GetAncestor(hit, GA_ROOTOWNER) == source);
            if ((hit == icons || hit == bar || leaving) && MonitorFromPoint(center, MONITOR_DEFAULTTONULL) == monitor) {
                result = {rect, edge};
                return true;
            }
        }
        return false;
    }
    return false;
}
// First-show has no verified existing HWND-to-program relationship. Require a
// real Dock click or an exact published identity, never an executable guess.
inline ULONGLONG FallbackProgram(ULONGLONG program, bool allowProgramFallback, ULONGLONG appId,
                                 bool unresolvedApplicationClick) {
    return allowProgramFallback && !appId && !unresolvedApplicationClick ? program : 0;
}
inline bool Find(HWND source, DWORD owner, Destination& result, bool consumeClick = false, bool clickOnly = false,
                 bool minimizing = false, bool allowProgramFallback = true) {
    const auto monitor = MonitorFromWindow(source, MONITOR_DEFAULTTONULL);
    const auto name = Mapping(monitor, owner);
    if (name.empty()) return false;
    const DWORD access = consumeClick ? FILE_MAP_WRITE : FILE_MAP_READ;
    HANDLE mapping = OpenFileMappingW(access, FALSE, name.c_str());
    if (!mapping) return false;
    auto* table = static_cast<Targets*>(MapViewOfFile(mapping, access, 0, 0, sizeof(Targets)));
    bool matched = false;
    if (table) {
        wchar_t path[32768]{};
        const auto program = GetModuleFileNameW(nullptr,path,32768) ? dock_slots::ProgramKey(path) : 0;
        const auto hwnd = reinterpret_cast<UINT_PTR>(source);
        const auto appId = WindowAppId(source);
        const LONG click = table->click;
        bool unresolvedApplicationClick = false;
        if (consumeClick && click && GetTickCount() - table->clickTime < 3000) {
            const Destination dest = table->clickDestination;
            const bool identity = table->clickWindow ? hwnd == table->clickWindow : table->clickAppId ?
                appId && appId == table->clickAppId :
                program && program == table->clickProgram && ProgramClickMatchesWindow(*table, hwnd, appId, dest.rect);
            unresolvedApplicationClick = table->clickAppId && !identity;
            if (identity && InterlockedCompareExchange(&table->click, 0, click) == click) {
                result = dest;
                matched = true;
            }
        }
        // An unidentified or sibling browser window must not consume an app-ID
        // launch or fall back to the generic browser icon during that launch.
        if (!matched && !clickOnly) matched = VisibleTarget(*table, monitor, owner, source,
            FallbackProgram(program, allowProgramFallback, appId, unresolvedApplicationClick), result, minimizing, appId);
        UnmapViewOfFile(table);
    }
    CloseHandle(mapping);
    return matched;
}
}
