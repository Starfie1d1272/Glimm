#pragma once
#include <windows.h>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lume::platform::windows {
inline bool RenameShortcutPath(const std::filesystem::path& path){
    return _wcsicmp(path.extension().c_str(),L".lnk")==0;
}
inline bool ValidRenameLeaf(std::wstring_view name){
    if(name.empty()||name.size()>255||name.back()==L'.'||name.back()==L' '||
        name.find_first_of(L"<>:\"/\\|?*")!=name.npos)return false;
    for(const auto ch:name)if(ch<32)return false;
    auto stem=name.substr(0,name.find(L'.'));
    while(!stem.empty()&&stem.back()==L' ')stem.remove_suffix(1);
    const auto matches=[&](const wchar_t* reserved){
        return CompareStringOrdinal(stem.data(),static_cast<int>(stem.size()),reserved,-1,TRUE)==CSTR_EQUAL;
    };
    if(matches(L"CON")||matches(L"PRN")||matches(L"AUX")||matches(L"NUL")||
        matches(L"CONIN$")||matches(L"CONOUT$"))return false;
    if(stem.size()==4&&std::wstring_view(L"123456789¹²³").find(stem.back())!=name.npos){
        stem.remove_suffix(1);
        if(matches(L"COM")||matches(L"LPT"))return false;
    }
    return true;
}
inline std::optional<std::wstring> ItemRenameTarget(std::wstring_view original,std::wstring_view edited,bool shortcut){
    const std::filesystem::path source(original);
    if(!source.is_absolute()||!source.has_filename()||!source.has_parent_path()||!ValidRenameLeaf(edited))return {};
    std::wstring leaf(edited);
    if(shortcut&&!RenameShortcutPath(leaf))leaf+=L".lnk";
    if(!ValidRenameLeaf(leaf))return {};
    return (source.parent_path()/leaf).wstring();
}

// Capture the actual file identity when the editor is opened; a stale
// reference must not rename a replacement file after a delayed confirmation.
struct ItemRenameIdentity {
    DWORD volume=0,low=0,high=0,attributes=0;
    bool Directory()const{return (attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;}
    bool Same(const ItemRenameIdentity& other)const{
        return volume==other.volume&&low==other.low&&high==other.high&&Directory()==other.Directory();
    }
};
inline std::optional<ItemRenameIdentity> RenameIdentity(HANDLE file){
    BY_HANDLE_FILE_INFORMATION info{};
    if(file==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(file,&info)||
        (!info.nFileIndexHigh&&!info.nFileIndexLow))return {};
    return ItemRenameIdentity{info.dwVolumeSerialNumber,info.nFileIndexLow,info.nFileIndexHigh,info.dwFileAttributes};
}
inline std::optional<ItemRenameIdentity> ReadItemRenameIdentity(const std::wstring& path){
    const auto file=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    const auto identity=RenameIdentity(file);
    if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);
    return identity;
}

// The handle identifies the selected entry and denies another delete/rename
// while the file and organizer reference transaction is in progress. Both the
// move and a possible rollback use no-replace, same-directory semantics.
class ItemRenameFile final {
public:
    ItemRenameFile(const std::wstring& source,const ItemRenameIdentity& expected)
        :parent_(std::filesystem::path(source).parent_path().wstring()){
        file_=CreateFileW(source.c_str(),DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        const auto actual=RenameIdentity(file_);
        if(!actual||!actual->Same(expected))Close();
    }
    ~ItemRenameFile(){Close();}
    ItemRenameFile(const ItemRenameFile&)=delete;
    ItemRenameFile& operator=(const ItemRenameFile&)=delete;
    explicit operator bool()const{return file_!=INVALID_HANDLE_VALUE;}
    bool RenameTo(const std::wstring& target){
        const std::filesystem::path destination(target);
        if(!*this||!destination.is_absolute()||!destination.has_filename()||
            !ValidRenameLeaf(destination.filename().wstring())||target.size()>32767||
            CompareStringOrdinal(parent_.c_str(),-1,destination.parent_path().c_str(),-1,TRUE)!=CSTR_EQUAL)return false;
        const auto bytes=target.size()*sizeof(wchar_t);
        std::vector<unsigned char> data(offsetof(FILE_RENAME_INFO,FileName)+bytes+sizeof(wchar_t));
        auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(data.data());
        rename->ReplaceIfExists=FALSE;
        rename->RootDirectory=nullptr;
        rename->FileNameLength=static_cast<DWORD>(bytes);
        std::memcpy(rename->FileName,target.data(),bytes);
        return SetFileInformationByHandle(file_,FileRenameInfo,rename,static_cast<DWORD>(data.size()))!=FALSE;
    }
    void Close(){
        if(file_!=INVALID_HANDLE_VALUE)CloseHandle(file_);
        file_=INVALID_HANDLE_VALUE;
    }
private:
    std::wstring parent_;
    HANDLE file_=INVALID_HANDLE_VALUE;
};
}
