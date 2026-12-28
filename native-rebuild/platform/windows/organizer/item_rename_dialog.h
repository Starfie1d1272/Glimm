#pragma once
#include "platform/windows/organizer/item_rename.h"
#include <algorithm>
#include <functional>
#include <utility>

namespace lume::platform::windows {
struct ItemRenameResult {
    bool done=false;
    // Nonempty means the user must know the actual result even if the editor
    // should close (e.g. filesystem rollback failed).
    std::wstring message;
};

// The organizer uses real file names and a real owned dialog, rather than
// treating the displayed label as a replacement for a pathname.
class ItemRenameDialog final {
public:
    static void Show(HWND owner,const std::wstring& path,const ItemRenameIdentity& identity,
                     std::function<ItemRenameResult(const std::wstring&)> commit){
        if(!IsWindow(owner))return;
        ItemRenameDialog dialog;dialog.commit=std::move(commit);
        const std::filesystem::path source(path);
        const bool shortcut=!identity.Directory()&&RenameShortcutPath(source);
        const auto name=(shortcut?source.stem():source.filename()).wstring();
        const auto instance=GetModuleHandleW(nullptr);
        WNDCLASSEXW cls{};cls.cbSize=sizeof(cls);cls.hInstance=instance;cls.lpfnWndProc=Procedure;
        cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);
        cls.lpszClassName=L"GlimmOrganizerRenameDialog";
        if(!RegisterClassExW(&cls)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
        auto dpi=GetDpiForWindow(owner);if(!dpi)dpi=96;
        const auto px=[dpi](int value){return MulDiv(value,dpi,96);};
        RECT bounds{0,0,px(410),px(150)};
        constexpr DWORD style=WS_POPUP|WS_CAPTION|WS_SYSMENU;
        AdjustWindowRectExForDpi(&bounds,style,FALSE,WS_EX_DLGMODALFRAME,dpi);
        RECT anchor{};GetWindowRect(owner,&anchor);
        MONITORINFO info{sizeof(info)};
        if(!GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&info))return;
        const int width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
        const int x=std::clamp((anchor.left+anchor.right-width)/2,
            info.rcWork.left,std::max(info.rcWork.left,info.rcWork.right-width));
        const int y=std::clamp(anchor.top-height-px(12),
            info.rcWork.top,std::max(info.rcWork.top,info.rcWork.bottom-height));
        const auto window=CreateWindowExW(WS_EX_DLGMODALFRAME,cls.lpszClassName,L"重命名",
            style,x,y,width,height,owner,nullptr,instance,&dialog);
        if(!window)return;
        LOGFONTW font{};font.lfHeight=-px(14);wcscpy_s(font.lfFaceName,L"Segoe UI");
        const auto textFont=CreateFontIndirectW(&font);
        const auto control=[&](const wchar_t* kind,const wchar_t* text,DWORD flags,int id,int left,int top,int w,int h){
            const auto child=CreateWindowExW(wcscmp(kind,L"EDIT")==0?WS_EX_CLIENTEDGE:0,
                kind,text,WS_CHILD|WS_VISIBLE|flags,px(left),px(top),px(w),px(h),
                window,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance,nullptr);
            if(child&&textFont)SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(textFont),TRUE);
            return child;
        };
        control(L"STATIC",L"名称（同步修改原文件）",0,102,16,12,370,22);
        dialog.edit=control(L"EDIT",name.c_str(),WS_TABSTOP|ES_AUTOHSCROLL,100,16,36,378,28);
        dialog.status=control(L"STATIC",L"",0,101,16,68,378,34);
        const auto ok=control(L"BUTTON",L"确定",WS_TABSTOP|BS_DEFPUSHBUTTON,IDOK,222,108,80,28);
        const auto cancel=control(L"BUTTON",L"取消",WS_TABSTOP,IDCANCEL,314,108,80,28);
        if(!dialog.edit||!dialog.status||!ok||!cancel){
            DestroyWindow(window);if(textFont)DeleteObject(textFont);return;
        }
        if(!SetPropW(dialog.edit,L"GlimmRenameDialogState",&dialog)){
            DestroyWindow(window);if(textFont)DeleteObject(textFont);return;
        }
        dialog.editProcedure=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(dialog.edit,GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(EditProcedure)));
        if(!dialog.editProcedure){
            RemovePropW(dialog.edit,L"GlimmRenameDialogState");
            DestroyWindow(window);if(textFont)DeleteObject(textFont);return;
        }
        SendMessageW(dialog.edit,EM_SETLIMITTEXT,255,0);
        const bool disableOwner=IsWindowEnabled(owner)!=FALSE;
        if(disableOwner)EnableWindow(owner,FALSE);
        ShowWindow(window,SW_SHOW);SetForegroundWindow(window);SetFocus(dialog.edit);
        const auto dot=name.find_last_of(L'.');
        SendMessageW(dialog.edit,EM_SETSEL,0,!shortcut&&!identity.Directory()&&dot!=name.npos&&dot>0?dot:name.size());
        MSG message{};bool quit=false;
        while(IsWindow(window)&&IsWindow(owner)){
            const int received=GetMessageW(&message,nullptr,0,0);
            if(received<=0){quit=received==0;break;}
            if(message.hwnd==dialog.edit&&dialog.composing){
                TranslateMessage(&message);DispatchMessageW(&message);continue;
            }
            if((message.hwnd==window||IsChild(window,message.hwnd))&&message.message==WM_KEYDOWN&&
                (message.wParam==VK_RETURN||message.wParam==VK_ESCAPE)){
                const auto command=message.wParam==VK_ESCAPE||GetDlgCtrlID(GetFocus())==IDCANCEL?IDCANCEL:IDOK;
                SendMessageW(window,WM_COMMAND,command,0);
            }else if(!IsDialogMessageW(window,&message)){TranslateMessage(&message);DispatchMessageW(&message);}
        }
        if(IsWindow(window))DestroyWindow(window);
        if(disableOwner&&IsWindow(owner))EnableWindow(owner,TRUE);
        if(IsWindow(owner)&&IsWindowVisible(owner))SetForegroundWindow(owner);
        if(textFont)DeleteObject(textFont);
        if(quit)PostQuitMessage(static_cast<int>(message.wParam));
    }
private:
    HWND edit=nullptr,status=nullptr;WNDPROC editProcedure=nullptr;
    bool submitting=false,composing=false;
    std::function<ItemRenameResult(const std::wstring&)> commit;
    static LRESULT CALLBACK EditProcedure(HWND window,UINT message,WPARAM w,LPARAM l){
        auto* self=static_cast<ItemRenameDialog*>(GetPropW(window,L"GlimmRenameDialogState"));
        if(!self||!self->editProcedure)return DefWindowProcW(window,message,w,l);
        if(message==WM_IME_STARTCOMPOSITION)self->composing=true;
        if(message==WM_IME_ENDCOMPOSITION)self->composing=false;
        const auto original=self->editProcedure;
        if(message==WM_NCDESTROY)RemovePropW(window,L"GlimmRenameDialogState");
        return CallWindowProcW(original,window,message,w,l);
    }
    static LRESULT CALLBACK Procedure(HWND window,UINT message,WPARAM w,LPARAM l){
        auto* self=reinterpret_cast<ItemRenameDialog*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){
            self=static_cast<ItemRenameDialog*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self&&message==WM_COMMAND&&LOWORD(w)==IDOK&&!self->submitting){
            wchar_t name[256]{};GetWindowTextW(self->edit,name,_countof(name));
            self->submitting=true;
            auto result=self->commit?self->commit(name):ItemRenameResult{};
            self->submitting=false;
            if(!IsWindow(window)){
                if(!result.message.empty())MessageBoxW(nullptr,result.message.c_str(),L"重命名",MB_OK|MB_ICONWARNING);
                return 0;
            }
            if(result.done){
                if(!result.message.empty())MessageBoxW(window,result.message.c_str(),L"重命名",MB_OK|MB_ICONWARNING);
                DestroyWindow(window);
            }else{
                SetWindowTextW(self->status,result.message.empty()?L"请检查名称、文件占用或同名文件后重试。":result.message.c_str());
                SetFocus(self->edit);
            }
            return 0;
        }
        // A synchronous command from another window/thread can destroy this
        // editor while GetMessage is dispatching sent messages. Wake its modal
        // loop even when no ordinary queued input follows the destruction.
        if(message==WM_DESTROY)PostThreadMessageW(GetCurrentThreadId(),WM_NULL,0,0);
        if(self&&!self->submitting&&((message==WM_COMMAND&&LOWORD(w)==IDCANCEL)||message==WM_CLOSE)){
            DestroyWindow(window);return 0;
        }
        return DefWindowProcW(window,message,w,l);
    }
};
}
