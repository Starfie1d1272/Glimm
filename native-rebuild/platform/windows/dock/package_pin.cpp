#include "platform/windows/dock/dock_sources.h"
#include "platform/windows/organizer/organizer_text.h"
#include "platform/windows/shell_location.h"
#include <appmodel.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>
#include <filesystem>

namespace lume::platform::windows::dock_sources {
namespace {
using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;

std::wstring Attribute(IXmlReader& reader, const wchar_t* name) {
    if (reader.MoveToAttributeByName(name, nullptr) != S_OK) return {};
    const wchar_t* value = nullptr;
    std::wstring result;
    if (reader.GetValue(&value, nullptr) == S_OK && value) result = value;
    reader.MoveToElement();
    return result;
}

} // namespace

// An executable can serve several entries, including hidden background hosts.
std::wstring VisibleApplication(IStream& stream, std::wstring_view relative) {
    ComPtr<IXmlReader> reader;
    if (FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) ||
        FAILED(reader->SetInput(&stream))) return {};

    const Path target(relative);
    std::wstring candidate, selected;
    bool applications = false;
    XmlNodeType type{};
    HRESULT status;
    while ((status = reader->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        UINT depth = 0;
        const wchar_t* raw = nullptr;
        if (FAILED(reader->GetDepth(&depth)) || FAILED(reader->GetLocalName(&raw, nullptr))) return {};
        const std::wstring_view name(raw);
        if (depth <= 2) candidate.clear();
        if (depth == 1) applications = name == L"Applications";
        if (applications && depth == 2 && name == L"Application") {
            const Path executable = Attribute(*reader.Get(), L"Executable");
            if (!executable.empty() && !_wcsicmp(executable.lexically_normal().c_str(), target.c_str()))
                candidate = Attribute(*reader.Get(), L"Id");
        } else if (depth == 3 && !candidate.empty() && name == L"VisualElements" &&
                   Attribute(*reader.Get(), L"AppListEntry") != L"none") {
            if (!selected.empty()) return {};
            selected = candidate;
        }
    }
    return status == S_FALSE ? selected : std::wstring{};
}

std::wstring PackagePinId(const std::string& path) {
    const Path image(OrganizerWide(path));
    if (!image.is_absolute() || _wcsicmp(image.extension().c_str(), L".exe") ||
        image != image.lexically_normal()) return {};
    auto package = image.parent_path();
    while (package.has_relative_path() &&
           _wcsicmp(package.parent_path().filename().c_str(), L"WindowsApps"))
        package = package.parent_path();
    if (!package.has_relative_path()) return {};

    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = ARRAYSIZE(family);
    if (PackageFamilyNameFromFullName(package.filename().c_str(), &length, family) != ERROR_SUCCESS) return {};

    // Require one current main package. Resource packs and frameworks are
    // not launch targets. A second match exceeds the buffer and fails closed.
    PWSTR fullName = nullptr;
    wchar_t buffer[PACKAGE_FULL_NAME_MAX_LENGTH + 1]{};
    UINT32 count = 1, characters = ARRAYSIZE(buffer);
    if (FindPackagesByPackageFamily(family, PACKAGE_FILTER_HEAD, &count, &fullName, &characters,
            buffer, nullptr) != ERROR_SUCCESS || count != 1 || !fullName)
        return {};

    wchar_t directory[32768]{};
    length = ARRAYSIZE(directory);
    if (GetPackagePathByFullName(fullName, &length, directory) != ERROR_SUCCESS) return {};
    const Path root(directory);
    if (_wcsicmp(root.parent_path().c_str(), package.parent_path().c_str())) return {};
    // Only open manifests returned by Windows, never a file at the stale path.
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx((root / L"AppxManifest.xml").c_str(),
            STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &stream))) return {};
    const auto id = VisibleApplication(*stream.Get(), image.lexically_relative(package).native());
    if (id.empty()) return {};
    return std::wstring(family) + L"!" + id;
}
} // namespace lume::platform::windows::dock_sources
