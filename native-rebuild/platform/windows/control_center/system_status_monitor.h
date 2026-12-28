#pragma once
#include "platform/windows/control_center/system_controls.h"
#include <functional>
#include <memory>

namespace lume::platform::windows::control_center {
// One status cache for the shell. A visible panel publishes rich reads here;
// otherwise Poll requests a narrow read without creating a window.
class SystemStatusMonitor final {
public:
    explicit SystemStatusMonitor(std::function<SystemStatus()> read = ReadStatus);
    SystemStatus Poll(bool refresh);
    void PublishPanel(const SystemStatus& status);

private:
    struct Data;
    std::shared_ptr<Data> data_;
};

std::shared_ptr<SystemStatusMonitor> SharedSystemStatus();
}
