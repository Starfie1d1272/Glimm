#pragma once
#include "platform/windows/material/material_api.h"
#include "platform/windows/material/glass_scope.h"
#include "platform/windows/material/automatic_ink.h"
#include "platform/windows/lume_window_ids.h"

namespace lume::platform::windows {
inline bool MaterialInkMessageMatches(HWND owner,uint32_t scope,WPARAM value,LPARAM identity) {
    return owner && identity && static_cast<uint32_t>(value>>1)==scope && lume::material::UsesAutomaticInk(scope) &&
        GetPropW(owner,lume::window_ids::GlassOwnerProp)==reinterpret_cast<HANDLE>(identity);
}
enum class WidgetMaterialState { Detached, Starting, Ready, TransparentFallback };
// Reusable per-window lease; GPU devices and WGC sessions are shared inside the DLL.
class WidgetMaterialRuntime final {
public:
    WidgetMaterialRuntime()=default;
    ~WidgetMaterialRuntime(){Detach();}
    WidgetMaterialRuntime(const WidgetMaterialRuntime&)=delete;
    WidgetMaterialRuntime& operator=(const WidgetMaterialRuntime&)=delete;
    bool Attach(const LumeMaterialParameters&);
    bool Update(const LumeMaterialParameters&);
    void Detach();
    WidgetMaterialState State() const;
    LumeMaterialStatus Status() const;
    // The liquid glass settings of one scope (LumeMaterialParameters::studioScope),
    // for the surfaces attached now and later. Null restores the defaults. Any thread.
    static void SetStudioSettings(uint32_t scope,const LumeStudioSettings*);
private:
    HMODULE module_=nullptr;
    LumeMaterialHandle handle_=0;
    LumeMaterialUpdateFn update_=nullptr;
    LumeMaterialDetachFn detach_=nullptr;
    LumeMaterialInspectFn inspect_=nullptr;
    LumeMaterialParameters parameters_{};
    DWORD loadError_=0;
    bool attempted_=false;
    mutable bool diagnosticSeen_=false;
    mutable LumeMaterialStatus diagnosticPrevious_{};
    void RecordStatus(const LumeMaterialStatus&) const;
};
}
