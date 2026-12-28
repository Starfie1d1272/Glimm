#include "apps/shell/island_tools_preferences.h"

namespace lume::shell {
using Json = nlohmann::json;
using Policy = dynamic_island::ClipboardPolicy;
Json EncodeIslandToolsSettings(const IslandToolsSettings& value) {
    return {{"clipboardEnabled", value.clipboardEnabled}, {"stashEnabled", value.stashEnabled},
        {"clipboardLimit", value.clipboardLimit}, {"clipboardDays", value.policy.days},
        {"clipboardOrder",static_cast<int>(value.policy.order)}, {"clipboardFilter",static_cast<int>(value.policy.filter)},
        {"clipboardClearOnExit",value.policy.clearOnExit}};
}
bool SetIslandToolsSetting(IslandToolsSettings& next,const std::string& key,const Json& value) {
    const auto integer=[&](int minimum,int maximum){return value.is_number_integer()&&value>=minimum&&value<=maximum;};
    if(key=="clipboardEnabled"&&value.is_boolean())next.clipboardEnabled=value.get<bool>();
    else if(key=="stashEnabled"&&value.is_boolean())next.stashEnabled=value.get<bool>();
    else if(key=="clipboardLimit"&&integer(1,1000))next.clipboardLimit=value.get<int>();
    else if(key=="clipboardDays"&&integer(0,30)&&(value==0||value==1||value==7||value==30))next.policy.days=value.get<int>();
    else if(key=="clipboardOrder"&&integer(0,3))next.policy.order=static_cast<Policy::Order>(value.get<int>());
    else if(key=="clipboardFilter"&&integer(0,4))next.policy.filter=static_cast<Policy::Filter>(value.get<int>());
    else if(key=="clipboardClearOnExit"&&value.is_boolean())next.policy.clearOnExit=value.get<bool>();
    else return false;
    return true;
}
namespace {
constexpr std::size_t MaxFileBytes = 1024;
bool Decode(const Json& value, IslandToolsSettings& out) {
    if(!value.is_object()||(value.size()!=3&&value.size()!=7))return false;
    for(const auto* key:{"clipboardEnabled","stashEnabled","clipboardLimit"})if(!value.contains(key))return false;
    IslandToolsSettings next;
    if(value.size()==7)for(const auto* key:{"clipboardDays","clipboardOrder","clipboardFilter","clipboardClearOnExit"})if(!value.contains(key))return false;
    for(const auto& entry:value.items())if(!SetIslandToolsSetting(next,entry.key(),entry.value()))return false;
    out=next;
    return true;
}
}
IslandToolsPreferences::IslandToolsPreferences(settings::IFileStore& files, const std::string& islandPath)
    : files_(files), path_(islandPath.empty() ? std::string{} : islandPath + ".tools-settings") { Load(); }
void IslandToolsPreferences::Load() {
    if (path_.empty() || !files_.Exists(path_)) return;
    std::string data;
    if (files_.ReadBounded(path_, MaxFileBytes, data)) {
        const auto value = Json::parse(data, nullptr, false);
        if (value.is_object() && value.size() == 2 && value.contains("version") &&
            value["version"].is_number_integer() && value["version"] == 1 && value.contains("preferences") &&
            Decode(value["preferences"], preferences_)) return;
    }
    error_ = "load";
}
bool IslandToolsPreferences::Commit(const IslandToolsSettings& next) {
    if (next.clipboardLimit < 1 || next.clipboardLimit > 1000 || !next.policy.Valid()) { error_ = "invalid"; return false; }
    if (path_.empty()) { error_ = "save"; return false; }
    const auto temporary = path_ + ".tmp";
    const auto data = Json{{"version", 1}, {"preferences", EncodeIslandToolsSettings(next)}}.dump();
    if (files_.Write(temporary, data) && files_.Rename(temporary, path_)) {
        preferences_ = next; error_.clear(); return true;
    }
    files_.Remove(temporary); error_ = "save"; return false;
}
}
