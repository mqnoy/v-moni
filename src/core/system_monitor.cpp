#include "core/system_monitor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace vmoni {

namespace {

std::string trim_copy(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) {
        ++start;
    }
    return s.substr(start);
}

#if defined(__linux__)
std::optional<uint64_t> read_u64_file(const std::filesystem::path &path) {
    std::ifstream f(path);
    uint64_t val = 0;
    if (f >> val) {
        return val;
    }
    return std::nullopt;
}

std::string read_line_file(const std::filesystem::path &path) {
    std::ifstream f(path);
    std::string line;
    if (std::getline(f, line)) {
        return trim_copy(line);
    }
    return {};
}

int read_hwmon_temp_c(const std::filesystem::path &dev_dir) {
    const std::filesystem::path hwmon_root = dev_dir / "hwmon";
    std::error_code ec;
    if (!std::filesystem::exists(hwmon_root, ec)) {
        return -1;
    }
    for (const auto &entry : std::filesystem::directory_iterator(hwmon_root, ec)) {
        if (ec) {
            break;
        }
        auto millic = read_u64_file(entry.path() / "temp1_input");
        if (millic.has_value() && *millic > 0) {
            return static_cast<int>(*millic / 1000u);
        }
    }
    return -1;
}

std::vector<GpuUsageInfo> query_nvidia_smi() {
    std::vector<GpuUsageInfo> out;
    FILE *pipe = ::popen("nvidia-smi --query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu "
                         "--format=csv,noheader,nounits 2>/dev/null",
                         "r");
    if (!pipe) {
        return out;
    }

    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
        std::string line = trim_copy(buf);
        if (line.empty()) {
            continue;
        }
        std::stringstream ss(line);
        std::string name, util_s, mem_used_s, mem_tot_s, temp_s;
        if (std::getline(ss, name, ',') && std::getline(ss, util_s, ',') && std::getline(ss, mem_used_s, ',') &&
            std::getline(ss, mem_tot_s, ',') && std::getline(ss, temp_s, ',')) {
            GpuUsageInfo g;
            g.name = trim_copy(name);
            try {
                g.utilization_percent = std::clamp(std::stof(trim_copy(util_s)), 0.0f, 100.0f);
            } catch (...) {
                g.utilization_percent = -1.0f;
            }
            try {
                g.vram_used_mb = static_cast<uint64_t>(std::stoull(trim_copy(mem_used_s)));
                g.vram_total_mb = static_cast<uint64_t>(std::stoull(trim_copy(mem_tot_s)));
            } catch (...) {
                g.vram_used_mb = 0;
                g.vram_total_mb = 0;
            }
            try {
                g.temperature_c = std::stoi(trim_copy(temp_s));
            } catch (...) {
                g.temperature_c = -1;
            }
            out.push_back(std::move(g));
        }
    }
    ::pclose(pipe);
    return out;
}
#endif

} // namespace

SystemMonitor::SystemMonitor() = default;

SystemMonitor::~SystemMonitor() { stop(); }

void SystemMonitor::start(uint32_t interval_ms) {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }
    const uint32_t sleep_ms = std::max<uint32_t>(250u, interval_ms);
    // Prime CPU baseline immediately so first visible tick has a valid delta.
    (void)sample_once();

    worker_ = std::thread([this, sleep_ms]() {
        while (running_.load(std::memory_order_acquire)) {
            const uint32_t step = 100u;
            for (uint32_t waited = 0; waited < sleep_ms && running_.load(std::memory_order_acquire); waited += step) {
                std::this_thread::sleep_for(std::chrono::milliseconds(step));
            }
            if (!running_.load(std::memory_order_acquire)) {
                break;
            }
            (void)sample_once();
        }
    });
}

void SystemMonitor::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

SystemMetrics SystemMonitor::sample_once() {
    SystemMetrics m;
    m.cpu_percent = sample_cpu_percent(m.cpu_core_percents);
    sample_ram(m.ram_used_mb, m.ram_total_mb, m.ram_percent);
    m.gpus = sample_gpus();

    std::lock_guard<std::mutex> lock(mutex_);
    m.sample_count = latest_.sample_count + 1;
    latest_ = m;
    return m;
}

SystemMetrics SystemMonitor::latest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

float SystemMonitor::sample_cpu_percent(std::vector<float> &core_percents) {
    core_percents.clear();
#if defined(__linux__)
    std::ifstream f("/proc/stat");
    std::string line;
    float agg_percent = 0.0f;
    std::vector<CpuTick> current_cores;

    while (std::getline(f, line)) {
        if (line.rfind("cpu", 0) != 0) {
            break;
        }
        std::istringstream iss(line);
        std::string label;
        uint64_t user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (!(iss >> label >> user >> nice >> system >> idle)) {
            continue;
        }
        iss >> iowait >> irq >> softirq >> steal;

        const uint64_t idle_all = idle + iowait;
        const uint64_t non_idle = user + nice + system + irq + softirq + steal;
        const uint64_t total = idle_all + non_idle;

        if (label == "cpu") {
            if (!has_prev_cpu_) {
                prev_cpu_total_ = total;
                prev_cpu_idle_ = idle_all;
                has_prev_cpu_ = true;
                agg_percent = 0.0f;
            } else {
                const uint64_t total_delta = (total > prev_cpu_total_) ? (total - prev_cpu_total_) : 0;
                const uint64_t idle_delta = (idle_all > prev_cpu_idle_) ? (idle_all - prev_cpu_idle_) : 0;
                prev_cpu_total_ = total;
                prev_cpu_idle_ = idle_all;
                if (total_delta > 0) {
                    const float busy = static_cast<float>(total_delta - std::min(idle_delta, total_delta));
                    agg_percent = std::clamp((busy / static_cast<float>(total_delta)) * 100.0f, 0.0f, 100.0f);
                }
            }
        } else if (label.size() > 3 && label[3] >= '0' && label[3] <= '9') {
            current_cores.push_back(CpuTick{total, idle_all});
        }
    }

    if (!current_cores.empty()) {
        core_percents.resize(current_cores.size(), 0.0f);
        if (prev_core_ticks_.size() == current_cores.size()) {
            for (size_t i = 0; i < current_cores.size(); ++i) {
                const uint64_t total_delta = (current_cores[i].total > prev_core_ticks_[i].total)
                                                 ? (current_cores[i].total - prev_core_ticks_[i].total)
                                                 : 0;
                const uint64_t idle_delta = (current_cores[i].idle > prev_core_ticks_[i].idle)
                                                ? (current_cores[i].idle - prev_core_ticks_[i].idle)
                                                : 0;
                if (total_delta > 0) {
                    const float busy = static_cast<float>(total_delta - std::min(idle_delta, total_delta));
                    core_percents[i] = std::clamp((busy / static_cast<float>(total_delta)) * 100.0f, 0.0f, 100.0f);
                }
            }
        }
        prev_core_ticks_ = std::move(current_cores);
    }

    return agg_percent;

#elif defined(_WIN32)
    FILETIME idle_ft{}, kernel_ft{}, user_ft{};
    if (!GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        return 0.0f;
    }
    auto to_u64 = [](const FILETIME &ft) -> uint64_t {
        return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    };
    const uint64_t idle = to_u64(idle_ft);
    const uint64_t total = to_u64(kernel_ft) + to_u64(user_ft);
    if (!has_prev_cpu_) {
        prev_cpu_total_ = total;
        prev_cpu_idle_ = idle;
        has_prev_cpu_ = true;
        return 0.0f;
    }
    const uint64_t total_delta = (total > prev_cpu_total_) ? (total - prev_cpu_total_) : 0;
    const uint64_t idle_delta = (idle > prev_cpu_idle_) ? (idle - prev_cpu_idle_) : 0;
    prev_cpu_total_ = total;
    prev_cpu_idle_ = idle;
    if (total_delta == 0) {
        return 0.0f;
    }
    const float busy = static_cast<float>(total_delta - std::min(idle_delta, total_delta));
    return std::clamp((busy / static_cast<float>(total_delta)) * 100.0f, 0.0f, 100.0f);

#elif defined(__APPLE__)
    host_cpu_load_info_data_t cpuinfo{};
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&cpuinfo), &count) !=
        KERN_SUCCESS) {
        return 0.0f;
    }
    const uint64_t idle = cpuinfo.cpu_ticks[CPU_STATE_IDLE];
    const uint64_t total = static_cast<uint64_t>(cpuinfo.cpu_ticks[CPU_STATE_USER]) +
                           cpuinfo.cpu_ticks[CPU_STATE_SYSTEM] + cpuinfo.cpu_ticks[CPU_STATE_NICE] + idle;
    if (!has_prev_cpu_) {
        prev_cpu_total_ = total;
        prev_cpu_idle_ = idle;
        has_prev_cpu_ = true;
        return 0.0f;
    }
    const uint64_t total_delta = (total > prev_cpu_total_) ? (total - prev_cpu_total_) : 0;
    const uint64_t idle_delta = (idle > prev_cpu_idle_) ? (idle - prev_cpu_idle_) : 0;
    prev_cpu_total_ = total;
    prev_cpu_idle_ = idle;
    if (total_delta == 0) {
        return 0.0f;
    }
    const float busy = static_cast<float>(total_delta - std::min(idle_delta, total_delta));
    return std::clamp((busy / static_cast<float>(total_delta)) * 100.0f, 0.0f, 100.0f);
#else
    return 0.0f;
#endif
}

void SystemMonitor::sample_ram(uint64_t &used_mb, uint64_t &total_mb, float &percent) const {
    used_mb = 0;
    total_mb = 0;
    percent = 0.0f;

#if defined(__linux__)
    std::ifstream f("/proc/meminfo");
    std::string key;
    uint64_t value_kb = 0;
    std::string unit;
    uint64_t total_kb = 0;
    uint64_t avail_kb = 0;
    while (f >> key >> value_kb) {
        std::getline(f, unit);
        if (key == "MemTotal:") {
            total_kb = value_kb;
        } else if (key == "MemAvailable:") {
            avail_kb = value_kb;
        }
        if (total_kb > 0 && avail_kb > 0) {
            break;
        }
    }
    if (total_kb > 0) {
        const uint64_t used_kb = (total_kb > avail_kb) ? (total_kb - avail_kb) : 0;
        total_mb = total_kb / 1024u;
        used_mb = used_kb / 1024u;
        percent = std::clamp((static_cast<float>(used_kb) / static_cast<float>(total_kb)) * 100.0f, 0.0f, 100.0f);
    }

#elif defined(_WIN32)
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st) && st.ullTotalPhys > 0) {
        total_mb = st.ullTotalPhys / (1024ull * 1024ull);
        const uint64_t used_bytes = st.ullTotalPhys - st.ullAvailPhys;
        used_mb = used_bytes / (1024ull * 1024ull);
        percent =
            std::clamp((static_cast<float>(used_bytes) / static_cast<float>(st.ullTotalPhys)) * 100.0f, 0.0f, 100.0f);
    }

#elif defined(__APPLE__)
    uint64_t mem_bytes = 0;
    size_t len = sizeof(mem_bytes);
    if (sysctlbyname("hw.memsize", &mem_bytes, &len, nullptr, 0) == 0 && mem_bytes > 0) {
        total_mb = mem_bytes / (1024ull * 1024ull);
        vm_statistics64_data_t vm_stat{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm_stat), &count) ==
            KERN_SUCCESS) {
            const uint64_t page_size = static_cast<uint64_t>(vm_kernel_page_size);
            const uint64_t used_bytes =
                (static_cast<uint64_t>(vm_stat.active_count) + vm_stat.wire_count + vm_stat.compressor_page_count) *
                page_size;
            used_mb = used_bytes / (1024ull * 1024ull);
            percent =
                std::clamp((static_cast<float>(used_bytes) / static_cast<float>(mem_bytes)) * 100.0f, 0.0f, 100.0f);
        }
    }
#endif
}

std::vector<GpuUsageInfo> SystemMonitor::sample_gpus() const {
    std::vector<GpuUsageInfo> gpus;

#if defined(__linux__)
    // 1. Query NVIDIA GPUs via nvidia-smi if available
    auto nv_gpus = query_nvidia_smi();
    const bool has_nvidia_smi = !nv_gpus.empty();
    for (auto &g : nv_gpus) {
        gpus.push_back(std::move(g));
    }

    // 2. Query DRM sysfs GPUs (AMD amdgpu & Intel i915/xe)
    const std::filesystem::path drm_root("/sys/class/drm");
    std::error_code ec;
    if (std::filesystem::exists(drm_root, ec)) {
        std::vector<std::string> card_names;
        for (const auto &entry : std::filesystem::directory_iterator(drm_root, ec)) {
            if (ec) {
                break;
            }
            const std::string name = entry.path().filename().string();
            // Match "card0", "card1", ... (exclude "card0-DP-1" connectors)
            if (name.rfind("card", 0) == 0 && name.find('-') == std::string::npos) {
                card_names.push_back(name);
            }
        }
        std::sort(card_names.begin(), card_names.end());

        for (const auto &card : card_names) {
            const std::filesystem::path card_dir = drm_root / card;
            const std::filesystem::path dev_dir = card_dir / "device";
            const std::string vendor = read_line_file(dev_dir / "vendor");
            if (vendor.empty()) {
                continue;
            }
            if (vendor == "0x10de" && has_nvidia_smi) {
                continue; // Already reported with full telemetry by nvidia-smi
            }

            std::error_code drv_ec;
            std::string driver;
            auto drv_link = std::filesystem::read_symlink(dev_dir / "driver", drv_ec);
            if (!drv_ec) {
                driver = drv_link.filename().string();
            }

            GpuUsageInfo g;
            if (vendor == "0x8086") {
                g.name = "Intel GPU (" + (driver.empty() ? card : driver) + ")";
            } else if (vendor == "0x1002") {
                g.name = "AMD GPU (" + (driver.empty() ? card : driver) + ")";
            } else if (vendor == "0x10de") {
                g.name = "NVIDIA GPU (" + (driver.empty() ? card : driver) + ")";
            } else {
                g.name = "GPU " + card + " (" + vendor + ")";
            }

            // AMD amdgpu exposes gpu_busy_percent and VRAM sysfs directly
            if (auto busy = read_u64_file(dev_dir / "gpu_busy_percent"); busy.has_value()) {
                g.utilization_percent = std::clamp(static_cast<float>(*busy), 0.0f, 100.0f);
            } else if (vendor == "0x8086") {
                // Intel i915 exposes frequency scaling (gt_cur_freq_mhz / gt_max_freq_mhz)
                auto cur_f = read_u64_file(card_dir / "gt_cur_freq_mhz");
                auto max_f = read_u64_file(card_dir / "gt_max_freq_mhz");
                auto min_f = read_u64_file(card_dir / "gt_min_freq_mhz");
                if (cur_f && max_f && *max_f > 0) {
                    const uint64_t lo = (min_f && *min_f < *max_f) ? *min_f : 0;
                    const uint64_t span = (*max_f > lo) ? (*max_f - lo) : *max_f;
                    const uint64_t above = (*cur_f > lo) ? (*cur_f - lo) : 0;
                    g.utilization_percent =
                        std::clamp((static_cast<float>(above) / static_cast<float>(span)) * 100.0f, 0.0f, 100.0f);
                }
            }

            if (auto vram_used = read_u64_file(dev_dir / "mem_info_vram_used"); vram_used.has_value()) {
                g.vram_used_mb = *vram_used / (1024ull * 1024ull);
            }
            if (auto vram_tot = read_u64_file(dev_dir / "mem_info_vram_total"); vram_tot.has_value()) {
                g.vram_total_mb = *vram_tot / (1024ull * 1024ull);
            }
            g.temperature_c = read_hwmon_temp_c(dev_dir);

            gpus.push_back(std::move(g));
        }
    }
#endif

    return gpus;
}

} // namespace vmoni
