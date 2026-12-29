#pragma once
#include <cstdint>
#include <cstddef>

namespace lume::platform::windows::organizer_icon_ipc {
constexpr std::uint32_t ContextMenuFinishedMessage=0x8000u+0x6c3u;
// wParam is the requested organizer action; lParam is the opaque menu request
// token chosen by the owner, never a pointer or a hash of the file name.
constexpr std::uint32_t RenameItem=1;
constexpr long DockPreparing=0,DockShowing=1,DockCanceled=2;
constexpr std::uint32_t Magic=0x4c554943;
constexpr std::uint32_t Version=6;
constexpr std::size_t MaxShellContextPaths=256;
constexpr std::size_t MaxPath=32768,MaxSide=256,MaxPixels=MaxSide*MaxSide;
enum class Operation:std::uint32_t { Extract,ShellContextMenu,DockContextMenu,ExtractMediaThumbnail,ExtractLightForeground };
enum class Result:std::uint32_t { Pending,Missing,Ready };
struct Message {
    std::uint32_t magic=Magic,version=Version;
    Operation operation=Operation::Extract;
    std::uint32_t pathLength=0,width=0,height=0,requestedSide=64;
    Result result=Result::Pending;
    std::uint64_t menuOwner=0;
    std::uint64_t organizerToken=0;
    std::int32_t menuX=0,menuY=0;
    std::uint32_t menuPathCount=0,menuPathLength=0;
    std::uint32_t dockActions=0,dockMaterial=0,dockEnglish=0,dockSelected=0;
    long dockPhase=0; // Atomically claimed when ready to display, or canceled by the client.
    wchar_t path[MaxPath]{};
    wchar_t menuPaths[MaxPath]{};
    std::uint32_t pixels[MaxPixels]{};
};
}
