#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vmoni {

struct GpuUsageInfo {
    std::string name;
    float utilization_percent = -1.0f; // 0..100, or <0 if unavailable
    uint64_t vram_used_mb = 0;
    uint64_t vram_total_mb = 0;
    int temperature_c = -1; // <0 if unavailable
};

struct SystemMetrics {
    float cpu_percent = 0.0f;
    std::vector<float> cpu_core_percents;
    uint64_t ram_used_mb = 0;
    uint64_t ram_total_mb = 0;
    float ram_percent = 0.0f;
    std::vector<GpuUsageInfo> gpus;
    uint64_t sample_count = 0;
};

class SystemMonitor {
  public:
    SystemMonitor();
    ~SystemMonitor();

    SystemMonitor(const SystemMonitor &) = delete;
    SystemMonitor &operator=(const SystemMonitor &) = delete;

    /// Start background 1 Hz sampler thread (safe to call once).
    void start(uint32_t interval_ms = 1000);

    /// Stop background sampler thread cleanly.
    void stop();

    /// Take a single synchronous sample and update the cached snapshot.
    SystemMetrics sample_once();

    /// Retrieve the latest cached metrics without blocking rendering.
    [[nodiscard]] SystemMetrics latest() const;

  private:
    struct CpuTick {
        uint64_t total = 0;
        uint64_t idle = 0;
    };

    float sample_cpu_percent(std::vector<float> &core_percents);
    void sample_ram(uint64_t &used_mb, uint64_t &total_mb, float &percent) const;
    [[nodiscard]] std::vector<GpuUsageInfo> sample_gpus() const;

    mutable std::mutex mutex_;
    SystemMetrics latest_;

    std::atomic<bool> running_{false};
    std::thread worker_;

    // Previous CPU ticks for delta calculation
    uint64_t prev_cpu_total_ = 0;
    uint64_t prev_cpu_idle_ = 0;
    bool has_prev_cpu_ = false;
    std::vector<CpuTick> prev_core_ticks_;
};

} // namespace vmoni
