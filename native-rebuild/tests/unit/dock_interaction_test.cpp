// Regress the user-visible running Dock path, on a private desktop by default.
#include "platform/windows/dock/dock_window.h"
#include "platform/windows/dock/dock_slots.h"
#include "platform/windows/dock/dock_animation_targets.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include <windowsx.h>
#include <objbase.h>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace lume::platform::windows;
using lume::dock::Item;
using lume::dock::Kind;
namespace {
void Check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::fflush(stderr); std::exit(1); }
}
void Pump(DWORD ms) {
    const auto end = GetTickCount64() + ms;
    do {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            // Synthetic mouse input, independent of the user's real cursor.
            if (msg.message == WM_MOUSELEAVE) continue;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        Sleep(2);
    } while (GetTickCount64() < end);
}
HWND Find(const wchar_t* name) {
    struct Search { const wchar_t* name; HWND found = nullptr; } search{name};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(data);
        wchar_t cls[128]{}; GetClassNameW(hwnd, cls, 128);
        if (wcscmp(cls, s.name) == 0) { s.found = hwnd; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}
bool GalleryVisible(HWND window) {
    // Hover labels and window galleries deliberately share the same HWND
    // class. Only the latter is an interactive window preview.
    return window && IsWindowVisible(window) && !(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TRANSPARENT);
}
std::wstring Title(HWND window) {
    wchar_t title[512]{}; GetWindowTextW(window, title, 512); return title;
}
LPARAM At(const DockWindow& dock, std::size_t i) {
    RECT r = dock.IconBounds(i), layer{}; GetWindowRect(dock.Handle(), &layer);
    return MAKELPARAM((r.left + r.right) / 2 - layer.left, (r.top + r.bottom) / 2 - layer.top);
}
LPARAM Move(LPARAM p, int dx, int dy = 0) { return MAKELPARAM(GET_X_LPARAM(p) + dx, GET_Y_LPARAM(p) + dy); }
void Hover(DockWindow& dock, std::size_t i) {
    SendMessageW(dock.Handle(), WM_MOUSEMOVE, 0, At(dock, i)); Pump(600);
}
LPARAM Drag(DockWindow& dock, std::size_t i, int dx, int dy = 0) {
    Hover(dock, i);
    const auto p = At(dock, i);
    SendMessageW(dock.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, p);
    for (int n = 1; n <= 24; ++n) {
        SendMessageW(dock.Handle(), WM_MOUSEMOVE, MK_LBUTTON, Move(p, dx * n / 24, dy * n / 24));
        Pump(16);
    }
    Pump(180);
    return Move(p, dx, dy);
}
void Release(DockWindow& dock, LPARAM p) {
    SendMessageW(dock.Handle(), WM_LBUTTONUP, 0, p);
    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0); Pump(650);
}
void CALLBACK ChoosePenultimate(HWND, UINT, UINT_PTR timer, DWORD) {
    const auto menu = Find(L"LumeWidgetMenuWindow");
    if (!menu) return;
    KillTimer(nullptr, timer);
    PostMessageW(menu, WM_KEYDOWN, VK_END, 0);
    PostMessageW(menu, WM_KEYDOWN, VK_UP, 0);
    PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 0);
}
void CALLBACK ChooseFirst(HWND, UINT, UINT_PTR timer, DWORD) {
    const auto menu = Find(L"LumeWidgetMenuWindow");
    if (!menu) return;
    KillTimer(nullptr, timer);
    PostMessageW(menu, WM_KEYDOWN, VK_HOME, 0);
    PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 0);
}
constexpr COLORREF FirstFixtureColor = RGB(223, 238, 250);
constexpr COLORREF SecondFixtureColor = RGB(235, 226, 248);
void PaintFixture(HWND hwnd, HDC dc, RECT rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(30, 70, 120));
    const auto title = Title(hwnd);
    DrawTextW(dc, title.c_str(), -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}
std::vector<HWND> closeRequests;
LRESULT CALLBACK FixtureProcedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) { closeRequests.push_back(hwnd); return 0; }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{}; const auto dc = BeginPaint(hwnd, &paint);
        RECT rect{}; GetClientRect(hwnd, &rect);
        PaintFixture(hwnd, dc, rect, FirstFixtureColor);
        EndPaint(hwnd, &paint); return 0;
    }
    return DefWindowProcW(hwnd, message, w, l);
}
// Publish the content of an owned test window through the normal Dock snapshot
// path so the pixel comparison also runs without a visible DWM desktop.
HANDLE FixtureSnapshot(HWND hwnd, COLORREF color) {
    const auto name = dock_slots::SnapshotName(reinterpret_cast<std::uint64_t>(hwnd));
    const auto mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, dock_slots::SnapshotBytes, name.c_str());
    Check(mapping && GetLastError() != ERROR_ALREADY_EXISTS, "own fixture snapshot mapping");
    auto* bytes = static_cast<unsigned char*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, dock_slots::SnapshotBytes));
    Check(bytes != nullptr, "map fixture snapshot pixels");
    auto& header = *reinterpret_cast<dock_slots::SnapshotHeader*>(bytes);
    header.serial = 1;
    header.width = dock_slots::SnapshotSide;
    header.height = header.width * 9 / 16;
    BITMAPINFO info{};
    auto& dib = info.bmiHeader;
    dib.biSize = sizeof(dib);
    dib.biWidth = header.width;
    dib.biHeight = -header.height;
    dib.biPlanes = 1;
    dib.biBitCount = 32;
    dib.biCompression = BI_RGB;
    void* nativePixels = nullptr;
    const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &nativePixels, nullptr, 0);
    const auto dc = CreateCompatibleDC(nullptr);
    Check(bitmap && nativePixels && dc, "create fixture snapshot surface");
    const auto previous = SelectObject(dc, bitmap);
    PaintFixture(hwnd, dc, {0, 0, header.width, header.height}, color);
    GdiFlush();
    const auto* source = static_cast<const std::uint32_t*>(nativePixels);
    auto* destination = reinterpret_cast<std::uint32_t*>(bytes + sizeof(header));
    for (LONG i = 0; i < header.width * header.height; ++i) destination[i] = source[i] | 0xff000000U;
    SelectObject(dc, previous);
    DeleteDC(dc);
    DeleteObject(bitmap);
    InterlockedExchange(&header.serial, 2);
    UnmapViewOfFile(bytes);
    return mapping;
}
void ExportPreview(const WidgetBitmap& bitmap) {
    const DWORD size = GetEnvironmentVariableW(L"LUME_DOCK_PREVIEW_BMP", nullptr, 0);
    if (!size) return;
    std::wstring path(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"LUME_DOCK_PREVIEW_BMP", path.data(), size);
    Check(written && written < size, "read Dock preview export path");

    // Flatten the premultiplied preview over a fixed neutral backdrop.
    auto pixels = bitmap.pixels;
    for (auto& pixel : pixels) {
        const unsigned remaining = 255 - (pixel >> 24);
        pixel = (pixel & 0xffffffU) + ((remaining * 83 / 255) << 16) +
            ((remaining * 94 / 255) << 8) + (remaining * 112 / 255);
    }
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = static_cast<LONG>(bitmap.width);
    info.biHeight = -static_cast<LONG>(bitmap.height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = static_cast<DWORD>(pixels.size() * sizeof(pixels[0]));
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + info.biSizeImage;
    FILE* stream = nullptr;
    Check(_wfopen_s(&stream, path.c_str(), L"wb") == 0 && stream, "open Dock preview export");
    const bool saved = std::fwrite(&file, sizeof(file), 1, stream) == 1 &&
        std::fwrite(&info, sizeof(info), 1, stream) == 1 &&
        std::fwrite(pixels.data(), sizeof(pixels[0]), pixels.size(), stream) == pixels.size();
    Check(std::fclose(stream) == 0 && saved, "save rendered Dock preview");
}
void Scenario(bool visual) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc{}; wc.lpfnWndProc = FixtureProcedure; wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LumeDockInteractionFixture"; wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    RegisterClassW(&wc);
    HWND first = CreateWindowExW(0, wc.lpszClassName, L"文档一 · Lume 预览验证", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, 620, 360, nullptr, nullptr, wc.hInstance, nullptr);
    HWND second = CreateWindowExW(0, wc.lpszClassName, L"文档二 · Lume 预览验证", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        180, 140, 620, 360, nullptr, nullptr, wc.hInstance, nullptr);
    Check(first && second, "fixture windows created");
    ShowWindow(first, SW_SHOWNOACTIVATE); ShowWindow(second, SW_SHOWNOACTIVATE);
    UpdateWindow(first); UpdateWindow(second);
    const auto h1 = reinterpret_cast<std::uint64_t>(first), h2 = reinterpret_cast<std::uint64_t>(second);
    std::vector<lume::dock::ProgramWindow> windows{{"C:/A.exe", "文档一", h1, false}};
    std::string activated, contextual, discarded;
    std::uint64_t selected = 0;
    unsigned places = 0, collections = 0;
    DockWindow* view = nullptr;
    DockWindowPorts ports;
    ports.slotsName = L"Local\\LumeDockInteractionSlots-" + std::to_wstring(GetCurrentProcessId());
    ports.icon = [](const Item&) {
        auto image = std::make_shared<WidgetBitmap>(); image->width = image->height = 48;
        image->pixels.assign(48 * 48, 0xff3388cc); return image;
    };
    ports.windowsFor = [&](const Item&) { return windows; };
    ports.focusWindow = [&](std::uint64_t handle) { selected = handle; };
    ports.activate = [&](std::size_t i, HWND) { activated = view->ItemAt(i)->path; };
    ports.context = [&](std::size_t i, POINT) { contextual = view->ItemAt(i)->path; };
    ports.place = [&](std::size_t, std::size_t, std::size_t) { ++places; };
    ports.collect = [&](const std::string&, const std::string&) { ++collections; return true; };
    ports.discard = [&](const Item& item) { discarded = item.path; };
    DockWindow dock(wc.hInstance, ports); view = &dock;
    std::vector<Item> items{{Kind::Launchpad}, {Kind::Collection, "collection:fixture", "收纳"},
        {Kind::Pinned, "C:/pin1.exe", "左一", false, 0}, {Kind::Pinned, "C:/pin2.exe", "左二", false, 1},
        {Kind::Separator}, {Kind::Running, "C:/A.exe", "应用 A", true},
        {Kind::Running, "C:/B.exe", "应用 B", true}, {Kind::Running, "C:/C.exe", "应用 C", true}};
    // Only the application area is visible. Observe the real popup moving inward on each edge.
    Item pinned{Kind::Pinned, "C:/A.lnk", "Pinned A", true, 0};
    pinned.target = windows.front().executable;
    BOOL animation = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animation, 0);
    for (auto edge : {lume::dock::Edge::Bottom, lume::dock::Edge::Top, lume::dock::Edge::Left, lume::dock::Edge::Right}) {
        DockAppearance look;
        look.edge = edge;
        look.transparent = true;
        Check(dock.Show({pinned, items[3]}, look), "show pinned apps without a running area");
        Pump(300);
        Hover(dock, 1);
        HWND gallery = Find(L"LumeNativeDockPreview");
        Check(!GalleryVisible(gallery), "closed pin has no gallery");
        Check(gallery && IsWindowVisible(gallery) && (GetWindowLongPtrW(gallery,GWL_EXSTYLE)&WS_EX_TRANSPARENT),
              "closed pin still displays a click-through hover label");
        SendMessageW(dock.Handle(), WM_MOUSEMOVE, 0, At(dock, 0));
        Pump(350);
        gallery = Find(L"LumeNativeDockPreview");
        Check(!GalleryVisible(gallery), "brief hover keeps the gallery closed");
        const auto timeout = GetTickCount64() + 1000;
        do { Pump(3); gallery = Find(L"LumeNativeDockPreview"); }
        while (!GalleryVisible(gallery) && GetTickCount64() < timeout);
        Check(GalleryVisible(gallery), "running pin opens the window gallery without the running area");
        RECT start{}, end{};
        GetWindowRect(gallery, &start); Pump(300); GetWindowRect(gallery, &end);
        const LONG dx = end.left - start.left, dy = end.top - start.top;
        if (animation) {
            const auto inward = edge == lume::dock::Edge::Bottom ? -dy : edge == lume::dock::Edge::Top ? dy :
                                edge == lume::dock::Edge::Left ? dx : -dx;
            Check(inward > 1, "gallery slides inward from its Dock edge");
        } else Check(dx == 0 && dy == 0, "reduced motion shows the final gallery immediately");
    }
    // Two similar Explorer-style windows: the gallery uses each current HWND
    // caption even when its enumerated entry held an older title.
    DockAppearance leftPreview;
    leftPreview.edge = lume::dock::Edge::Left;
    leftPreview.transparent = true;
    leftPreview.iconScale = 125;
    windows.push_back({"C:/A.exe", "过期的窗口标题", h2, false});
    SetWindowTextW(first, L"主文件夹");
    SetWindowTextW(second, L"jmetter");
    const auto firstSnapshot = FixtureSnapshot(first, FirstFixtureColor);
    const auto secondSnapshot = FixtureSnapshot(second, SecondFixtureColor);
    auto previewItem = items[5];
    previewItem.window = h1;
    Check(dock.Show({previewItem}, leftPreview), "show running preview on an enlarged left Dock");
    Pump(300);
    Hover(dock, 0);
    Pump(250);
    const HWND leftGallery = Find(L"LumeNativeDockPreview");
    RECT leftGalleryBounds{}, leftBarBounds{};
    const auto leftMonitor = MonitorFromWindow(dock.Handle(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO leftMonitorInfo{sizeof(leftMonitorInfo)};
    Check(leftGallery && IsWindowVisible(leftGallery) && GetWindowRect(leftGallery, &leftGalleryBounds) &&
          GetWindowRect(dock.BarHandle(), &leftBarBounds) && GetMonitorInfoW(leftMonitor, &leftMonitorInfo),
          "left gallery and work area are available");
    Check(leftGalleryBounds.left >= leftBarBounds.right && leftGalleryBounds.top >= leftMonitorInfo.rcWork.top &&
          leftGalleryBounds.right <= leftMonitorInfo.rcWork.right && leftGalleryBounds.bottom <= leftMonitorInfo.rcWork.bottom,
          "left gallery stays inside the work area beside the enlarged Dock");
    Check(dock.PreviewCaption(h1) == L"主文件夹" && dock.PreviewCaption(h2) == L"jmetter",
          "every card draws the title of its own current source window");
    const auto& bitmap = dock.PreviewBitmap();
    const auto scale = [dpi = GetDpiForWindow(leftGallery)](int dip) { return MulDiv(dip, static_cast<int>(dpi), 96); };
    const auto width = static_cast<int>(bitmap.width);
    const auto height = static_cast<int>(bitmap.height);
    Check(width == leftGalleryBounds.right - leftGalleryBounds.left &&
        height == leftGalleryBounds.bottom - leftGalleryBounds.top &&
        bitmap.pixels.size() == static_cast<std::size_t>(width) * height &&
        width >= 2 * scale(100) && height > scale(90), "read the two rendered preview cards");
    const auto pixel = [&](int x, int y) { return bitmap.pixels[static_cast<std::size_t>(y) * bitmap.width + x]; };
    const auto alpha = [&](int x, int y) { return pixel(x, y) >> 24; };
    const int firstCenter = width / 4, secondCenter = width * 3 / 4, gap = width / 2;
    for (int y = scale(18); y <= scale(54); ++y) {
        Check(alpha(firstCenter, y) >= 230 && alpha(secondCenter, y) >= 230,
            "a continuous card surface joins each caption and thumbnail");
        Check(alpha(gap, y) == 0, "the space between the two cards stays transparent");
    }
    Check(alpha(0, 0) < 32 && alpha(width - 1, 0) < 32, "outer card corners stay rounded");
    const auto matchesColor = [](std::uint32_t actual, COLORREF expected) {
        return std::abs(static_cast<int>((actual >> 16) & 255) - GetRValue(expected)) <= 3 &&
               std::abs(static_cast<int>((actual >> 8) & 255) - GetGValue(expected)) <= 3 &&
               std::abs(static_cast<int>(actual & 255) - GetBValue(expected)) <= 3;
    };
    Check(matchesColor(pixel(firstCenter, scale(72)), FirstFixtureColor) &&
        matchesColor(pixel(secondCenter, scale(72)), SecondFixtureColor),
        "each card contains pixels from its own source window");
    ExportPreview(bitmap);

    const auto click = [&](int x, int y) {
        const auto point = MAKELPARAM(x, y);
        SendMessageW(leftGallery, WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(leftGallery, WM_LBUTTONUP, 0, point);
    };
    click(gap, scale(28));
    Check(!selected && IsWindowVisible(leftGallery), "clicking between cards does not select a window");
    click(secondCenter, scale(28));
    Check(selected == h2 && !IsWindowVisible(leftGallery), "the former caption gap activates its card's window");
    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0);
    Hover(dock,0); Pump(250);
    Check(GalleryVisible(leftGallery),"reopen preview with two windows");
    const int secondCloseX=width-scale(18);
    const auto closePoint=MAKELPARAM(secondCloseX,scale(20));
    SendMessageW(leftGallery, WM_LBUTTONDOWN, MK_LBUTTON, closePoint);
    SendMessageW(leftGallery, WM_MOUSELEAVE, 0, 0);
    SendMessageW(leftGallery, WM_MOUSEMOVE, 0, closePoint);
    SendMessageW(leftGallery, WM_LBUTTONUP, 0, closePoint); Pump(50);
    Check(closeRequests.empty() && GalleryVisible(leftGallery), "leaving and reentering cancels a stale close press");
    SendMessageW(leftGallery, WM_LBUTTONDOWN, MK_LBUTTON, closePoint);
    SendMessageW(leftGallery, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), closePoint);
    SendMessageW(leftGallery, WM_LBUTTONUP, 0, closePoint); Pump(50);
    Check(closeRequests.empty() && GalleryVisible(leftGallery), "rebuilding the same preview page cancels a stale close press");
    click(secondCloseX,scale(20)); Pump(50);
    Check(closeRequests==std::vector<HWND>{second} && IsWindow(first) && IsWindow(second),
        "close button posts WM_CLOSE only to the requested window and leaves its confirmation decision alone");
    Check(!IsWindowVisible(leftGallery),"window close dismisses preview");
    CloseHandle(secondSnapshot);
    CloseHandle(firstSnapshot);
    windows.pop_back();

    items[5].window = h1;
    Check(dock.Show(items, false), "running Dock shows"); Pump(650);
    Hover(dock, 5);
    auto popup = Find(L"LumeNativeDockPreview");
    Check(popup && IsWindowVisible(popup) && Title(popup).find(L"1 个窗口") != std::wstring::npos,
        "single running window has a visible preview and count");
    Check(!(GetWindowLongPtrW(popup, GWL_EXSTYLE) & WS_EX_TRANSPARENT), "preview receives clicks");
    Check(dock.SummonTemporarily(), "summon Dock for a preview");
    SendMessageW(dock.Handle(), WM_CANCELMODE, 0, 0);
    Hover(dock, 5); Pump(250);
    RECT popupBounds{}; GetWindowRect(popup, &popupBounds);
    POINT middle{(popupBounds.left + popupBounds.right)/2, (popupBounds.top + popupBounds.bottom)/2};
    Check(IsWindowVisible(popup) && (GetWindowLongPtrW(popup, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
          dock.ContainsPreviewPoint(middle), "summoned preview follows the Dock and receives clicks outside the bar");
    const int unit = static_cast<int>(GetDpiForWindow(popup));
    const auto card = [&](int column) { return MAKELPARAM(MulDiv(110 + column * 224, unit, 96), MulDiv(105, unit, 96)); };
    SendMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, card(0));
    SendMessageW(popup, WM_LBUTTONUP, 0, card(0));
    Check(selected == h1 && !IsWindowVisible(popup), "single preview selects its HWND and dismisses");
    dock.RestoreDesktopLayer();
    Check(!dock.ContainsPreviewPoint(middle), "closing a summoned preview releases its click area");
    windows.push_back({"C:/A.exe", "文档二", h2, false});
    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0); Hover(dock, 5);
    Check(IsWindowVisible(popup) && Title(popup).find(L"2 个窗口") != std::wstring::npos, "all grouped windows appear");
    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0); Pump(150);
    Check(IsWindowVisible(popup), "preview stays visible while crossing the gap");
    SendMessageW(popup, WM_MOUSEMOVE, 0, card(1)); Pump(400);
    Check(IsWindowVisible(popup), "entering the preview cancels its dismissal");
    if (visual) { Pump(45000); }  // Allow a screenshot without racing the gallery timeout.
    SendMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, card(1));
    SendMessageW(popup, WM_LBUTTONUP, 0, card(1));
    Check(selected == h2, "second card selects the second HWND");
    Hover(dock, 5);
    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0); Pump(450);
    Check(!IsWindowVisible(popup), "leaving the Dock and gallery dismisses it");

    SendMessageW(dock.Handle(), WM_MOUSELEAVE, 0, 0); Pump(600);
    const RECT left1 = dock.IconBounds(2), left2 = dock.IconBounds(3);
    const int pitch = dock.IconBounds(6).left - dock.IconBounds(5).left;
    Release(dock, Drag(dock, 5, pitch * 2 + pitch / 3));
    Check(dock.IconBounds(6).left < dock.IconBounds(7).left && dock.IconBounds(7).left < dock.IconBounds(5).left,
        "right icons actually reorder past two neighbours");
    Check(std::abs(dock.IconBounds(2).left - left1.left) <= 2 && std::abs(dock.IconBounds(3).left - left2.left) <= 2,
        "right reorder returns left icons to unchanged positions");
    Check(places == 0 && collections == 0, "right reorder never writes pinned order");
    dock.Show(items, false); Pump(650);
    Check(dock.IconBounds(7).left < dock.IconBounds(5).left, "refresh retains running order");
    SendMessageW(dock.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, At(dock, 5));
    SendMessageW(dock.Handle(), WM_LBUTTONUP, 0, At(dock, 5));
    SendMessageW(dock.Handle(), WM_RBUTTONUP, 0, At(dock, 5));
    Check(activated == "C:/A.exe" && contextual == "C:/A.exe", "reordered click and context keep application identity");

    Drag(dock, 5, left1.left - dock.IconBounds(5).left);
    SendMessageW(dock.Handle(), WM_KEYDOWN, VK_ESCAPE, 0); Pump(650);
    Check(places == 0 && dock.IconBounds(7).left < dock.IconBounds(5).left, "Escape cancels cross-section pinning and restores running order");
    const auto runningPoint = At(dock, 5);
    Drag(dock, 5, left1.left - dock.IconBounds(5).left);
    Release(dock, runningPoint);
    Check(places == 0 && discarded.empty(), "returning to running area before release cancels pinning");
    auto away = Drag(dock, 5, 0, -MulDiv(200, unit, 96));
    const auto ghost = Find(L"LumeNativeDockDragIcon");
    Check(dock.Removing() && ghost && IsWindowVisible(ghost) && Title(ghost) == L"关闭窗口",
        "dragging running icon outside displays close-window feedback");
    if (visual) { Pump(12000); }
    auto back = At(dock, 2);
    SendMessageW(dock.Handle(), WM_MOUSEMOVE, MK_LBUTTON, back); Pump(250);
    Check(!dock.Removing(), "returning to Dock cancels close feedback");
    Release(dock, back);
    Check(discarded.empty() && places == 1 && collections == 0, "dropping back into the apps section pins rather than closing or collecting");
    Check(dock.IconBounds(2).left < dock.IconBounds(3).left && dock.IconBounds(3).left < dock.IconBounds(5).left,
        "left pinned icons remain before all running icons");
    away = Drag(dock, 5, 0, -MulDiv(200, unit, 96));
    auto refreshed = items; refreshed.erase(refreshed.begin() + 6);
    dock.Show(refreshed, false); // refresh while capture is held
    Release(dock, away);
    Check(discarded == "C:/A.exe", "drag-out closes the captured application despite pending refresh");
    Check(dock.IconBounds(2).left < dock.IconBounds(3).left, "drag-out preserves left order");
    SetTimer(nullptr, 0, visual ? 12000 : 30, ChoosePenultimate);
    Check(LumeWidgetMenu::ShowDockItem(dock.Handle(), {300, 300}, true, false, false, true) == 21,
        "left remove action is directly above Close Dock");
    SetTimer(nullptr, 0, visual ? 12000 : 30, ChoosePenultimate);
    Check(LumeWidgetMenu::ShowDockItem(dock.Handle(), {300, 300}, false, false, false, true, false, false, true) == 24,
        "right close-window action is directly above Close Dock");
    SetTimer(nullptr, 0, 30, ChooseFirst);
    Check(LumeWidgetMenu::ShowDockItem(dock.Handle(), {300, 300}, true, false, false, true) == 40,
        "pinned Dock menu starts with new collection instead of open location");
    dock.Stop();
    // Same executable, distinct real HWNDs: a browser PWA and its sibling
    // must not consume one another's click or use the generic browser tile.
    const auto screen = MonitorFromWindow(first, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    Check(GetMonitorInfoW(screen, &info), "read anchor fixture monitor");
    const RECT a{info.rcWork.right-170,info.rcWork.bottom-100,info.rcWork.right-110,info.rcWork.bottom-40};
    const RECT b{a.right+10,a.top,a.right+70,a.bottom};
    HWND tile=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,
        L"STATIC",L"Dock anchor fixture",WS_POPUP|WS_VISIBLE,
        a.left,a.top,b.right-a.left,a.bottom-a.top,nullptr,nullptr,wc.hInstance,nullptr);
    Check(tile!=nullptr,"create private Dock anchor surface");
    wchar_t exe[32768]{};
    Check(GetModuleFileNameW(nullptr,exe,32768)!=0,"read fixture executable");
    const auto program=dock_slots::ProgramKey(exe);
    dock_animation::Targets table{};
    table.icons=table.bar=HandleToLong(tile);
    table.count=2;
    table.slots[0]={dock_slots::ProgramSlot,dock_animation::RunningArea,program,a.left,a.top,a.right,a.bottom};
    table.slots[1]={dock_slots::WindowSlot,0,reinterpret_cast<UINT_PTR>(second),b.left,b.top,b.right,b.bottom};
    dock_animation::Publisher publisher;
    publisher.Publish(screen,table);
    dock_animation::Destination destination{};
    // WindowFromPhysicalPoint can only observe the active desktop. Seed the
    // fixture's own shared mapping exactly as a validated click publisher does.
    HANDLE mapping=OpenFileMappingW(FILE_MAP_WRITE,FALSE,
        dock_animation::Mapping(screen,GetCurrentProcessId()).c_str());
    auto* shared=mapping ? static_cast<dock_animation::Targets*>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,
        sizeof(dock_animation::Targets))) : nullptr;
    Check(shared!=nullptr,"read private click fixture mapping");
    const auto seedAnchorClick=[&](ULONGLONG window) {
        shared->clickProgram=program; shared->clickWindow=window; shared->clickAppId=0;
        shared->clickDestination={a,0}; shared->clickTime=GetTickCount();
        InterlockedExchange(&shared->click,1);
    };
    seedAnchorClick(reinterpret_cast<UINT_PTR>(first));
    Check(!dock_animation::Find(second,GetCurrentProcessId(),destination,true,true),
          "same-executable sibling cannot consume another HWND's click");
    Check(dock_animation::Find(first,GetCurrentProcessId(),destination,true,true) && EqualRect(&destination.rect,&a),
          "actual clicked HWND still consumes its own anchor");
    seedAnchorClick(0);
    Check(!dock_animation::Find(second,GetCurrentProcessId(),destination,true,true),
          "program-only stale click cannot steal a different exact PWA anchor");
    Check(dock_animation::TargetPriority(table.slots[1],reinterpret_cast<UINT_PTR>(second),program) <
          dock_animation::TargetPriority(table.slots[0],reinterpret_cast<UINT_PTR>(second),program),
          "exact direct HWND takes precedence over generic running executable");
    Check(dock_animation::Find(first,GetCurrentProcessId(),destination,true,true,false,false) && EqualRect(&destination.rect,&a),
          "ordinary program-only first show still uses its real clicked anchor");
    // Cold PWA launch: a fresh hidden HWND has its own explicit window
    // AppUserModelID. Recreate it, rather than restore either prior HWND.
    const auto createPwa=[&](const wchar_t* id) {
        HWND window=CreateWindowExW(0,wc.lpszClassName,L"Cold PWA",WS_OVERLAPPEDWINDOW,
            100,100,620,360,nullptr,nullptr,wc.hInstance,nullptr);
        Check(window && !IsWindowVisible(window),"new PWA is still before its first show");
        if (id) {
            IPropertyStore* properties=nullptr;
            Check(SUCCEEDED(SHGetPropertyStoreForWindow(window,IID_PPV_ARGS(&properties))),"get real window property store");
            PROPVARIANT value{}; value.vt=VT_LPWSTR; value.pwszVal=const_cast<wchar_t*>(id);
            Check(SUCCEEDED(properties->SetValue(PKEY_AppUserModel_ID,value)) && SUCCEEDED(properties->Commit()),
                  "set explicit AUMID before first show");
            properties->Release();
        }
        return window;
    };
    constexpr auto pwaId=L"Fixture.Browser_s6bdmwz426cgr!Zashboard";
    const HWND oldPwa=createPwa(pwaId);
    DestroyWindow(oldPwa);
    const HWND sibling=createPwa(L"Fixture.Browser_s6bdmwz426cgr!Other"), unknown=createPwa(nullptr), relaunched=createPwa(pwaId);
    Check(!dock_animation::AppIdKey(L"Chrome") && !dock_animation::AppIdKey(L"Chrome.UserData.Profile1"),
          "generic Chrome and profile AUMIDs must not be cold application anchors");
    const auto appId=dock_animation::AppIdKey(pwaId);
    Check(dock_animation::WindowAppId(relaunched)==appId,"real pre-show AUMID is available for recreated PWA");
    table.count=3;
    table.slots[2]={dock_animation::AppIdSlot,0,appId,b.left,b.top,b.right,b.bottom};
    publisher.Publish(screen,table);
    shared->clickWindow=0; shared->clickProgram=0; shared->clickAppId=appId;
    shared->clickDestination={b,0}; shared->clickTime=GetTickCount(); InterlockedExchange(&shared->click,1);
    Check(!dock_animation::Find(sibling,GetCurrentProcessId(),destination,true,true),"cold sibling AUMID cannot steal PWA click");
    Check(!dock_animation::Find(unknown,GetCurrentProcessId(),destination,true,true),"no-ID window cannot steal PWA click");
    Check(dock_animation::Find(relaunched,GetCurrentProcessId(),destination,true,true) && EqualRect(&destination.rect,&b),
          "recreated PWA starts from its own explicit AUMID tile before showing");
    Check(!dock_animation::FallbackProgram(program,false,0,false) &&
          !dock_animation::FallbackProgram(program,false,0,true) &&
          !dock_animation::FallbackProgram(program,true,appId,false),
          "first-show without a verified click and independent app identity never borrow a generic browser anchor");
    Check(dock_animation::FallbackProgram(program,true,0,false)==program,
          "ordinary non-first-show windows retain executable fallback");
    shared->clickTime=GetTickCount()-3001;
    InterlockedExchange(&shared->click,1);
    Check(!dock_animation::Find(unknown,GetCurrentProcessId(),destination,true,false,false,false),
          "expired unverified cold PWA launch cannot substitute the generic browser icon");
    InterlockedExchange(&shared->click,0);
    Check(!dock_animation::Find(unknown,GetCurrentProcessId(),destination,true,false,false,false),
          "cold launch with no local pending click cannot substitute the generic browser icon");
    Check(dock_animation::TargetPriority(table.slots[2],reinterpret_cast<UINT_PTR>(relaunched),program,appId) <
          dock_animation::TargetPriority(table.slots[0],reinterpret_cast<UINT_PTR>(relaunched),program,appId),
          "PWA AUMID anchor wins over browser process anchor");
    DestroyWindow(relaunched); DestroyWindow(unknown); DestroyWindow(sibling);
    UnmapViewOfFile(shared); CloseHandle(mapping);
    publisher.Reset(); DestroyWindow(tile);
    DestroyWindow(first); DestroyWindow(second); CoUninitialize();
    std::puts("PASS single/multiple previews, unified cards on a scaled left Dock, preview selection, gap transition, running reorder/refresh/cancel/identity, drag-out/back, section isolation, bottom menu actions");
}
}
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1) { Scenario(wcscmp(argv[1], L"--visual") == 0); return 0; }
    const auto name = L"LumeDockInteraction-" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    Check(desktop != nullptr, "create isolated desktop");
    wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
    auto command = std::wstring(L"\"") + executable + L"\" --scenario";
    auto location = std::wstring(L"WinSta0\\") + name;
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.lpDesktop = location.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE); startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Check(job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)), "bound fixture job");
    Check(CreateProcessW(executable, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
        nullptr, nullptr, &startup, &child), "start isolated scenario");
    Check(AssignProcessToJobObject(job, child.hProcess), "assign fixture job"); ResumeThread(child.hThread);
    Check(WaitForSingleObject(child.hProcess, 50000) == WAIT_OBJECT_0, "scenario completes");
    DWORD code = 1; GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread); CloseHandle(child.hProcess); CloseHandle(job); CloseDesktop(desktop);
    return static_cast<int>(code);
}
