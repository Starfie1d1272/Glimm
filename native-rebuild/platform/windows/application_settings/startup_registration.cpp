#include "platform/windows/application_settings/application_settings_ports.h"
#include "platform/windows/application_settings/startup_task.h"
#include "platform/windows/product_identity.h"
#include <windows.h>
#include <utility>
#include <array>

namespace lume::platform::windows {
namespace {
using namespace application_settings;
constexpr wchar_t RunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr auto& RunValue = product::StableName;
constexpr DWORD MaxBytes = 65536;
constexpr wchar_t ApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
struct RegistryKey {
    HKEY value = nullptr;
    ~RegistryKey() { if (value) RegCloseKey(value); }
};
class StartupRegistration final : public IStartupRegistration {
public:
    StartupRegistration(bool verification, RetireLegacyTask retire)
        : verification_(verification), executable_(verification ? L"" : ApplicationSettingsExecutablePath()),
          retire_(std::move(retire)) {}
    bool Read(StartupEntry& entry) override {
        entry = {};
        if (verification_) return true;
        RegistryKey key;
        const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, RunKey, 0,
                                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key.value);
        if (opened == ERROR_FILE_NOT_FOUND) { RetireTask(); return true; }
        if (opened != ERROR_SUCCESS) return false;
        if (!ReadValue(key.value, entry) || !ReadApproval(entry)) return false;
        if (Owned(entry)) RetireTask();
        return true;
    }
    bool Write(const StartupEntry& entry) override {
        if (verification_ || entry.bytes.size() > MaxBytes || !Owned(entry)) return false;
        RegistryKey key;
        if (!entry.exists) {
            const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, RunKey, 0,
                                              KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &key.value);
            if (opened == ERROR_FILE_NOT_FOUND) { RetireTask(); return true; }
            if (opened != ERROR_SUCCESS) return false;
        } else if (RegCreateKeyExW(HKEY_CURRENT_USER, RunKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                                  KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr,
                                  &key.value, nullptr) != ERROR_SUCCESS) return false;
        StartupEntry previous;
        Approval approval;
        // Read both raw values before taking ownership of a change. An
        // orphaned approval value may survive removal of the Run entry.
        if (!ReadValue(key.value, previous) || !ReadApprovalValue(approval) || !Owned(previous)) return false;
        if (previous.exists) previous.disabledByUser = approval.Disabled();
        if (SameStartupEntry(previous, entry)) { RetireTask(); return true; }
        if (!entry.exists) {
            const auto deleted = RegDeleteValueW(key.value, RunValue);
            const bool ok = deleted == ERROR_SUCCESS || deleted == ERROR_FILE_NOT_FOUND;
            if (ok) RetireTask();
            return ok;
        }
        // Write approval before Run so an approval failure cannot leave a
        // half-migrated Run command. If the Run write fails, restore the exact
        // approval bytes only while the values still belong to this attempt.
        auto desiredApproval = approval;
        if (!desiredApproval.size && entry.disabledByUser) return false;
        if (desiredApproval.size)
            desiredApproval.bytes[0] = static_cast<BYTE>((desiredApproval.bytes[0] & ~1) | (entry.disabledByUser ? 1 : 0));
        if (!ReplaceApproval(approval, desiredApproval)) return false;
        StartupEntry current;
        const bool unchanged = ReadValue(key.value, current) && SameRun(current, previous);
        Approval currentApproval;
        const bool approvalConfirmed = ReadApprovalValue(currentApproval) && currentApproval == desiredApproval;
        if (!unchanged || !approvalConfirmed || RegSetValueExW(key.value, RunValue, 0, entry.type,
                entry.bytes.data(), static_cast<DWORD>(entry.bytes.size())) != ERROR_SUCCESS) {
            // Do not overwrite a concurrently changed Run entry or approval.
            if (ReadValue(key.value, current) && SameRun(current, previous))
                ReplaceApproval(desiredApproval, approval);
            return false;
        }
        RetireTask();
        return true;
    }
private:
    struct Approval {
        std::array<BYTE, 16> bytes{};
        DWORD size = 0;
        bool Disabled() const { return size && (bytes[0] & 1) != 0; }
        bool operator==(const Approval& other) const { return size == other.size && bytes == other.bytes; }
    };
    static bool SameRun(const StartupEntry& a, const StartupEntry& b) {
        return a.exists == b.exists && (!a.exists || (a.type == b.type && a.bytes == b.bytes));
    }
    static bool ReadApprovalValue(HKEY key, Approval& approval) {
        approval = {};
        DWORD size = static_cast<DWORD>(approval.bytes.size()), type = 0;
        const auto result = RegQueryValueExW(key, RunValue, nullptr, &type, approval.bytes.data(), &size);
        if (result == ERROR_FILE_NOT_FOUND) return true;
        if (result != ERROR_SUCCESS || type != REG_BINARY || !size || size > approval.bytes.size()) return false;
        approval.size = size;
        return true;
    }
    static bool ReadApprovalValue(Approval& approval) {
        approval = {};
        RegistryKey key;
        const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, ApprovedKey, 0, KEY_QUERY_VALUE, &key.value);
        if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) return true;
        return opened == ERROR_SUCCESS && ReadApprovalValue(key.value, approval);
    }
    static bool ReadApproval(StartupEntry& entry) {
        if (!entry.exists) return true;
        Approval approval;
        if (!ReadApprovalValue(approval)) return false;
        entry.disabledByUser = approval.Disabled();
        return true;
    }
    static bool ReplaceApproval(const Approval& expected, const Approval& desired) {
        if (expected == desired) return true;
        RegistryKey key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, ApprovedKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key.value) != ERROR_SUCCESS) return false;
        Approval actual;
        if (!ReadApprovalValue(key.value, actual) || !(actual == expected)) return false;
        if (!desired.size) return RegDeleteValueW(key.value, RunValue) == ERROR_SUCCESS;
        return RegSetValueExW(key.value, RunValue, 0, REG_BINARY, desired.bytes.data(), desired.size) == ERROR_SUCCESS;
    }
    // Single native Run entry; old versions also created a logon task.
    // Retire that duplicate once per process, retrying only on failure.
    void RetireTask() {
        if (!retired_ && retire_) retired_ = retire_();
    }
    bool Owned(const StartupEntry& entry) const {
        if (!StartupCommand(executable_)) return false;
        const auto kind = ClassifyStartupEntry(entry, executable_);
        return kind == StartupEntryKind::Missing || kind == StartupEntryKind::Current || kind == StartupEntryKind::Legacy;
    }
    static bool ReadValue(HKEY key, StartupEntry& entry) {
        entry = {};
        DWORD type = 0, size = 0;
        const auto queried = RegQueryValueExW(key, RunValue, nullptr, &type, nullptr, &size);
        if (queried == ERROR_FILE_NOT_FOUND) return true;
        if (queried != ERROR_SUCCESS || size > MaxBytes) return false;
        StartupEntry result{true, type, std::vector<std::uint8_t>(size)};
        if (RegQueryValueExW(key, RunValue, nullptr, &type, result.bytes.data(), &size) != ERROR_SUCCESS ||
            size > result.bytes.size()) return false;
        result.type = type;
        result.bytes.resize(size);
        entry = std::move(result);
        return true;
    }
    bool verification_ = false;
    std::wstring executable_;
    RetireLegacyTask retire_;
    bool retired_ = false;
};
}
std::shared_ptr<application_settings::IStartupRegistration> CreateApplicationStartupRegistration(
    bool verification, RetireLegacyTask retire) {
    return std::make_shared<StartupRegistration>(verification, std::move(retire));
}
std::wstring ApplicationSettingsExecutablePath() {
    for (DWORD size = 512; size <= 32768; size *= 2) {
        std::wstring path(size, L'\0');
        const auto copied = GetModuleFileNameW(nullptr, path.data(), size);
        if (!copied) return {};
        if (copied < size) { path.resize(copied); return path; }
    }
    return {};
}
}
