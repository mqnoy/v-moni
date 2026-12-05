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
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>
#include <mutex>
#include <unordered_map>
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
#elif defined(_WIN32)
std::string win_wide_to_utf8(const wchar_t *wstr) {
    if (wstr == nullptr || wstr[0] == L'\0') {
        return {};
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

uint64_t luid_to_u64(const LUID &luid) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) |
           static_cast<uint64_t>(luid.LowPart);
}

std::optional<std::pair<uint64_t, uint32_t>> parse_pdh_gpu_instance(const wchar_t *name) {
    if (name == nullptr) {
        return std::nullopt;
    }
    const wchar_t *luid_pos = wcsstr(name, L"luid_0x");
    if (luid_pos == nullptr) {
        return std::nullopt;
    }
    wchar_t *end1 = nullptr;
    const unsigned long hi = wcstoul(luid_pos + 7, &end1, 16);
    if (end1 == nullptr || wcsncmp(end1, L"_0x", 3) != 0) {
        return std::nullopt;
    }
    wchar_t *end2 = nullptr;
    const unsigned long lo = wcstoul(end1 + 3, &end2, 16);
    if (end2 == end1 + 3) {
        return std::nullopt;
    }

    uint32_t eng_id = 0;
    if (const wchar_t *eng_pos = wcsstr(end2, L"_eng_"); eng_pos != nullptr) {
        eng_id = static_cast<uint32_t>(wcstoul(eng_pos + 5, nullptr, 10));
    }

    const uint64_t luid_key = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    return std::make_pair(luid_key, eng_id);
}

std::unordered_map<uint64_t, float> query_pdh_gpu_utilization() {
    std::unordered_map<uint64_t, float> result;

    using PdhOpenQueryWFn = PDH_STATUS(WINAPI *)(LPCWSTR, DWORD_PTR, PDH_HQUERY *);
    using PdhAddEnglishCounterWFn = PDH_STATUS(WINAPI *)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER *);
    using PdhCollectQueryDataFn = PDH_STATUS(WINAPI *)(PDH_HQUERY);
    using PdhGetFormattedCounterArrayWFn = PDH_STATUS(WINAPI *)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD,
                                                                PPDH_FMT_COUNTERVALUE_ITEM_W);

    static HMODULE pdh_mod = LoadLibraryW(L"pdh.dll");
    if (pdh_mod == nullptr) {
        return result;
    }
    static const auto fn_open = reinterpret_cast<PdhOpenQueryWFn>(GetProcAddress(pdh_mod, "PdhOpenQueryW"));
    static const auto fn_add =
        reinterpret_cast<PdhAddEnglishCounterWFn>(GetProcAddress(pdh_mod, "PdhAddEnglishCounterW"));
    static const auto fn_collect = reinterpret_cast<PdhCollectQueryDataFn>(GetProcAddress(pdh_mod, "PdhCollectQueryData"));
    static const auto fn_array =
        reinterpret_cast<PdhGetFormattedCounterArrayWFn>(GetProcAddress(pdh_mod, "PdhGetFormattedCounterArrayW"));
    if (fn_open == nullptr || fn_add == nullptr || fn_collect == nullptr || fn_array == nullptr) {
        return result;
    }

    static std::mutex pdh_mutex;
    static PDH_HQUERY query = nullptr;
    static PDH_HCOUNTER counter = nullptr;
    static bool initialized = false;

    std::lock_guard<std::mutex> lock(pdh_mutex);
    if (!initialized) {
        if (fn_open(nullptr, 0, &query) == ERROR_SUCCESS &&
            fn_add(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter) == ERROR_SUCCESS) {
            (void)fn_collect(query); // Prime baseline sample
            initialized = true;
        }
        return result;
    }

    if (fn_collect(query) != ERROR_SUCCESS) {
        return result;
    }

    DWORD buf_size = 0;
    DWORD item_count = 0;
    const PDH_STATUS size_st = fn_array(counter, PDH_FMT_DOUBLE, &buf_size, &item_count, nullptr);
    if (size_st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || buf_size == 0) {
        return result;
    }

    std::vector<uint8_t> raw(buf_size, 0);
    auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(raw.data());
    if (fn_array(counter, PDH_FMT_DOUBLE, &buf_size, &item_count, items) != ERROR_SUCCESS) {
        return result;
    }

    // Sum utilization across processes per (LUID, engine), then take the busiest engine per GPU.
    std::unordered_map<uint64_t, std::unordered_map<uint32_t, double>> per_luid_engine;
    for (DWORD i = 0; i < item_count; ++i) {
        const auto &it = items[i];
        if (it.FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && it.FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) {
            continue;
        }
        if (it.FmtValue.doubleValue <= 0.0) {
            continue;
        }
        const auto parsed = parse_pdh_gpu_instance(it.szName);
        if (!parsed.has_value()) {
            continue;
        }
        per_luid_engine[parsed->first][parsed->second] += it.FmtValue.doubleValue;
    }

    for (const auto &[luid_key, engines] : per_luid_engine) {
        double max_eng = 0.0;
        for (const auto &[_, val] : engines) {
            max_eng = std::max(max_eng, val);
        }
        result[luid_key] = std::clamp(static_cast<float>(max_eng), 0.0f, 100.0f);
    }
    return result;
}

std::vector<GpuUsageInfo> query_windows_nvidia_smi() {
    std::vector<GpuUsageInfo> out;

    static bool checked_path = false;
    static std::wstring smi_path;
    if (!checked_path) {
        checked_path = true;
        wchar_t buf[MAX_PATH]{};
        if (SearchPathW(nullptr, L"nvidia-smi.exe", nullptr, MAX_PATH, buf, nullptr) > 0) {
            smi_path = buf;
        }
    }
    if (smi_path.empty()) {
        return out;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return out;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    std::wstring cmd =
        L"\"" + smi_path +
        L"\" --query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu --format=csv,noheader,nounits";
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                                   &pi);
    CloseHandle(write_pipe);

    if (!ok) {
        CloseHandle(read_pipe);
        return out;
    }

    std::string raw_output;
    char chunk[512];
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, chunk, sizeof(chunk) - 1, &bytes_read, nullptr) && bytes_read > 0) {
        raw_output.append(chunk, bytes_read);
    }
    CloseHandle(read_pipe);
    WaitForSingleObject(pi.hProcess, 1500);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    std::stringstream lines(raw_output);
    std::string line;
    while (std::getline(lines, line)) {
        line = trim_copy(line);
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
#elif defined(_WIN32)
    const auto pdh_utils = query_pdh_gpu_utilization();
    const auto nv_gpus = query_windows_nvidia_smi();

    using CreateDXGIFactory1Fn = HRESULT(WINAPI *)(REFIID, void **);
    static HMODULE dxgi_mod = LoadLibraryW(L"dxgi.dll");
    static const auto fn_create_factory =
        dxgi_mod ? reinterpret_cast<CreateDXGIFactory1Fn>(GetProcAddress(dxgi_mod, "CreateDXGIFactory1")) : nullptr;

    if (fn_create_factory != nullptr) {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(fn_create_factory(IID_PPV_ARGS(factory.GetAddressOf())))) {
            std::unordered_map<uint64_t, size_t> seen_luid_index;
            std::unordered_map<uint64_t, size_t> seen_pci_index;
            for (UINT idx = 0;; ++idx) {
                Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(idx, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_ADAPTER_DESC1 desc{};
                if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                    continue;
                }

                const uint64_t luid_key = luid_to_u64(desc.AdapterLuid);
                const uint64_t pci_key =
                    (static_cast<uint64_t>(desc.VendorId) << 32) | static_cast<uint64_t>(desc.DeviceId);

                float util_pct = 0.0f;
                if (auto it = pdh_utils.find(luid_key); it != pdh_utils.end()) {
                    util_pct = it->second;
                }

                // Skip duplicate DXGI entries for the same physical GPU (common on Optimus / IddCx laptops),
                // keeping the highest observed utilization.
                if (auto it = seen_luid_index.find(luid_key); it != seen_luid_index.end()) {
                    gpus[it->second].utilization_percent = std::max(gpus[it->second].utilization_percent, util_pct);
                    continue;
                }
                if (desc.VendorId != 0 && desc.DeviceId != 0) {
                    if (auto it = seen_pci_index.find(pci_key); it != seen_pci_index.end()) {
                        gpus[it->second].utilization_percent =
                            std::max(gpus[it->second].utilization_percent, util_pct);
                        continue;
                    }
                }

                GpuUsageInfo g;
                g.name = win_wide_to_utf8(desc.Description);
                if (g.name.empty()) {
                    g.name = "GPU " + std::to_string(idx);
                }

                g.vram_total_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ull * 1024ull);
                Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
                if (SUCCEEDED(adapter.As(&adapter3))) {
                    DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
                    if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                        g.vram_used_mb = vmi.CurrentUsage / (1024ull * 1024ull);
                        if (g.vram_total_mb == 0 && vmi.Budget > 0) {
                            g.vram_total_mb = vmi.Budget / (1024ull * 1024ull);
                        }
                    }
                }

                g.utilization_percent = util_pct;

                if (desc.VendorId == 0x10DE) {
                    for (const auto &nv : nv_gpus) {
                        if (g.name == nv.name || g.name.find("NVIDIA") != std::string::npos) {
                            if (nv.utilization_percent >= 0.0f) {
                                g.utilization_percent = nv.utilization_percent;
                            }
                            if (nv.vram_total_mb > 0) {
                                g.vram_used_mb = nv.vram_used_mb;
                                g.vram_total_mb = nv.vram_total_mb;
                            }
                            if (nv.temperature_c >= 0) {
                                g.temperature_c = nv.temperature_c;
                            }
                            break;
                        }
                    }
                }

                seen_luid_index[luid_key] = gpus.size();
                if (desc.VendorId != 0 && desc.DeviceId != 0) {
                    seen_pci_index[pci_key] = gpus.size();
                }
                gpus.push_back(std::move(g));
            }
        }
    }

    if (gpus.empty() && !nv_gpus.empty()) {
        gpus = nv_gpus;
    }
#endif

    return gpus;
}

} // namespace vmoni
