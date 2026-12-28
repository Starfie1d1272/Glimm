#pragma once
#include "platform/windows/diagnostics/runtime_log.h"
#include "core/widget/widget_preferences_store.h"
#include <windows.h>
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace lume::shell::widget_instance_files {
inline std::string Path(const std::string& primary, std::size_t slot) {
    return slot ? primary + ".instance-" + std::to_string(slot) + ".json" : primary;
}

inline bool PresentOrUnknown(const std::filesystem::path& path) {
    if(GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES)return true;
    const DWORD error=GetLastError();
    return error!=ERROR_FILE_NOT_FOUND&&error!=ERROR_PATH_NOT_FOUND;
}
inline bool PendingPreferenceRecovery(const std::string& path) {
    return PresentOrUnknown(std::filesystem::u8path(path+widget::PreferencesTransactionSuffix));
}

// Delete only the preference store's exact recovery/staging paths and the
// caller's own sidecar. Quarantined and unknown files are never part of reset.
inline bool ClearForReuse(const std::string& path, std::string_view sidecar = {}) {
    std::array<std::string, 6> owned{path + ".bak.tmp", path + ".tmp", path + ".bak", {}, {}, path};
    if (!sidecar.empty()) {
        owned[4] = path + std::string(sidecar);
        owned[3] = owned[4] + ".tmp";
    }
    const auto missing = [](DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; };
    const auto failed = [](const char* reason, DWORD error) {
        platform::windows::diag::Log("widget-instance", std::string(reason) + ": " + std::to_string(error));
        return false;
    };
    // A closed widget with an interrupted preference transaction still owns
    // its recovery images. Never reset that slot before recovery.
    const auto marker=path+widget::PreferencesTransactionSuffix;
    for(const auto* suffix:{"",".tmp",".0.new",".0.old",".1.new",".1.old",".2.new",".2.old"})
        if(PresentOrUnknown(std::filesystem::u8path(marker+suffix)))
            return failed("pending or conflicting instance preference recovery",ERROR_BUSY);
    // Check every exact path before clearing anything. Never remove a directory,
    // link or read-only file; try the next free slot instead.
    std::array<std::filesystem::path, 6> existing{};
    for (std::size_t index = 0; index < owned.size(); ++index) {
        if (owned[index].empty()) continue;
        const auto file = std::filesystem::u8path(owned[index]);
        const DWORD attributes = GetFileAttributesW(file.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (missing(error)) continue;
            return failed("cannot inspect instance file", error);
        }
        if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY))
            return failed("unexpected instance file attributes", attributes);
        existing[index] = file;
    }
    // DeleteFileW is never recursive. Keep the main preferences until last so a
    // sharing failure in a sidecar does not remove the primary record.
    for (const auto& file : existing) {
        if (file.empty() || DeleteFileW(file.c_str())) continue;
        const DWORD error = GetLastError();
        if (!missing(error)) return failed("cannot clear instance file", error);
    }
    return true;
}
}  // namespace lume::shell::widget_instance_files
