#pragma once
#include "platform/windows/widget_ui/widget_canvas.h"
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>
namespace lume::platform::windows {
// Standard icon working-set budget used by Dock and Launchpad, and the
// prefetch budget for organizer windows.
inline constexpr std::size_t MaxIconPaths = 256;
// At 1200x720 DIP the organizer has at most 52 columns and 30 intersecting
// rows of 22-DIP icons at 50%, zero spacing, and with names hidden.
inline constexpr std::size_t MaxOrganizerViewportIconPaths = 52 * 32;
enum class OrganizerImagePurpose { Icon, MediaThumbnail, LightForeground };
unsigned OrganizerIconPixelsForDpi(unsigned dpi);
std::shared_ptr<const WidgetBitmap> ReadOrganizerIcon(const std::wstring&,const std::atomic_bool& cancelled,unsigned pixelSize=64);
// Independent feature resource. Paint only reads immutable pixels; Shell
// extraction runs serially in a disposable process, never the material layer.
// The worker exits after each finite batch; cached pixels need no idle thread.
class OrganizerIconCache final {
public:
    using Loader=std::function<std::shared_ptr<const WidgetBitmap>(const std::wstring&,const std::atomic_bool&,unsigned pixelSize)>;
    using Notify=std::function<void()>;
    // Recent mode retains other tabs' completed icons in a bounded LRU cache.
    // Default mode keeps only wanted paths, as used by the Dock.
    // A cache has a fixed purpose, so path-only keys cannot mix Dock icons
    // with the organizer's media thumbnails.
    explicit OrganizerIconCache(Loader={},bool keepRecent=false,std::size_t maxWanted=MaxIconPaths,
        OrganizerImagePurpose=OrganizerImagePurpose::Icon);
    ~OrganizerIconCache();
    OrganizerIconCache(const OrganizerIconCache&)=delete;
    OrganizerIconCache& operator=(const OrganizerIconCache&)=delete;
    // UI-owner calls are serialized. Notify runs on the worker and may only
    // post a notification; it must not call SetPaths/Stop.
    // A size change (or an app-list theme change) refreshes affected paths while retaining the old visible
    // bitmap. Completed paths keep only one bitmap, not one per historical DPI.
    // Input order is load priority. Recent mode retains up to the larger of
    // MaxIconPaths and the current request count. Current paths cannot be evicted.
    bool SetPaths(const std::vector<std::wstring>&,Notify,unsigned pixelSize=64);
    // Shell/file resource changes invalidate only matching cached paths or
    // descendants, including in-flight work. Keep current pixels until a
    // fresh lookup succeeds. Association changes invalidate the entire cache.
    bool Invalidate(const std::vector<std::wstring>& paths,bool descendants=false);
    bool InvalidateAll();
    // After an actual rename, discard pixels and in-flight results for both
    // spellings (including cached descendants). The owner then sets new paths.
    void ForgetRenamedPath(const std::wstring& source,const std::wstring& target,bool directory);
    // Explicit owner polling: two delayed recovery batches, then stop until
    // the wanted paths/DPI/resources change. A failed replacement is retried
    // within the same limit even when the previous bitmap remains visible.
    bool RetryMissing();
    bool HasPendingRefresh()const;
    std::shared_ptr<const WidgetBitmap> Find(const std::wstring&)const;
    std::size_t CachedPaths()const;
    // Stop pending extraction and callbacks while keeping the bounded completed
    // bitmap cache for a quick feature off/on cycle. Stop still releases it all.
    void Suspend();
    void Stop();
    static unsigned ActiveWorkers();
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
