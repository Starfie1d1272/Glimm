#include <windows.h>
#include <shellapi.h>
#include <cwchar>
#include <cstring>
#include <filesystem>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t image[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, image, ARRAYSIZE(image));
    if (!length || length == ARRAYSIZE(image)) return 1;
    auto marker = std::filesystem::path(image);
    marker.replace_extension(L".invocations");
    const HANDLE file = CreateFileW(marker.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 2;
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    const char* line = count == 1 ? "bare\n" : args && count == 2 && !wcscmp(args[1], L"--tag=keep spaces")
        ? "args\n" : "unexpected\n";
    LocalFree(args);
    DWORD written = 0;
    const BOOL ok = WriteFile(file, line, static_cast<DWORD>(strlen(line)), &written, nullptr);
    CloseHandle(file);
    return ok ? 0 : 3;
}
