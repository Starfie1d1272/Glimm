#pragma once
#include <windows.h>
#include <functional>
#include <map>

// The Island and optional status bar share a UI thread. Publish real frame
// rectangles before presentation; no global window hook or polling is needed.
namespace lume::platform::windows::island_layout {
inline thread_local std::map<HWND,RECT> rectangles;
inline thread_local std::function<void()> changed;
inline void Publish(HWND island,const RECT& bounds) {
    if (!island || IsRectEmpty(&bounds)) return;
    const auto found=rectangles.find(island);
    if (found!=rectangles.end() && EqualRect(&found->second,&bounds)) return;
    rectangles[island]=bounds;
    if (changed) changed();
}
inline void Release(HWND island) {
    if (rectangles.erase(island) && changed) changed();
}
}
