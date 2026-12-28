#pragma once
#include <string>
#include <utility>

namespace lume::settings {
enum class FilePresence { Missing, Regular, Other, Unavailable };
class IFileStore {
public:
    virtual ~IFileStore() = default;
    virtual bool Read(const std::string& path, std::string& out) const = 0;
    // In-memory adapters may use this default. Disk adapters should reject the
    // size before allocating/reading the payload.
    virtual bool ReadBounded(const std::string& path,std::size_t limit,std::string& out) const {
        std::string value;
        if(!Read(path,value)||value.size()>limit)return false;
        out=std::move(value);return true;
    }
    virtual bool Exists(const std::string& path) const = 0;
    // Memory adapters can use the default. File-system implementations must
    // distinguish inaccessible paths, directories and links from absence.
    virtual FilePresence Inspect(const std::string& path) const {
        return Exists(path)?FilePresence::Regular:FilePresence::Missing;
    }
    // Never replace anything at this name, even if it appeared after inspection.
    // Adapters without exclusive creation cannot write a preference transaction.
    virtual bool CreateNew(const std::string&,const std::string&) {return false;}
    // Transaction cleanup must not remove a directory or reparse point.
    virtual bool RemoveRegular(const std::string& path) {
        const auto state=Inspect(path);
        return state==FilePresence::Missing || (state==FilePresence::Regular && Remove(path));
    }
    virtual bool Write(const std::string& path, const std::string& value) = 0;
    // Success replaces the target. Failure leaves both source and target unchanged.
    virtual bool Rename(const std::string& from, const std::string& to) = 0;
    // Publish only to a vacant name. Failure preserves both source and target.
    virtual bool RenameNew(const std::string&,const std::string&) {return false;}
    virtual bool Remove(const std::string& path) = 0;
};
}  // namespace lume::settings
