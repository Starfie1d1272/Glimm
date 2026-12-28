#include "apps/shell/performance_session.h"
#include "apps/shell/widget_instances.h"
#include <map>
#include <iostream>
#include <cstdlib>
#include <functional>
#include "core/widget/widget_preferences_store.h"
#include "platform/windows/local_settings_file_store.h"
#include <filesystem>
#include <iterator>
#include <objbase.h>
namespace {
void Expect(bool ok,const char* message){if(!ok){std::cerr<<message<<'\n';std::exit(1);}}
class Files:public lume::settings::IFileStore{
public:
    bool Read(const std::string& p,std::string& out)const override{auto i=values.find(p);if(i==values.end())return false;out=i->second;return true;}
    bool Exists(const std::string& p)const override{return values.count(p)!=0;}
    bool Write(const std::string& p,const std::string& text)override{
        if(fail||(rejectWrite&&rejectWrite(p)))return false;
        values[p]=text;return true;
    }
    bool CreateNew(const std::string& p,const std::string& text)override{return !Exists(p)&&Write(p,text);}
    bool Rename(const std::string& a,const std::string& b)override{
        if(fail||!values.count(a)||(rejectRename&&rejectRename(a,b)))return false;
        values[b]=values[a];values.erase(a);return true;
    }
    bool RenameNew(const std::string& a,const std::string& b)override{
        if(fail||!values.count(a)||(rejectRename&&rejectRename(a,b))||values.count(b))return false;
        values.emplace(b,values.at(a));values.erase(a);return true;
    }
    bool Remove(const std::string& p)override{
        if(rejectRemove&&rejectRemove(p))return false;
        values.erase(p);return true;
    }
    std::map<std::string,std::string> values;bool fail=false;
    std::function<bool(const std::string&)> rejectWrite,rejectRemove;
    std::function<bool(const std::string&,const std::string&)> rejectRename;
};
void Pump(unsigned ms){
    const auto end=GetTickCount64()+ms;
    while(GetTickCount64()<end){MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
        MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);}
}
bool Saved(const std::optional<std::wstring>& reply){
    return reply&&reply->find(L"\"saved\":true")!=std::wstring::npos;
}
bool Failure(const std::optional<std::wstring>& reply,const wchar_t* err=L"save"){
    return reply&&!Saved(reply)&&reply->find(std::wstring(L"\"error\":\"")+err+L"\"")!=std::wstring::npos;
}
bool SameGeometry(HWND hwnd,const RECT& before){
    RECT after{};return hwnd&&GetWindowRect(hwnd,&after)&&EqualRect(&before,&after);
}
void PreferenceTransactionScenario(HINSTANCE instance){
    using lume::ui::PageCommand;
    Files files;
    const std::string path="performance-transaction.json",lookPath=path+".look",
        marker=path+lume::widget::PreferencesTransactionSuffix;
    files.values[path]=R"({"version":1,"enabled":true,"locked":false,"material":"frosted-glass","placed":true,"x":70,"y":80,"width":400,"height":190})";
    files.values[path+".bak"]=R"({"version":1,"enabled":false,"locked":false,"material":"liquid-glass","placed":true,"x":50,"y":60,"width":350,"height":180})";
    files.values[lookPath]=R"({"version":1,"style":1,"color":1193046,"customColor":true,"alpha":200})";
    auto original=files.values;
    std::map<std::string,std::string> beforeInterrupted;
    {
        lume::shell::PerformanceSession session(instance,path,{},[]{},&files);
        Expect(session.Restore()&&session.Running(),"transaction fixture starts native window and sampler");
        RECT before{};Expect(GetWindowRect(session.Handle(),&before),"original window rectangle");
        const auto unchanged=[&]{
            return session.Running()&&session.Snapshot().width==400&&session.Snapshot().height==190&&
                session.Snapshot().frosted&&SameGeometry(session.Handle(),before)&&
                session.State().find(L"\"style\":\"1\"")!=std::wstring::npos&&files.values==original;
        };
        files.rejectWrite=[&](const std::string& p){return p==marker+".2.new";};
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&unchanged(),
               "new-sidecar staging failure leaves every disk record and native window unchanged");
        files.rejectWrite={};
        // Another writer winning an exclusive stage name after marker creation
        // cannot be treated as ours when the transaction abandons preparation.
        files.rejectWrite=[&](const std::string& p){
            if(p!=marker+".1.new")return false;
            files.values[p]="foreign after preflight";return true;
        };
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&
               files.values[marker+".1.new"]=="foreign after preflight"&&!files.Exists(marker),
               "concurrent stage-name collision is not erased during abandon");
        files.values.erase(marker+".1.new");files.rejectWrite={};
        Expect(unchanged(),"all actually owned preparation files were retired");
        files.rejectRename=[&](const std::string& a,const std::string& b){return a==marker+".1.new"&&b==path;};
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&unchanged(),
               "failed primary publication restores the already published backup and original strip");
        files.rejectRename=[&](const std::string& a,const std::string& b){return a==marker+".2.new"&&b==lookPath;};
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&unchanged(),
               "failed sidecar publication restores exact primary, backup, look and native bounds");
        files.rejectRename={};
        files.rejectRemove=[&](const std::string& p){return p==marker+".0.old";};
        Expect(Saved(session.HandlePage(PageCommand::PerformanceStyle3))&&session.Running()&&
               session.Snapshot().width==190&&session.Snapshot().height==190&&
               session.State().find(L"\"style\":\"3\"")!=std::wstring::npos&&
               files.values.at(marker).rfind("GlimmPrefs2 C ",0)==0,
               "success persists the new pair, and retains ownership if cleanup is blocked");
        const auto committedWindow=files.values.at(path),committedLook=files.values.at(lookPath);
        files.rejectRemove={};
        Expect(lume::widget::RecoverPreferenceWrites(files,path,".look")&&!files.Exists(marker)&&
               files.values.at(path)==committedWindow&&files.values.at(lookPath)==committedLook,
               "retrying completed cleanup keeps the committed records rather than rolling back");
        Expect(Saved(session.HandlePage(static_cast<PageCommand>(static_cast<int>(PageCommand::PerformanceScaleFirst)+130-50))),
               "custom square size is saved");
        const auto beforeReset=files.values;RECT beforeResetBounds{};
        Expect(GetWindowRect(session.Handle(),&beforeResetBounds),"custom square rectangle");
        const auto customWidth=session.Snapshot().width;
        files.rejectRename=[&](const std::string& a,const std::string& b){return a==marker+".2.new"&&b==lookPath;};
        Expect(Failure(session.HandlePage(PageCommand::PerformanceReset))&&files.values==beforeReset&&
               session.Snapshot().width==customWidth&&session.Snapshot().frosted&&
               SameGeometry(session.Handle(),beforeResetBounds)&&session.State().find(L"\"color\":\"#123456\"")!=std::wstring::npos,
               "reset failure retains custom color, material, size and records");
        files.rejectRename={};
        Expect(Saved(session.HandlePage(PageCommand::PerformanceReset))&&!session.Snapshot().frosted&&
               session.Snapshot().width==190&&session.State().find(L"\"color\":\"#ffffff\"")!=std::wstring::npos,
               "reset succeeds as a unit and retains selected square style");

        beforeInterrupted=files.values;
        files.rejectRename=[&](const std::string& a,const std::string& b){
            return (a==marker+".2.new"&&b==lookPath)||(a==marker+".1.old"&&b==path);
        };
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle1),L"rollback")&&session.Running()&&
               session.State().find(L"\"style\":\"3\"")!=std::wstring::npos&&session.Snapshot().width==190&&
               files.Exists(marker),"a failed rollback retains a recoverable transaction, reports it, and restores runtime");
        session.Shutdown();
    }
    files.rejectRename={};
    {
        lume::shell::PerformanceSession reopened(instance,path,{},[]{},&files);
        Expect(files.values==beforeInterrupted&&reopened.Restore()&&reopened.Running()&&
               reopened.State().find(L"\"style\":\"3\"")!=std::wstring::npos&&reopened.Snapshot().width==190,
               "restart rolls back a pending transaction before loading either record");
    }

    // Explicit percentage commands use the style's original dimensions, not
    // the ratio of the last hand-resized or limit-clamped native rectangle.
    {
        Files sizes;
        sizes.values[path]=R"({"version":1,"enabled":true,"locked":false,"material":"frosted-glass","placed":true,"x":70,"y":80,"width":420,"height":280})";
        sizes.values[lookPath]=R"({"version":1,"style":1,"color":1193046,"customColor":true,"alpha":200})";
        lume::shell::PerformanceSession session(instance,path,{},[]{},&sizes);
        Expect(session.Restore()&&session.Running()&&session.Snapshot().width==420&&session.Snapshot().height==280,
               "opening an existing hand-resized rectangle preserves its size");
        const auto scale=[&](int percent,int width,int height){
            const auto cmd=static_cast<PageCommand>(static_cast<int>(PageCommand::PerformanceScaleFirst)+percent-50);
            const auto reply=session.HandlePage(cmd);
            lume::widget::Preferences persisted;
            RECT bounds{};
            return Saved(reply)&&session.Snapshot().width==width&&session.Snapshot().height==height&&
                GetWindowRect(session.Handle(),&bounds)&&
                MulDiv(bounds.right-bounds.left,96,GetDpiForWindow(session.Handle()))==width&&
                MulDiv(bounds.bottom-bounds.top,96,GetDpiForWindow(session.Handle()))==height&&
                lume::widget::Decode(sizes.values.at(path),persisted,{400,190,152,152,720,720})&&
                persisted.width==width&&persisted.height==height&&persisted.frosted&&
                sizes.values.at(lookPath)==R"({"version":1,"style":1,"color":1193046,"customColor":true,"alpha":200})";
        };
        Expect(scale(100,400,190)&&scale(50,320,152)&&scale(100,400,190)&&scale(300,720,342)&&scale(100,400,190),
               "rectangular percentage changes, limits and persisted bounds do not distort the original shape");
        Expect(Saved(session.HandlePage(PageCommand::PerformanceStyle3))&&session.Snapshot().width==190&&session.Snapshot().height==190,
               "square style retains its original fitted dimensions");
        const auto square=[&](int percent,int expected){
            const auto cmd=static_cast<PageCommand>(static_cast<int>(PageCommand::PerformanceScaleFirst)+percent-50);
            return Saved(session.HandlePage(cmd))&&session.Snapshot().width==expected&&session.Snapshot().height==expected;
        };
        Expect(square(50,152)&&square(130,247)&&square(100,190)&&square(300,570)&&square(100,190),
               "square minimum, arbitrary percentage and repeated return to original stay exact");
    }
    // A target can be claimed after planning, at the actual publication boundary.
    {
        Files raced;
        raced.values[path]="original";
        raced.rejectRename=[&](const std::string& a,const std::string& b){
            if(a==marker+".1.new"&&b==lookPath)raced.values[b]="foreign after preflight";
            return false;
        };
        Expect(lume::widget::CommitPreferenceWrites(raced,path,".look",{{"","replacement"},{".look","candidate"}})==
                   lume::widget::PreferenceCommit::Failed&&raced.values.size()==2&&
               raced.values.at(path)=="original"&&raced.values.at(lookPath)=="foreign after preflight",
               "no-replace publication refuses a new foreign target and rolls back only published targets");
        raced.values[path+".corrupt"]="prior evidence";
        raced.values[marker]="GlimmPrefs2 R 3\n1 .corrupt\n";
        Expect(!lume::widget::RecoverPreferenceWrites(raced,path,".look")&&raced.Exists(marker),
               "a corrupt quarantine can never be recorded as a prior destination");
    }
    // No previous sidecar or backup must remain absent after a failure either.
    Files fresh;
    fresh.values[path]="{broken";
    fresh.values[path+".bak"]=beforeInterrupted[path];
    fresh.values[path+".corrupt"]="prior quarantined evidence";
    const auto damaged=fresh.values;
    fresh.rejectRename=[&](const std::string& a,const std::string& b){return a==marker+".2.new"&&b==lookPath;};
    lume::shell::PerformanceSession recovered(instance,path,{},[]{},&fresh);
    Expect(recovered.Restore(),"valid backup restores while the corrupt main is retained");
    Expect(Failure(recovered.HandlePage(PageCommand::PerformanceStyle3))&&fresh.values==damaged,
           "transaction failure preserves corrupt original, prior quarantine, backup, and absent sidecar");
    {
        Files preparing;
        preparing.values[marker]="GlimmPrefs2 P 1\n0 -\n0 .look\n";
        preparing.values[marker+".0.new"]="first write not yet published";
        lume::shell::PerformanceSession missing(instance,path,{},[]{},&preparing);
        Expect(missing.Restore()&&!missing.Running()&&preparing.values.empty(),
               "interrupted first preparation with no primary record is retired without saving defaults");
    }
}
class InterruptedFiles final:public lume::settings::IFileStore {
public:
    explicit InterruptedFiles(std::string target):target_(std::move(target)){}
    bool Read(const std::string& p,std::string& out)const override{return files_.Read(p,out);}
    bool Exists(const std::string& p)const override{return files_.Exists(p);}
    lume::settings::FilePresence Inspect(const std::string& p)const override{return files_.Inspect(p);}
    bool CreateNew(const std::string& p,const std::string& text)override{return files_.CreateNew(p,text);}
    bool RemoveRegular(const std::string& p)override{return files_.RemoveRegular(p);}
    bool Write(const std::string& p,const std::string& text)override{return files_.Write(p,text);}
    bool Rename(const std::string& a,const std::string& b)override{
        if(b==target_&&a.find(".prefs-txn.")!=std::string::npos)ExitProcess(77);
        return files_.Rename(a,b);
    }
    bool RenameNew(const std::string& a,const std::string& b)override{
        if(b==target_&&a.find(".prefs-txn.")!=std::string::npos)ExitProcess(77);
        return files_.RenameNew(a,b);
    }
    bool Remove(const std::string& p)override{return files_.Remove(p);}
private:
    lume::platform::windows::LocalSettingsFileStore files_;
    std::string target_;
};
std::filesystem::path LockFixturePath(const std::string& ownerPid){
    wchar_t exe[32768]{};
    Expect(GetModuleFileNameW(nullptr,exe,32768)!=0,"fixture executable directory");
    return std::filesystem::path(exe).parent_path()/("performance-lock-"+ownerPid);
}
int InterruptedCommit(const std::string& ownerPid){
    // This subprocess can address only its parent's numerical test directory.
    if(ownerPid.empty()||ownerPid.size()>10||ownerPid.find_first_not_of("0123456789")!=std::string::npos)return 90;
    const auto directory=LockFixturePath(ownerPid);
    const auto path=(directory/"preferences.json").u8string();
    InterruptedFiles files(path+".look");
    if(!files.Exists(path)||!files.Exists(path+".bak")||!files.Exists(path+".look"))return 91;
    lume::widget::CommitPreferenceWrites(files,path,".look",{
        {".bak","interrupted backup"},{"","interrupted window"},{".look","interrupted look"}});
    return 92;
}
void LockedSidecarScenario(HINSTANCE instance){
    using lume::ui::PageCommand;
    namespace fs=std::filesystem;
    wchar_t exe[32768]{};
    Expect(GetModuleFileNameW(nullptr,exe,32768)!=0,"fixture executable directory");
    const auto ownerPid=std::to_string(GetCurrentProcessId());
    const auto dir=LockFixturePath(ownerPid);
    Expect(fs::create_directory(dir),"unique artifact directory for physical file lock");
    const auto path=(dir/"preferences.json").u8string();
    const std::map<std::string,std::string> original{
        {path,R"({"version":1,"enabled":true,"locked":false,"material":"none","placed":true,"x":70,"y":80,"width":400,"height":190})"},
        {path+".bak",R"({"version":1,"enabled":false,"locked":false,"material":"liquid-glass","placed":true,"x":60,"y":70,"width":400,"height":190})"},
        {path+".look",R"({"version":1,"style":1,"color":16777215,"customColor":false,"alpha":255})"}
    };
    lume::platform::windows::LocalSettingsFileStore files;
    for(const auto& [name,text]:original)Expect(files.Write(name,text),"write fixture preference file");
    {
        lume::shell::PerformanceSession session(instance,path,{},[]{},&files);
        Expect(session.Restore()&&session.Running(),"physical file lock fixture initializes native window");
        RECT before{};Expect(GetWindowRect(session.Handle(),&before),"physical fixture original geometry");
        const auto look=fs::u8path(path+".look");
        // Reads of the original appearance are still allowed, but Windows
        // rejects replacing that file because its handle denies delete share.
        const HANDLE held=CreateFileW(look.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        Expect(held!=INVALID_HANDLE_VALUE,"hold real sidecar against rename");
        const auto reply=session.HandlePage(PageCommand::PerformanceStyle3);
        CloseHandle(held);
        Expect(Failure(reply)&&session.Snapshot().width==400&&session.Running()&&SameGeometry(session.Handle(),before)&&
               session.State().find(L"\"style\":\"1\"")!=std::wstring::npos,
               "real Windows sidecar sharing violation restores old geometry and appearance");
        for(const auto& [name,text]:original){
            std::string actual;Expect(files.Read(name,actual)&&actual==text,"physical file rollback preserves original bytes");
        }
        Expect(std::distance(fs::directory_iterator(dir),fs::directory_iterator{})==3,"transaction artifacts have been cleared");

        // A name alone does not confer ownership; neither a regular file nor
        // a directory or link at an unowned staging name may be removed.
        const auto collision=path+lume::widget::PreferencesTransactionSuffix+".0.new";
        Expect(files.Write(collision,"foreign stage-name file"),"create an unknown exact-name collision");
        std::string collisionText;
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&SameGeometry(session.Handle(),before)&&
               files.Read(collision,collisionText)&&collisionText=="foreign stage-name file",
               "foreign stage survives failed preference command");
        Expect(files.RemoveRegular(collision),"retire test-owned foreign stage for next case");
        const auto collisionDirectory=fs::u8path(collision);
        Expect(fs::create_directory(collisionDirectory),"create an empty directory with the exact stage name");
        Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&fs::is_directory(collisionDirectory),
               "unowned empty stage-name directory survives");
        Expect(fs::remove(collisionDirectory),"retire only test-owned empty directory");
        const auto linkedTarget=dir/"unrelated.txt";
        Expect(files.Write(linkedTarget.u8string(),"unrelated target"),"create a link target");
        if(CreateSymbolicLinkW(collisionDirectory.c_str(),linkedTarget.c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)){
            Expect(Failure(session.HandlePage(PageCommand::PerformanceStyle3))&&fs::is_symlink(collisionDirectory)&&
                   files.Read(linkedTarget.u8string(),collisionText)&&collisionText=="unrelated target",
                   "unowned stage-name reparse point and its target survive");
            Expect(fs::remove(collisionDirectory),"retire only test-owned link");
        }else std::cout<<"unprivileged symlink unavailable; reparse check is not exercised\n";
        Expect(files.RemoveRegular(linkedTarget.u8string()),"retire link target fixture");
        session.Shutdown();
    }
    // This time terminate a real child process after two physical replacements
    // and before publishing the sidecar. There is no destructor or local
    // catch; the next process must restore from the durable marker.
    auto command=L"\""+std::wstring(exe)+L"\" --interrupt-commit "+
        std::wstring(ownerPid.begin(),ownerPid.end());
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION child{};
    Expect(CreateProcessW(exe,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=FALSE,
           "start owned interrupted-write fixture");
    CloseHandle(child.hThread);
    DWORD exitCode=0;
    const auto wait=WaitForSingleObject(child.hProcess,5000);
    if(wait!=WAIT_OBJECT_0){TerminateProcess(child.hProcess,1);WaitForSingleObject(child.hProcess,1000);}
    GetExitCodeProcess(child.hProcess,&exitCode);CloseHandle(child.hProcess);
    std::string partial;
    Expect(wait==WAIT_OBJECT_0&&exitCode==77&&files.Exists(path+lume::widget::PreferencesTransactionSuffix)&&
           files.Read(path,partial)&&partial=="interrupted window","physical process exited with partially published records");
    Expect(lume::widget::RecoverPreferenceWrites(files,path,".look"),"recover physical interrupted transaction");
    for(const auto& [name,text]:original){
        std::string actual;Expect(files.Read(name,actual)&&actual==text,"restart restores physical original bytes");
    }
    Expect(std::distance(fs::directory_iterator(dir),fs::directory_iterator{})==3,"physical interrupted transaction stages retired");
    {
        const auto primary=(dir/"group.json").u8string();
        const auto slot=lume::shell::widget_instance_files::Path(primary,1);
        const auto marker=slot+lume::widget::PreferencesTransactionSuffix;
        Expect(files.Write(marker,"GlimmPrefs2 P 1\n0 -\n0 .look\n")&&files.Write(marker+".0.new","unpublished first write"),
               "first added instance has only an interrupted preparation");
        Expect(!lume::shell::widget_instance_files::ClearForReuse(slot,".look")&&files.Exists(marker),
               "slot reuse preserves pending preference recovery");
        using Session=lume::shell::PerformanceSession;
        lume::shell::WidgetInstances<Session> group(primary,PageCommand::PerformanceInstanceFirst,PageCommand::PerformanceEnable,{},
            [&](std::string file,Session::Notify notify){return std::make_unique<Session>(instance,std::move(file),std::move(notify),[]{},&files);},
            [](const Session& value){return value.Snapshot().enabled;},".look");
        Expect(group.Restore()&&!group.HasWindow()&&!files.Exists(slot)&&!files.Exists(marker)&&!files.Exists(marker+".0.new"),
               "a marker-only additional instance recovers on group startup without creating defaults");
    }
    {
        const auto primary=(dir/"blocked-group.json").u8string();
        const auto slot=lume::shell::widget_instance_files::Path(primary,1);
        const auto marker=slot+lume::widget::PreferencesTransactionSuffix;
        const auto conflictingStage=fs::u8path(marker+".0.new");
        Expect(files.Write(marker,"GlimmPrefs2 P 1\n0 -\n0 .look\n")&&fs::create_directory(conflictingStage),
               "blocked added instance owns a marker but its stage name cannot be trusted");
        using Session=lume::shell::PerformanceSession;
        lume::shell::WidgetInstances<Session> group(primary,PageCommand::PerformanceInstanceFirst,PageCommand::PerformanceEnable,{},
            [&](std::string file,Session::Notify notify){return std::make_unique<Session>(instance,std::move(file),std::move(notify),[]{},&files);},
            [](const Session& value){return value.Snapshot().enabled;},".look");
        Expect(group.Restore()&&!group.HasWindow()&&files.Exists(marker)&&
               group.Selected().State().find(L"\"error\":\"rollback\"")!=std::wstring::npos,
               "unrecoverable added widget remains a selectable error instead of being discarded");
        Expect(group.HandlePage(PageCommand::PerformanceInstanceFirst).has_value(),"select the recovery-blocked instance explicitly");
        Expect(fs::remove(conflictingStage),"resolve only the test's stage-name conflict");
        Expect(Saved(group.HandlePage(PageCommand::PerformanceEnable))&&group.Selected().Running()&&!files.Exists(marker),
               "the retained instance can retry recovery and enable directly");
        group.Shutdown();
        Expect(files.RemoveRegular(primary)&&files.RemoveRegular(slot),"retire only the new group fixture records");
    }
    for(const auto& [name,text]:original){(void)text;Expect(files.Remove(name),"remove only owned fixture record");}
    Expect(fs::remove(dir),"physical fixture directory is empty");
}
}
int main(int argc,char** argv){
    if(argc==3&&std::string(argv[1])=="--interrupt-commit")return InterruptedCommit(argv[2]);
    using lume::ui::PageCommand;
    Expect(lume::ui::ParsePageCommand(L"v1|performance|material|frosted-glass")==PageCommand::PerformanceFrostedGlass,"bridge accepts exact new material command");
    Expect(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"COM");
    Files files;const auto instance=GetModuleHandleW(nullptr);
    if(argc==2&&std::string(argv[1])=="--transaction-only"){
        PreferenceTransactionScenario(instance);
        LockedSidecarScenario(instance);
        CoUninitialize();std::cout<<"performance preference transaction passed\n";return 0;
    }
    {
        constexpr const char* path = "performance-1.1.5.json";
        const std::string previous = R"({"version":1,"enabled":true,"locked":false,"material":"frosted-glass","placed":true,"x":92,"y":116,"width":320,"height":152})";
        files.values[path] = previous;
        lume::shell::PerformanceSession restored(instance,path,{},[]{},&files);
        const auto geometryKept = [](const lume::widget::Preferences& prefs) {
            return prefs.placed && prefs.x == 92 && prefs.y == 116 && prefs.width == 320 && prefs.height == 152;
        };
        Expect(restored.Restore() && restored.Running() && restored.Snapshot().frosted &&
            geometryKept(restored.Snapshot()) && files.values[path] == previous,
            "restore preserves a 1.1.5 performance strip's saved size, position and material");
        SendMessageW(restored.Handle(),WM_CLOSE,0,0);
        lume::widget::Preferences saved;
        Expect(!restored.Running() && lume::widget::Decode(files.values[path],saved,{}) &&
            !saved.enabled && saved.frosted && geometryKept(saved),
            "a native preference change preserves the 1.1.5 strip geometry");
    }
    {
        lume::shell::PerformanceSession session(instance,"performance.json",{},[]{},&files);
        Expect(session.Restore()&&!session.Running()&&!session.Sample(),"disabled restore is resource free");
        Expect(session.State().find(L"\"result\":\"snapshot\"")!=std::wstring::npos,"state notifications are not command acknowledgements");
        Expect(session.Snapshot().width==400&&session.Snapshot().height==190,"source default size");
        Expect(!session.HandlePage(PageCommand::CalendarEnable),"module does not consume unrelated commands");
        auto reply=session.HandlePage(PageCommand::PerformanceEnable);
        Expect(reply&&session.Running()&&session.Handle(),"enable opens real sampler window");
        Expect(reply->find(L"\"saved\":true")!=std::wstring::npos&&reply->find(L"\"result\":\"applied\"")!=std::wstring::npos,"success acknowledges completed persistence");
        Pump(1500);
        Expect(session.Sample()&&session.Sample()->memory&&session.Sample()->cpu,"native production data delivered");
        Expect(files.values.count("performance.json")==1,"enabled persisted");
        auto before=files.values["performance.json"];files.fail=true;
        reply=session.HandlePage(PageCommand::PerformanceFrostedGlass);
        Expect(reply&&!session.Snapshot().frosted&&session.Running(),"save failure rolls back appearance and keeps sampler");
        Expect(reply->find(L"\"saved\":false")!=std::wstring::npos&&reply->find(L"\"error\":\"save\"")!=std::wstring::npos,"failed command is not reported saved");
        Expect(files.values["performance.json"]==before,"save failure preserves previous file");
        files.fail=false;
        session.HandlePage(PageCommand::PerformanceFrostedGlass);
        Expect(session.Snapshot().frosted,"material applies after save recovers");
        session.HandlePage(PageCommand::PerformanceReset);
        Expect(session.Running()&&!session.Snapshot().frosted,"reset retains explicit enabled state and restores liquid glass");
        SendMessageW(session.Handle(),WM_CLOSE,0,0);
        Expect(!session.Running()&&!session.Handle()&&!session.Sample(),"native close stops sampling and window");
        Expect(!session.Snapshot().enabled,"native close persists disabled state");
        session.HandlePage(PageCommand::PerformanceEnable);
        session.Shutdown();Expect(!session.Sample()&&!session.Handle(),"shutdown releases resources");
        Expect(!session.HandlePage(PageCommand::PerformanceEnable),"stopped session cannot resurrect");
    }
    {
        lume::shell::PerformanceSession restored(instance,"performance.json",{},[]{},&files);
        Expect(restored.Restore()&&restored.Running(),"saved enabled restores");
        restored.Shutdown();
    }
    PreferenceTransactionScenario(instance);
    LockedSidecarScenario(instance);
    const auto valid=files.values["performance.json"];
    files.values["performance.json.bak"]=valid;files.values["performance.json"]="{broken";
    {
        lume::shell::PerformanceSession recovered(instance,"performance.json",{},[]{},&files);
        Expect(recovered.Restore()&&recovered.Running(),"valid backup recovers");
        Expect(files.values["performance.json"]=="{broken","read-only restore preserves corrupt evidence");
        recovered.HandlePage(PageCommand::PerformanceDisable);
        Expect(files.values["performance.json.corrupt"]=="{broken","explicit save preserves corrupt original");
    }
    CoUninitialize();std::cout<<"performance session production lifecycle and rollback passed\n";
}
