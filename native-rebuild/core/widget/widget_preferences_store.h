#pragma once
#include "core/widget/widget_preferences.h"
#include "core/settings/file_store.h"
#include <vector>
namespace lume::widget {
enum class LoadState { Fresh,Loaded,Recovered,Failed };
struct LoadedPreferences {Preferences value;LoadState state=LoadState::Fresh;};
// Write a widget preference file and, when needed, its existing recovery record.
// Paths are suffixes of the widget's own primary path, not arbitrary files.
struct PreferenceWrite {std::string suffix;std::string contents;};
class PreferencesStore final {
public:
    PreferencesStore(settings::IFileStore& files,Limits limits):files_(files),limits_(limits){}
    LoadedPreferences Load(const std::string& path)const;
    bool Save(const std::string& path,const Preferences&);
    bool PlanSave(const std::string& path,const Preferences&,std::vector<PreferenceWrite>&)const;
private:
    settings::IFileStore& files_;Limits limits_;
};

// Only widgets that own both a window record and a separate feature record
// need this transaction. Existing primary/sidecar/backup formats are unchanged.
// A single active writer owns each widget's transaction and its stage names;
// absent destinations are published without overwriting a newly appearing file.
inline constexpr char PreferencesTransactionSuffix[]=".prefs-txn";
enum class PreferenceCommit { Saved, Failed, RecoveryPending };
bool RecoverPreferenceWrites(settings::IFileStore&,const std::string& primary,const std::string& sidecar);
PreferenceCommit CommitPreferenceWrites(settings::IFileStore&,const std::string& primary,
    const std::string& sidecar,const std::vector<PreferenceWrite>&);
}
