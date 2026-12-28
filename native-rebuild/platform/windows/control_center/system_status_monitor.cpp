#include "platform/windows/control_center/system_status_monitor.h"
#include <objbase.h>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

namespace lume::platform::windows::control_center {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kRefresh = std::chrono::seconds(5);
constexpr auto kExpire = std::chrono::seconds(10);
}

struct SystemStatusMonitor::Data {
    explicit Data(std::function<SystemStatus()> reader) : read(std::move(reader)) {}
    const std::function<SystemStatus()> read;
    std::mutex mutex;
    SystemStatus latest;
    Clock::time_point nextRead = Clock::time_point::min();
    std::uint64_t panelRevision = 0;
    bool reading = false;
};

SystemStatusMonitor::SystemStatusMonitor(std::function<SystemStatus()> read)
    : data_(std::make_shared<Data>(std::move(read))) {}

SystemStatus SystemStatusMonitor::Poll(bool refresh) {
    const auto data = data_;
    std::lock_guard lock(data->mutex);
    const auto now = Clock::now();
    if (refresh && !data->reading && now >= data->nextRead) {
        data->nextRead = now + kRefresh;
        data->reading = true;
        try {
            std::thread([data, now, revision = data->panelRevision] {
                std::optional<SystemStatus> result;
                const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (SUCCEEDED(com)) {
                    try { result = data->read(); } catch (...) {}
                    CoUninitialize();
                }
                std::lock_guard resultLock(data->mutex);
                // A blocked system call cannot create a backlog or replace
                // a newer panel sample when it eventually returns.
                if (result && revision == data->panelRevision && Clock::now() - now < kExpire)
                    data->latest = *result;
                data->reading = false;
            }).detach();
        } catch (...) { data->reading = false; }
    }
    return data->latest;
}

void SystemStatusMonitor::PublishPanel(const SystemStatus& status) {
    std::lock_guard lock(data_->mutex);
    data_->latest = status;
    ++data_->panelRevision;
}

std::shared_ptr<SystemStatusMonitor> SharedSystemStatus() {
    static const auto monitor = std::make_shared<SystemStatusMonitor>();
    return monitor;
}
}
