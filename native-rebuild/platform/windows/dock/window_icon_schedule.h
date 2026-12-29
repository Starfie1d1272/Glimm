#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace lume::platform::windows {
struct WindowIconRequest {
    std::string key;
    std::uint64_t checked = 0;
    bool hasBitmap = false;
};
// Untested/changed identities first, then oldest checks. A prefix of failed
// lookups must not repeatedly monopolize a bounded worker batch.
inline std::vector<std::string> DueWindowIcons(std::vector<WindowIconRequest> candidates,
                                               std::uint64_t now, std::size_t limit) {
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [now](const auto& candidate) {
        return candidate.checked && (now <= candidate.checked || now - candidate.checked < (candidate.hasBitmap ? 30000u : 5000u));
    }), candidates.end());
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return a.checked < b.checked;
    });
    std::vector<std::string> keys;
    for (auto& candidate : candidates) {
        if (keys.size() >= limit) break;
        keys.push_back(std::move(candidate.key));
    }
    return keys;
}
}