#include "core/widget/widget_preferences_store.h"
#include <algorithm>
#include <sstream>
#include <string_view>

namespace lume::widget {
LoadedPreferences PreferencesStore::Load(const std::string& path)const{
    LoadedPreferences result{Defaults(limits_),LoadState::Fresh};
    if(path.empty()){result.state=LoadState::Failed;return result;}
    std::string text;
    if(files_.Exists(path)){
        if(files_.Read(path,text)&&Decode(text,result.value,limits_)){result.state=LoadState::Loaded;return result;}
        result.state=LoadState::Failed;
    }
    if(files_.Exists(path+".bak")){
        if(files_.Read(path+".bak",text)&&Decode(text,result.value,limits_))result.state=LoadState::Recovered;
        else result.state=LoadState::Failed;
    }
    return result;
}
bool PreferencesStore::PlanSave(const std::string& path,const Preferences& value,std::vector<PreferenceWrite>& writes)const{
    std::string text;
    writes.clear();
    if(path.empty()||!Encode(value,text,limits_))return false;
    if(files_.Exists(path)){
        std::string original;
        if(!files_.Read(path,original))return false;
        Preferences old;
        if(Decode(original,old,limits_))writes.push_back({".bak",std::move(original)});
        else {
            for(unsigned i=0;i<1024;++i){
                const auto suffix=".corrupt"+(i?"."+std::to_string(i):"");
                if(!files_.Exists(path+suffix)){
                    writes.push_back({suffix,std::move(original)});break;
                }
            }
            if(writes.empty())return false;
        }
    }
    writes.push_back({"",std::move(text)});
    return true;
}
bool PreferencesStore::Save(const std::string& path,const Preferences& value){
    std::vector<PreferenceWrite> writes;
    if(!PlanSave(path,value,writes))return false;
    const bool validOriginal=writes.size()==2&&writes.front().suffix==".bak";
    if(writes.size()==2&&!validOriginal&&!files_.Rename(path,path+writes.front().suffix))return false;
    const auto temporary=path+".tmp",backup=path+".bak.tmp";
    const auto fail=[&]{files_.Remove(temporary);files_.Remove(backup);return false;};
    if(!files_.Write(temporary,writes.back().contents))return fail();
    if(validOriginal&&(!files_.Write(backup,writes.front().contents)||!files_.Rename(backup,path+".bak")))return fail();
    if(!files_.Rename(temporary,path))return fail();
    return true;
}

namespace {
constexpr std::size_t MaxWrites=3; // window, recovery record, feature sidecar
struct Original {std::string suffix;bool present;};
std::string Stage(const std::string& marker,std::size_t index,const char* kind){
    return marker+"."+std::to_string(index)+kind;
}
bool AllowedSuffix(const std::string& value,const std::string& sidecar){
    if(value.empty()||value==".bak"||value==".corrupt"||(!sidecar.empty()&&value==sidecar))return true;
    constexpr std::string_view prefix=".corrupt.";
    const auto suffix=std::string_view(value);
    if(suffix.substr(0,prefix.size())!=prefix)return false;
    const auto number=suffix.substr(prefix.size());
    if(number.empty()||number.size()>4||number.front()=='0')return false;
    unsigned index=0;
    for(const char digit:number){
        if(digit<'0'||digit>'9')return false;
        index=index*10+static_cast<unsigned>(digit-'0');
    }
    return index<1024;
}
bool RemoveIfPresent(settings::IFileStore& files,const std::string& path){
    return !files.Exists(path)||files.Remove(path);
}
bool ClearStages(settings::IFileStore& files,const std::string& marker){
    bool ok=RemoveIfPresent(files,marker+".tmp");
    for(std::size_t index=0;index<MaxWrites;++index){
        ok=RemoveIfPresent(files,Stage(marker,index,".new"))&&ok;
        ok=RemoveIfPresent(files,Stage(marker,index,".old"))&&ok;
    }
    return ok;
}
bool PublishMarker(settings::IFileStore& files,const std::string& marker,char phase,const std::vector<Original>& originals){
    std::string text; text+=phase; text+='\n';
    for(const auto& original:originals){
        text+=original.present?"1 ":"0 ";
        text+=original.suffix.empty()?"-":original.suffix;
        text+='\n';
    }
    const auto pending=marker+".tmp";
    return files.Write(pending,text)&&files.Rename(pending,marker);
}
bool ReadMarker(settings::IFileStore& files,const std::string& marker,const std::string& sidecar,
                char& phase,std::vector<Original>& originals){
    std::string text;
    if(!files.ReadBounded(marker,256,text))return false;
    std::istringstream reader(text);
    std::string phaseText,flag,suffix;
    if(!(reader>>phaseText)||(phaseText!="P"&&phaseText!="R"))return false;
    phase=phaseText.front();
    while(reader>>flag){
        if(!(reader>>suffix)||(flag!="0"&&flag!="1")||originals.size()==MaxWrites)return false;
        if(suffix=="-")suffix.clear();
        if(!AllowedSuffix(suffix,sidecar)||std::any_of(originals.begin(),originals.end(),
            [&](const Original& old){return old.suffix==suffix;}))return false;
        originals.push_back({suffix,flag=="1"});
    }
    return reader.eof()&&!originals.empty();
}
// The R marker is published only after every new and old image exists.
// Rename consumes its source, so a missing .new identifies a published target.
// Restoring .old consumes it as well: on another recovery pass that target
// was already restored. Failed Renames leave both names unchanged (IFileStore).
bool RollBack(settings::IFileStore& files,const std::string& primary,const std::string& marker,
              const std::vector<Original>& originals){
    bool ok=true;
    for(std::size_t index=originals.size();index>0;){
        --index;
        if(files.Exists(Stage(marker,index,".new")))continue;
        const auto& original=originals[index];
        const auto destination=primary+original.suffix;
        if(original.present){
            const auto old=Stage(marker,index,".old");
            if(files.Exists(old))ok=files.Rename(old,destination)&&ok;
            else ok=files.Exists(destination)&&ok; // already restored
        }else ok=RemoveIfPresent(files,destination)&&ok;
    }
    return ok;
}
bool Finish(settings::IFileStore& files,const std::string& marker){
    // Removing the marker is the commit/rollback completion point. If cleanup
    // is interrupted afterwards the exact stage names are retired on next load.
    if(!RemoveIfPresent(files,marker))return false;
    ClearStages(files,marker);
    return true;
}
}
bool RecoverPreferenceWrites(settings::IFileStore& files,const std::string& primary,const std::string& sidecar){
    if(primary.empty())return true;
    const auto marker=primary+PreferencesTransactionSuffix;
    if(!files.Exists(marker)){
        // No outstanding durable transaction. Staging cleanup alone cannot
        // block loading the already committed preferences.
        ClearStages(files,marker);
        return true;
    }
    char phase=0; std::vector<Original> originals;
    if(!ReadMarker(files,marker,sidecar,phase,originals))return false;
    if(phase=='R'&&!RollBack(files,primary,marker,originals))return false;
    return Finish(files,marker);
}
PreferenceCommit CommitPreferenceWrites(settings::IFileStore& files,const std::string& primary,
        const std::string& sidecar,const std::vector<PreferenceWrite>& writes){
    if(writes.empty())return PreferenceCommit::Saved;
    if(primary.empty()||writes.size()>MaxWrites)return PreferenceCommit::Failed;
    const auto marker=primary+PreferencesTransactionSuffix;
    if(files.Exists(marker)&&!RecoverPreferenceWrites(files,primary,sidecar))return PreferenceCommit::RecoveryPending;
    if(!ClearStages(files,marker))return PreferenceCommit::Failed;
    std::vector<Original> originals;
    for(const auto& write:writes){
        if(!AllowedSuffix(write.suffix,sidecar)||std::any_of(originals.begin(),originals.end(),
            [&](const Original& old){return old.suffix==write.suffix;}))return PreferenceCommit::Failed;
        const bool present=files.Exists(primary+write.suffix);
        // A quarantine name was selected because it was unoccupied. Never
        // replace an existing record if something claimed it during planning.
        if(present&&write.suffix.rfind(".corrupt",0)==0)return PreferenceCommit::Failed;
        originals.push_back({write.suffix,present});
    }
    // A single destination needs no rollback journal: its atomic rename is
    // the whole commit. Colour/style-only changes keep that short path.
    if(writes.size()==1){
        const auto stage=Stage(marker,0,".new");
        if(files.Write(stage,writes.front().contents)&&files.Rename(stage,primary+writes.front().suffix))
            return PreferenceCommit::Saved;
        RemoveIfPresent(files,stage);
        return PreferenceCommit::Failed;
    }
    if(!PublishMarker(files,marker,'P',originals)){
        ClearStages(files,marker);return PreferenceCommit::Failed;
    }
    const auto abandon=[&]{
        return Finish(files,marker)?PreferenceCommit::Failed:PreferenceCommit::RecoveryPending;
    };
    for(std::size_t index=0;index<writes.size();++index){
        const auto& write=writes[index];
        if(originals[index].present){
            std::string previous;
            if(!files.Read(primary+write.suffix,previous)||!files.Write(Stage(marker,index,".old"),previous))return abandon();
        }
        if(!files.Write(Stage(marker,index,".new"),write.contents))return abandon();
    }
    if(!PublishMarker(files,marker,'R',originals))return abandon();
    const auto failed=[&]{
        if(RollBack(files,primary,marker,originals)&&Finish(files,marker))return PreferenceCommit::Failed;
        return PreferenceCommit::RecoveryPending;
    };
    for(std::size_t index=0;index<writes.size();++index){
        if(!files.Rename(Stage(marker,index,".new"),primary+writes[index].suffix))return failed();
    }
    if(!Finish(files,marker))return failed();
    return PreferenceCommit::Saved;
}
}
