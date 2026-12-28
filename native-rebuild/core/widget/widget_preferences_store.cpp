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
    const auto state=files_.Inspect(path);
    if(state!=settings::FilePresence::Regular&&state!=settings::FilePresence::Missing)return false;
    if(state==settings::FilePresence::Regular){
        std::string original;
        if(!files_.Read(path,original))return false;
        Preferences old;
        if(Decode(original,old,limits_))writes.push_back({".bak",std::move(original)});
        else {
            for(unsigned i=0;i<1024;++i){
                const auto suffix=".corrupt"+(i?"."+std::to_string(i):"");
                if(files_.Inspect(path+suffix)==settings::FilePresence::Missing){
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
using settings::FilePresence;
constexpr std::size_t MaxWrites=3; // window, recovery record, feature sidecar
struct Original {std::string suffix;bool present;};
struct Journal {char phase='P';unsigned owned=0;std::vector<Original> originals;};
std::string Stage(const std::string& marker,std::size_t index,bool old){
    return marker+"."+std::to_string(index)+(old?".old":".new");
}
unsigned Bit(std::size_t index,bool old){return 1u<<(2*index+(old?1:0));}
unsigned FullMask(const Journal& journal){
    unsigned mask=0;
    for(std::size_t i=0;i<journal.originals.size();++i){
        mask|=Bit(i,false);
        if(journal.originals[i].present)mask|=Bit(i,true);
    }
    return mask;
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
bool Missing(settings::IFileStore& files,const std::string& path){return files.Inspect(path)==FilePresence::Missing;}
bool Regular(settings::IFileStore& files,const std::string& path){return files.Inspect(path)==FilePresence::Regular;}
bool ReplaceRegular(settings::IFileStore& files,const std::string& from,const std::string& to){
    const auto destination=files.Inspect(to);
    return Regular(files,from)&&(destination==FilePresence::Regular||destination==FilePresence::Missing)&&files.Rename(from,to);
}
bool CheckStages(settings::IFileStore& files,const std::string& marker,unsigned owned){
    for(std::size_t i=0;i<MaxWrites;++i)for(const bool old:{false,true}){
        const auto state=files.Inspect(Stage(marker,i,old));
        if(state==FilePresence::Missing)continue;
        // A valid marker grants ownership only of explicitly recorded
        // regular files. Unknown names, links, directories and errors block.
        if(state!=FilePresence::Regular||!(owned&Bit(i,old)))return false;
    }
    return true;
}
bool RemoveOwnedStages(settings::IFileStore& files,const std::string& marker,unsigned owned){
    bool ok=true;
    for(std::size_t i=0;i<MaxWrites;++i)for(const bool old:{false,true})
        if(owned&Bit(i,old))ok=files.RemoveRegular(Stage(marker,i,old))&&ok;
    return ok;
}
std::string EncodeMarker(const Journal& journal){
    std::string text="GlimmPrefs2 "+std::string(1,journal.phase)+" "+std::to_string(journal.owned)+"\n";
    for(const auto& original:journal.originals){
        text+=original.present?"1 ":"0 ";
        text+=original.suffix.empty()?"-":original.suffix;
        text+='\n';
    }
    return text;
}
bool ReadMarker(settings::IFileStore& files,const std::string& path,const std::string& sidecar,Journal& journal){
    std::string text;
    if(!Regular(files,path)||!files.ReadBounded(path,256,text))return false;
    std::istringstream reader(text);
    std::string version,phase,flag,suffix;
    if(!(reader>>version>>phase>>journal.owned)||version!="GlimmPrefs2"||
       (phase!="P"&&phase!="R"&&phase!="C"))return false;
    journal.phase=phase.front();
    while(reader>>flag){
        if(!(reader>>suffix)||(flag!="0"&&flag!="1")||journal.originals.size()==MaxWrites)return false;
        if(suffix=="-")suffix.clear();
        if(!AllowedSuffix(suffix,sidecar)||(flag=="1"&&suffix.rfind(".corrupt",0)==0)||
           std::any_of(journal.originals.begin(),journal.originals.end(),
            [&](const Original& old){return old.suffix==suffix;}))return false;
        journal.originals.push_back({suffix,flag=="1"});
    }
    const auto all=FullMask(journal);
    return reader.eof()&&!journal.originals.empty()&&!(journal.owned&~all)&&
        (journal.phase=='P'||journal.owned==all);
}
bool SameOriginals(const Journal& a,const Journal& b){
    return a.originals.size()==b.originals.size()&&std::equal(a.originals.begin(),a.originals.end(),b.originals.begin(),
        [](const Original& x,const Original& y){return x.suffix==y.suffix&&x.present==y.present;});
}
bool ValidSuccessor(const Journal& old,const Journal& next){
    if(!SameOriginals(old,next))return false;
    if(old.phase=='P'&&next.phase=='P'){
        const unsigned added=next.owned^old.owned;
        return (next.owned&old.owned)==old.owned&&added&&(added&(added-1))==0;
    }
    return old.owned==next.owned&&((old.phase=='P'&&next.phase=='R')||(old.phase=='R'&&next.phase=='C'));
}
// Reserve each marker update exclusively. A failed publication cannot
// accidentally erase a pre-existing .tmp name.
bool UpdateMarker(settings::IFileStore& files,const std::string& marker,const Journal& journal){
    const auto pending=marker+".tmp";
    if(!Regular(files,marker)||!files.CreateNew(pending,EncodeMarker(journal)))return false;
    if(ReplaceRegular(files,pending,marker))return true;
    files.RemoveRegular(pending); // this invocation created the exclusive file
    return false;
}
bool ResolveMarkerUpdate(settings::IFileStore& files,const std::string& marker,const std::string& sidecar,Journal& journal){
    const auto pending=marker+".tmp";
    if(Missing(files,pending))return true;
    Journal next;
    if(!ReadMarker(files,pending,sidecar,next)||!ValidSuccessor(journal,next))return false;
    // For ownership progress, adopting a complete P marker accounts for an
    // interrupted marker rename. A staged R or C marker is NOT a publication:
    // discard it and honor the previous durable phase instead.
    if(journal.phase=='P'&&next.phase=='P'){
        if(!ReplaceRegular(files,pending,marker))return false;
        journal=std::move(next);
        return true;
    }
    return files.RemoveRegular(pending);
}
bool Finish(settings::IFileStore& files,const std::string& marker,const Journal& journal){
    // Keep the validated journal until every recorded stage has been retired.
    // On retry, absent owned stages are fine but unknown files are never erased.
    return Missing(files,marker+".tmp")&&CheckStages(files,marker,journal.owned)&&
        RemoveOwnedStages(files,marker,journal.owned)&&files.RemoveRegular(marker);
}
// R is published only after every new and old image exists. Rename consumes
// its source; a missing .new identifies a published target. Restoring .old
// consumes it as well, so another recovery pass is idempotent.
bool RollBack(settings::IFileStore& files,const std::string& primary,const std::string& marker,const Journal& journal){
    bool ok=true;
    for(std::size_t i=journal.originals.size();i>0;){
        --i;
        if(Regular(files,Stage(marker,i,false)))continue;
        if(!Missing(files,Stage(marker,i,false))){ok=false;continue;}
        const auto& original=journal.originals[i];
        const auto destination=primary+original.suffix;
        if(original.present){
            const auto old=Stage(marker,i,true);
            if(Regular(files,old))ok=ReplaceRegular(files,old,destination)&&ok;
            else ok=Missing(files,old)&&Regular(files,destination)&&ok; // already restored
        }else ok=files.RemoveRegular(destination)&&ok;
    }
    return ok;
}
}
bool RecoverPreferenceWrites(settings::IFileStore& files,const std::string& primary,const std::string& sidecar){
    if(primary.empty())return true;
    const auto marker=primary+PreferencesTransactionSuffix;
    if(Missing(files,marker)){
        // With no marker, there is no ownership of any staged filename. The
        // committed configuration can still be read, but new writes and data
        // migration will reject that collision instead of deleting it.
        return true;
    }
    Journal journal;
    if(!ReadMarker(files,marker,sidecar,journal)||!ResolveMarkerUpdate(files,marker,sidecar,journal)||
       !CheckStages(files,marker,journal.owned))return false;
    if(journal.phase=='R'){
        if(!RollBack(files,primary,marker,journal))return false;
        journal.phase='C';
        if(!UpdateMarker(files,marker,journal))return false;
    }
    return Finish(files,marker,journal);
}
PreferenceCommit CommitPreferenceWrites(settings::IFileStore& files,const std::string& primary,
        const std::string& sidecar,const std::vector<PreferenceWrite>& writes){
    if(writes.empty())return PreferenceCommit::Saved;
    if(primary.empty()||writes.size()>MaxWrites)return PreferenceCommit::Failed;
    const auto marker=primary+PreferencesTransactionSuffix;
    if(!RecoverPreferenceWrites(files,primary,sidecar))return PreferenceCommit::RecoveryPending;
    if(!Missing(files,marker)||!Missing(files,marker+".tmp")||!CheckStages(files,marker,0))return PreferenceCommit::Failed;
    Journal journal;
    for(const auto& write:writes){
        if(!AllowedSuffix(write.suffix,sidecar)||std::any_of(journal.originals.begin(),journal.originals.end(),
            [&](const Original& old){return old.suffix==write.suffix;}))return PreferenceCommit::Failed;
        const auto state=files.Inspect(primary+write.suffix);
        if(state!=FilePresence::Regular&&state!=FilePresence::Missing)return PreferenceCommit::Failed;
        const bool present=state==FilePresence::Regular;
        if(present&&write.suffix.rfind(".corrupt",0)==0)return PreferenceCommit::Failed;
        journal.originals.push_back({write.suffix,present});
    }
    if(!files.CreateNew(marker,EncodeMarker(journal)))
        return Missing(files,marker)?PreferenceCommit::Failed:PreferenceCommit::RecoveryPending;
    const auto abandon=[&]{
        // No destination was changed. Only files this invocation exclusively
        // created are ours, even if another file appeared at a planned name.
        if(!RemoveOwnedStages(files,marker,journal.owned)||!Missing(files,marker+".tmp"))
            return PreferenceCommit::RecoveryPending;
        return files.RemoveRegular(marker)?PreferenceCommit::Failed:PreferenceCommit::RecoveryPending;
    };
    const auto stage=[&](std::size_t index,bool old,const std::string& value){
        if(!files.CreateNew(Stage(marker,index,old),value))return false;
        journal.owned|=Bit(index,old);
        // Record the exclusive creation before proceeding; on an interruption
        // with a not-yet-recorded name recovery fails closed instead of
        // guessing ownership. Durable targets remain untouched in P.
        return UpdateMarker(files,marker,journal);
    };
    for(std::size_t i=0;i<writes.size();++i){
        const auto& write=writes[i];
        if(journal.originals[i].present){
            std::string previous;
            if(!Regular(files,primary+write.suffix)||!files.Read(primary+write.suffix,previous)||!stage(i,true,previous))
                return abandon();
        }
        if(!stage(i,false,write.contents))return abandon();
    }
    journal.phase='R';
    if(!UpdateMarker(files,marker,journal))return abandon();
    const auto failed=[&]{
        if(!RollBack(files,primary,marker,journal))return PreferenceCommit::RecoveryPending;
        journal.phase='C';
        // A failed commit could have left a valid staged C marker. Recover
        // uses the durable R marker, repeating the now harmless rollback.
        if(!Missing(files,marker+".tmp")||!UpdateMarker(files,marker,journal)||!Finish(files,marker,journal))
            return PreferenceCommit::RecoveryPending;
        return PreferenceCommit::Failed;
    };
    for(std::size_t i=0;i<writes.size();++i){
        const auto destination=primary+writes[i].suffix;
        const auto staged=Stage(marker,i,false);
        if(journal.originals[i].present){
            if(!Regular(files,destination)||!ReplaceRegular(files,staged,destination))return failed();
        }else if(!Regular(files,staged)||!files.RenameNew(staged,destination))return failed();
    }
    journal.phase='C';
    // Only a published cleanup marker commits the multi-file operation.
    if(!UpdateMarker(files,marker,journal))return failed();
    Finish(files,marker,journal); // committed; C remains if cleanup is blocked
    return PreferenceCommit::Saved;
}
}
