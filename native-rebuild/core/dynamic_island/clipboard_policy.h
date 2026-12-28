// SPDX-License-Identifier: AGPL-3.0-only
// Policy adapted from Lume v1.2.0: https://github.com/HloongDev/Lumedesktop/tree/v1.2.0
#pragma once
namespace lume::dynamic_island {
struct ClipboardPolicy {
    // Manual preserves Glimm's existing drag order. Other orders are views.
    enum class Order { Manual, Recent, FirstCopy, MostUsed };
    enum class Filter { All, Text, Links, Images, Files };
    Order order = Order::Manual;
    Filter filter = Filter::All;
    int days = 0;
    bool clearOnExit = false;
    bool Valid() const {
        return (days == 0 || days == 1 || days == 7 || days == 30) &&
            order >= Order::Manual && order <= Order::MostUsed &&
            filter >= Filter::All && filter <= Filter::Files;
    }
    bool Manual() const { return order == Order::Manual && filter == Filter::All; }
};
}
