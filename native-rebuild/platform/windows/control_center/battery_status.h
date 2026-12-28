#pragma once
#include <windows.h>

namespace lume::platform::windows::control_center {
struct BatteryStatus {
    int percent = -1;
    bool charging = false;
};

constexpr BatteryStatus BatteryFromPower(const SYSTEM_POWER_STATUS& power) {
    // UNKNOWN has every bit set; being plugged in does not imply charging.
    if (power.BatteryFlag == BATTERY_FLAG_UNKNOWN || (power.BatteryFlag & BATTERY_FLAG_NO_BATTERY) ||
        power.BatteryLifePercent > 100) return {};
    return {power.BatteryLifePercent,
            power.BatteryLifePercent < 100 && (power.BatteryFlag & BATTERY_FLAG_CHARGING) != 0};
}
}  // namespace lume::platform::windows::control_center
