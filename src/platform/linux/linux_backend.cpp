#include "platform/linux/linux_backend.hpp"
#include "platform/linux/gnome_mutter_virtual.h"
#include "platform/linux/vkms_manager.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(VMONI_HAS_WAYLAND)
extern "C" {
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
}
#endif

#if defined(VMONI_HAS_LIBDRM)
extern "C" {
#include <xf86drm.h>
}
#endif

#include "platform/linux/wlr_compositor_bridge.h"

namespace vmoni::linux_backend {

namespace {

constexpr size_t kMaxInputQueueSize = 256;
constexpr uint32_t kBtnLeft = 0x110;
constexpr uint32_t kBtnRight = 0x111;
constexpr uint32_t kBtnMiddle = 0x112;

int64_t steady_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

uint32_t steady_now_ms() {
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::string sanitize_socket_component(const std::string &raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        out = "display";
    }
    if (out.size() > 24) {
        out.resize(24);
    }
    return out;
}

std::optional<std::string> find_executable_in_path(const std::string &name) {
    const char *path_env = std::getenv("PATH");
    if (!path_env || !*path_env) {
        return std::nullopt;
    }

    std::stringstream ss(path_env);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) {
            continue;
        }
        std::filesystem::path candidate = std::filesystem::path(dir) / name;
        if (::access(candidate.c_str(), X_OK) == 0) {
            return candidate.string();
        }
    }
    return std::nullopt;
}

std::string read_sysfs_trimmed(const std::filesystem::path &path) {
    std::ifstream f(path);
    std::string line;
    if (!std::getline(f, line)) {
        return {};
    }
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

std::string strip_hex_prefix(const std::string &hex) {
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        return hex.substr(2);
    }
    return hex;
}

std::vector<GpuDeviceInfo> enumerate_linux_gpus() {
    std::vector<GpuDeviceInfo> gpus;
    const std::filesystem::path dri_dir("/dev/dri");
    std::error_code ec;
    if (!std::filesystem::exists(dri_dir, ec) || !std::filesystem::is_directory(dri_dir, ec)) {
        return gpus;
    }

    std::vector<std::string> node_names;
    for (const auto &entry : std::filesystem::directory_iterator(dri_dir, ec)) {
        if (ec) {
            break;
        }
        const std::string fname = entry.path().filename().string();
        if (fname.rfind("renderD", 0) == 0 && ::access(entry.path().c_str(), R_OK | W_OK) == 0) {
            node_names.push_back(fname);
        }
    }
    std::sort(node_names.begin(), node_names.end());

    for (const auto &fname : node_names) {
        GpuDeviceInfo info;
        info.id = "/dev/dri/" + fname;
        const std::filesystem::path sys_dev = std::filesystem::path("/sys/class/drm") / fname / "device";
        info.vendor_id = read_sysfs_trimmed(sys_dev / "vendor");
        info.device_id = read_sysfs_trimmed(sys_dev / "device");

        std::error_code drv_ec;
        auto drv_link = std::filesystem::read_symlink(sys_dev / "driver", drv_ec);
        if (!drv_ec) {
            info.driver = drv_link.filename().string();
        }

        std::string vendor_label = "GPU";
        if (info.vendor_id == "0x8086") {
            vendor_label = "Intel";
            info.is_discrete = false;
        } else if (info.vendor_id == "0x10de") {
            vendor_label = "NVIDIA";
            info.is_discrete = true;
        } else if (info.vendor_id == "0x1002") {
            vendor_label = "AMD";
            info.is_discrete = true;
        }

        info.name = vendor_label;
        if (!info.driver.empty()) {
            info.name += " (" + info.driver + ")";
        }
        if (!info.device_id.empty()) {
            info.name += " [" + info.vendor_id + ":" + strip_hex_prefix(info.device_id) + "]";
        }
        info.name += " - " + info.id;
        gpus.push_back(std::move(info));
    }
    return gpus;
}

std::vector<std::string> find_drm_render_nodes(std::string &driver_info) {
    std::vector<std::string> accessible_nodes;
    const std::filesystem::path dri_dir("/dev/dri");
    std::error_code ec;
    if (!std::filesystem::exists(dri_dir, ec) || !std::filesystem::is_directory(dri_dir, ec)) {
        return accessible_nodes;
    }

    for (const auto &entry : std::filesystem::directory_iterator(dri_dir, ec)) {
        if (ec) {
            break;
        }
        const std::string filename = entry.path().filename().string();
        if (filename.rfind("renderD", 0) != 0) {
            continue;
        }
        const std::string full_path = entry.path().string();
        if (::access(full_path.c_str(), R_OK | W_OK) == 0) {
            accessible_nodes.push_back(full_path);
#if defined(VMONI_HAS_LIBDRM)
            if (driver_info.empty()) {
                int fd = ::open(full_path.c_str(), O_RDWR | O_CLOEXEC);
                if (fd >= 0) {
                    drmVersionPtr ver = drmGetVersion(fd);
                    if (ver && ver->name) {
                        driver_info = ver->name;
                    }
                    if (ver) {
                        drmFreeVersion(ver);
                    }
                    ::close(fd);
                }
            }
#else
            (void)driver_info;
#endif
        }
    }

    std::sort(accessible_nodes.begin(), accessible_nodes.end());
    return accessible_nodes;
}

inline uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

void draw_filled_rect(uint32_t *pixels, uint32_t width, uint32_t height, int x0, int y0, int x1, int y1,
                      uint32_t color) {
    int cx0 = std::max(0, x0);
    int cy0 = std::max(0, y0);
    int cx1 = std::min(static_cast<int>(width), x1);
    int cy1 = std::min(static_cast<int>(height), y1);
    if (cx0 >= cx1 || cy0 >= cy1) {
        return;
    }
    for (int y = cy0; y < cy1; ++y) {
        uint32_t *row = pixels + static_cast<size_t>(y) * width;
        std::fill(row + cx0, row + cx1, color);
    }
}

void close_dma_buf_if_valid(CapturedFrame &frame) {
    if (frame.dma_buf_fd >= 0) {
        ::close(frame.dma_buf_fd);
        frame.dma_buf_fd = -1;
    }
}

bool terminate_pid_impl(pid_t pid) {
    if (pid <= 0) {
        return false;
    }

    int status = 0;
    pid_t w = ::waitpid(pid, &status, WNOHANG);
    if (w == pid) {
        return true;
    }

    if (::kill(pid, SIGTERM) != 0) {
        if (errno == ESRCH) {
            return true;
        }
        return false;
    }

    for (int i = 0; i < 20; ++i) {
        w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            return true;
        }
        if (w == -1 && errno == ECHILD) {
            if (::kill(pid, 0) != 0 && errno == ESRCH) {
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ::kill(pid, SIGKILL);
    ::waitpid(pid, &status, 0);
    return true;
}

} // namespace

struct VirtualDisplaySession {
    DisplayInfo info;
    std::string wayland_socket;
    std::string wayland_socket_path;
    std::string xwayland_display;
    std::string vkms_device_name;
    std::string hyprland_output_name;
    bool using_wayland_server = false;
    bool using_wlroots = false;
    bool using_vkms = false;
    bool using_gnome_mutter = false;
    bool using_hyprland = false;
    vmoni_gnome_virtual *gnome_session = nullptr;

    bool capture_active = false;
    uint64_t frame_counter = 0;
    std::mutex mailbox_mutex;
    std::optional<CapturedFrame> mailbox_frame;
    std::atomic<bool> has_client_windows{false};

    // Input telemetry & bounded queue
    float cursor_norm_x = 0.5f;
    float cursor_norm_y = 0.5f;
    uint8_t mouse_buttons_mask = 0;
    float wheel_accum_y = 0.0f;
    uint32_t last_key_scancode = 0;
    bool last_key_pressed = false;
    uint64_t input_event_count = 0;
    std::deque<InputEvent> input_queue;

    // Wayland / wlroots runtime handles
    std::atomic<bool> loop_stop{false};
    std::thread event_loop_thread;
#if defined(VMONI_HAS_WAYLAND)
    struct wl_display *wl_display_handle = nullptr;
#endif
    vmoni_wlr_session *wlr_session = nullptr;

    void teardown_compositor() {
        if (gnome_session) {
            vmoni_gnome_virtual_destroy(gnome_session);
            gnome_session = nullptr;
            using_gnome_mutter = false;
        }
        if (using_hyprland && !hyprland_output_name.empty()) {
            const std::string cmd = "hyprctl output remove " + hyprland_output_name + " >/dev/null 2>&1";
            [[maybe_unused]] int rc = std::system(cmd.c_str());
            using_hyprland = false;
            hyprland_output_name.clear();
        }
        if (using_vkms && !vkms_device_name.empty()) {
            (void)vkms::destroy_vkms_device(vkms_device_name);
            using_vkms = false;
            vkms_device_name.clear();
        }
        if (wlr_session) {
            vmoni_wlr_destroy(wlr_session);
            wlr_session = nullptr;
        }
        loop_stop.store(true, std::memory_order_release);
        if (event_loop_thread.joinable()) {
            event_loop_thread.join();
        }
#if defined(VMONI_HAS_WAYLAND)
        if (wl_display_handle) {
            wl_display_destroy_clients(wl_display_handle);
            wl_display_destroy(wl_display_handle);
            wl_display_handle = nullptr;
        }
#endif
        if (!wayland_socket_path.empty()) {
            std::error_code ec;
            std::filesystem::remove(wayland_socket_path, ec);
            std::filesystem::remove(wayland_socket_path + ".lock", ec);
            wayland_socket_path.clear();
        }
        std::lock_guard<std::mutex> mlock(mailbox_mutex);
        if (mailbox_frame.has_value()) {
            close_dma_buf_if_valid(*mailbox_frame);
            mailbox_frame.reset();
        }
    }

    ~VirtualDisplaySession() { teardown_compositor(); }
};

struct LinuxBackendState {
    mutable std::mutex mutex;
    std::atomic<uint64_t> socket_seq{1};
    std::unordered_map<DisplayId, std::shared_ptr<VirtualDisplaySession>> displays;
    std::unordered_map<uint64_t, LaunchedProcess> processes;

    void cleanup_all() {
        std::vector<std::shared_ptr<VirtualDisplaySession>> sessions_to_destroy;
        std::vector<pid_t> pids_to_terminate;
        {
            std::lock_guard<std::mutex> lock(mutex);
            sessions_to_destroy.reserve(displays.size());
            for (auto &[id, session] : displays) {
                sessions_to_destroy.push_back(std::move(session));
            }
            displays.clear();

            pids_to_terminate.reserve(processes.size());
            for (auto &[pid, proc] : processes) {
                if (proc.running) {
                    pids_to_terminate.push_back(static_cast<pid_t>(pid));
                }
            }
            processes.clear();
        }

        for (pid_t pid : pids_to_terminate) {
            terminate_pid_impl(pid);
        }
        for (auto &session : sessions_to_destroy) {
            if (session) {
                session->teardown_compositor();
            }
        }
    }

    ~LinuxBackendState() { cleanup_all(); }
};

// ============================================================================
// LinuxVirtualDisplay
// ============================================================================

LinuxVirtualDisplay::LinuxVirtualDisplay(std::shared_ptr<LinuxBackendState> state) : state_(std::move(state)) {}

LinuxVirtualDisplay::~LinuxVirtualDisplay() {
    if (state_) {
        (void)destroy_all_displays();
    }
}

std::string LinuxVirtualDisplay::backend_name() const {
#if defined(VMONI_HAS_WLROOTS)
    return "Linux/NixOS (wlroots + Wayland nested compositor)";
#elif defined(VMONI_HAS_WAYLAND)
    return "Linux/NixOS (wayland-server nested compositor + CPU fallback)";
#else
    return "Linux/NixOS (Headless virtual compositor fallback)";
#endif
}

std::vector<GpuDeviceInfo> LinuxVirtualDisplay::list_gpus() const { return enumerate_linux_gpus(); }

std::vector<PreflightCheck> LinuxVirtualDisplay::run_preflight() {
    std::vector<PreflightCheck> checks;

    // 1. DRM/GPU render node availability (/dev/dri/renderD*)
    {
        std::string driver_info;
        auto nodes = find_drm_render_nodes(driver_info);
        PreflightCheck drm_check;
        drm_check.name = "DRM GPU Render Node (/dev/dri/renderD*)";
        drm_check.required = false; // Headless CPU fallback remains usable in CI
        if (!nodes.empty()) {
            drm_check.passed = true;
            drm_check.message = "Accessible render node: " + nodes.front();
            if (!driver_info.empty()) {
                drm_check.message += " (driver: " + driver_info + ")";
            }
            if (nodes.size() > 1) {
                drm_check.message += " [+" + std::to_string(nodes.size() - 1) + " more]";
            }
        } else {
            drm_check.passed = false;
            drm_check.message = "No accessible /dev/dri/renderD* node found; running in CPU RGBA fallback mode.";
            drm_check.action_hint =
                "NixOS: enable hardware.graphics.enable = true and add user to [ \"render\" \"video\" ]. "
                "Standard Linux: run `sudo usermod -aG render,video $USER` and re-login.";
        }
        checks.push_back(std::move(drm_check));
    }

    // 2. Xwayland binary in PATH
    {
        auto xwayland_path = find_executable_in_path("Xwayland");
        PreflightCheck xw_check;
        xw_check.name = "XWayland Binary";
        xw_check.required = false;
        if (xwayland_path.has_value()) {
            xw_check.passed = true;
            xw_check.message = "Found Xwayland at " + *xwayland_path;
        } else {
            xw_check.passed = false;
            xw_check.message =
                "Xwayland not found in PATH; Wayland-native apps work, but legacy X11 apps cannot be isolated.";
            xw_check.action_hint = "NixOS: add `pkgs.xwayland` to environment.systemPackages or use `nix develop`. "
                                   "Debian/Ubuntu: `sudo apt install xwayland`. Arch: `sudo pacman -S xorg-xwayland`.";
        }
        checks.push_back(std::move(xw_check));
    }

    // 3. WAYLAND_DISPLAY / DISPLAY & XDG_RUNTIME_DIR environment status
    {
        const char *wayland_disp = std::getenv("WAYLAND_DISPLAY");
        const char *x11_disp = std::getenv("DISPLAY");
        const char *xdg_runtime = std::getenv("XDG_RUNTIME_DIR");

        PreflightCheck env_check;
        env_check.name = "Desktop Session & Runtime Directory";
        env_check.required = false;

        const bool has_wayland = (wayland_disp && *wayland_disp);
        const bool has_x11 = (x11_disp && *x11_disp);
        const bool has_runtime_dir = (xdg_runtime && *xdg_runtime && ::access(xdg_runtime, W_OK | X_OK) == 0);

        if ((has_wayland || has_x11) && has_runtime_dir) {
            env_check.passed = true;
            std::string session_desc;
            if (has_wayland) {
                session_desc += std::string("WAYLAND_DISPLAY=") + wayland_disp;
            }
            if (has_x11) {
                if (!session_desc.empty()) {
                    session_desc += ", ";
                }
                session_desc += std::string("DISPLAY=") + x11_disp;
            }
            env_check.message = "Active session (" + session_desc + "), XDG_RUNTIME_DIR=" + xdg_runtime;
        } else {
            env_check.passed = false;
            std::string reason;
            if (!has_wayland && !has_x11) {
                reason = "Neither WAYLAND_DISPLAY nor DISPLAY is set (headless/CI environment).";
            } else {
                reason = "XDG_RUNTIME_DIR is missing or not writable.";
            }
            env_check.message = reason;
            env_check.action_hint = "Run inside a Wayland/X11 desktop session with a writable XDG_RUNTIME_DIR "
                                    "(e.g. `export XDG_RUNTIME_DIR=/run/user/$(id -u)`).";
        }
        checks.push_back(std::move(env_check));
    }

    // 4. Compiled compositor capabilities
    {
        PreflightCheck cap_check;
        cap_check.name = "Compositor Capabilities";
        cap_check.required = false;
        cap_check.passed = true;

        std::string caps;
#if defined(VMONI_HAS_WAYLAND)
        caps += "wayland-server=ON";
#else
        caps += "wayland-server=OFF";
#endif
#if defined(VMONI_HAS_WLROOTS)
        caps += ", wlroots=ON";
#else
        caps += ", wlroots=OFF";
#endif
#if defined(VMONI_HAS_LIBDRM)
        caps += ", libdrm=ON";
#else
        caps += ", libdrm=OFF";
#endif
        cap_check.message = caps;
        checks.push_back(std::move(cap_check));
    }

    // 5. OS Extended Monitor (Auto: GNOME Mutter / Hyprland / Sway / VKMS)
    if (vmoni_gnome_virtual_available()) {
        PreflightCheck chk;
        chk.name = "OS Extended Monitor (GNOME Mutter)";
        chk.required = false;
        chk.passed = true;
        chk.message = "GNOME Mutter ScreenCast (RecordVirtual + PipeWire) ready — zero-sudo 3rd monitor supported";
        checks.push_back(std::move(chk));
    } else if (std::getenv("HYPRLAND_INSTANCE_SIGNATURE") && find_executable_in_path("hyprctl")) {
        PreflightCheck chk;
        chk.name = "OS Extended Monitor (Hyprland)";
        chk.required = false;
        chk.passed = true;
        chk.message = "Hyprland headless output (`hyprctl output create headless`) ready";
        checks.push_back(std::move(chk));
    } else if (std::getenv("SWAYSOCK") && find_executable_in_path("swaymsg")) {
        PreflightCheck chk;
        chk.name = "OS Extended Monitor (Sway)";
        chk.required = false;
        chk.passed = true;
        chk.message = "Sway headless output (`swaymsg create_output`) ready";
        checks.push_back(std::move(chk));
    } else {
        checks.push_back(vkms::run_vkms_preflight());
    }

    return checks;
}

Result<DisplayInfo> LinuxVirtualDisplay::create_display(const DisplayConfig &config) {
    if (config.id.empty()) {
        return Result<DisplayInfo>::err("Display ID must not be empty");
    }
    if (config.resolution.width == 0 || config.resolution.height == 0 || config.resolution.refresh_hz == 0) {
        return Result<DisplayInfo>::err("Display resolution and refresh rate must be positive");
    }

    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->displays.find(config.id) != state_->displays.end()) {
            return Result<DisplayInfo>::err("Virtual display already exists: " + config.id);
        }
    }

    auto session = std::make_shared<VirtualDisplaySession>();
    session->info.config = config;
    session->info.state = DisplayState::Starting;

    if (config.mode == DisplayMode::ExtendedOS) {
        const uint64_t seq = state_->socket_seq.fetch_add(1, std::memory_order_relaxed);

        // 1. GNOME (Mutter): RecordVirtual + PipeWire (appears directly in GNOME Displays, zero root!)
        if (vmoni_gnome_virtual_available()) {
            auto on_gnome_frame = [](void *ud, const uint8_t *pixel_data, uint32_t w, uint32_t h, uint32_t stride,
                                     bool is_bgra, const vmoni_gnome_cursor *cur) {
                auto *sess = static_cast<VirtualDisplaySession *>(ud);
                if (!sess || !pixel_data || w == 0 || h == 0) {
                    return;
                }
                sess->has_client_windows.store(true, std::memory_order_release);
                const size_t bytes = static_cast<size_t>(stride) * static_cast<size_t>(h);

                std::lock_guard<std::mutex> mlock(sess->mailbox_mutex);
                if (!sess->mailbox_frame.has_value()) {
                    sess->mailbox_frame.emplace();
                }
                auto &frame = *sess->mailbox_frame;
                frame.width = w;
                frame.height = h;
                frame.stride = stride;
                frame.timestamp_ns = steady_now_ns();
                frame.handle_type = GpuHandleType::CpuRGBA;
                frame.dma_buf_fd = -1;
                frame.is_bgra = is_bgra;
                frame.frame_index = ++sess->frame_counter;
                frame.cpu_rgba.resize(bytes);
                std::memcpy(frame.cpu_rgba.data(), pixel_data, bytes);
                if (cur) {
                    frame.cursor.visible = cur->visible;
                    frame.cursor.x = cur->x;
                    frame.cursor.y = cur->y;
                    frame.cursor.hotspot_x = cur->hotspot_x;
                    frame.cursor.hotspot_y = cur->hotspot_y;
                    frame.cursor.width = cur->width;
                    frame.cursor.height = cur->height;
                    frame.cursor.is_bgra = cur->is_bgra;
                    if (cur->bitmap_updated && cur->pixels && cur->pixels_size > 0) {
                        frame.cursor.bitmap_updated = true;
                        frame.cursor.pixels.assign(cur->pixels, cur->pixels + cur->pixels_size);
                    }
                    // Note: if mailbox_frame already had a pending bitmap_updated=true that
                    // ViewerWindow hasn't consumed yet, preserve it rather than clearing it!
                }
            };

            auto on_gnome_dmabuf = [](void *ud, int dmabuf_fd, uint32_t w, uint32_t h, uint32_t stride, uint32_t offset,
                                      uint32_t drm_fourcc, uint64_t modifier, const vmoni_gnome_cursor *cur) {
                auto *sess = static_cast<VirtualDisplaySession *>(ud);
                if (!sess || w == 0 || h == 0) {
                    if (dmabuf_fd >= 0) {
                        ::close(dmabuf_fd);
                    }
                    return;
                }
                if (dmabuf_fd < 0) {
                    // Cursor-only update (Mutter sent SPA_META_Cursor with empty video chunk).
                    if (!cur) {
                        return;
                    }
                    std::lock_guard<std::mutex> mlock(sess->mailbox_mutex);
                    if (!sess->mailbox_frame.has_value()) {
                        sess->mailbox_frame.emplace();
                        auto &cf = *sess->mailbox_frame;
                        cf.width = w;
                        cf.height = h;
                        cf.handle_type = GpuHandleType::None;
                        cf.dma_buf_fd = -1;
                        cf.timestamp_ns = steady_now_ns();
                    }
                    auto &frame = *sess->mailbox_frame;
                    frame.cursor.visible = cur->visible;
                    frame.cursor.x = cur->x;
                    frame.cursor.y = cur->y;
                    frame.cursor.hotspot_x = cur->hotspot_x;
                    frame.cursor.hotspot_y = cur->hotspot_y;
                    frame.cursor.width = cur->width;
                    frame.cursor.height = cur->height;
                    frame.cursor.is_bgra = cur->is_bgra;
                    if (cur->bitmap_updated && cur->pixels && cur->pixels_size > 0) {
                        frame.cursor.bitmap_updated = true;
                        frame.cursor.pixels.assign(cur->pixels, cur->pixels + cur->pixels_size);
                    }
                    return;
                }
                sess->has_client_windows.store(true, std::memory_order_release);

                std::lock_guard<std::mutex> mlock(sess->mailbox_mutex);
                if (sess->mailbox_frame.has_value()) {
                    close_dma_buf_if_valid(*sess->mailbox_frame);
                } else {
                    sess->mailbox_frame.emplace();
                }
                auto &frame = *sess->mailbox_frame;
                frame.width = w;
                frame.height = h;
                frame.stride = stride;
                frame.timestamp_ns = steady_now_ns();
                frame.handle_type = GpuHandleType::VulkanDmaBuf;
                frame.dma_buf_fd = dmabuf_fd;
                frame.dma_buf_offset = offset;
                frame.dma_buf_fourcc = drm_fourcc;
                frame.dma_buf_modifier = modifier;
                frame.is_bgra = false;
                frame.cpu_rgba.clear();
                frame.frame_index = ++sess->frame_counter;
                if (cur) {
                    frame.cursor.visible = cur->visible;
                    frame.cursor.x = cur->x;
                    frame.cursor.y = cur->y;
                    frame.cursor.hotspot_x = cur->hotspot_x;
                    frame.cursor.hotspot_y = cur->hotspot_y;
                    frame.cursor.width = cur->width;
                    frame.cursor.height = cur->height;
                    frame.cursor.is_bgra = cur->is_bgra;
                    if (cur->bitmap_updated && cur->pixels && cur->pixels_size > 0) {
                        frame.cursor.bitmap_updated = true;
                        frame.cursor.pixels.assign(cur->pixels, cur->pixels + cur->pixels_size);
                    }
                    // Note: if mailbox_frame already had a pending bitmap_updated=true that
                    // ViewerWindow hasn't consumed yet, preserve it rather than clearing it!
                }
            };

            uint32_t pw_node_id = 0;
            char err_buf[256] = {};
            session->gnome_session = vmoni_gnome_virtual_create(
                config.resolution.width, config.resolution.height, config.resolution.refresh_hz, on_gnome_frame,
                on_gnome_dmabuf, session.get(), &pw_node_id, err_buf, sizeof(err_buf));
            if (!session->gnome_session) {
                return Result<DisplayInfo>::err(std::string("GNOME Mutter virtual monitor failed: ") + err_buf);
            }
            session->using_gnome_mutter = true;
            session->info.native_handle = "pipewire-node-" + std::to_string(pw_node_id);
            session->info.state = DisplayState::Running;
            session->info.status_message = "GNOME Mutter 3rd Monitor active (PipeWire node " +
                                           std::to_string(pw_node_id) +
                                           ") — visible in GNOME Settings -> Displays & live in Viewer";

            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->displays.find(config.id) != state_->displays.end()) {
                session->teardown_compositor();
                return Result<DisplayInfo>::err("Virtual display already exists: " + config.id);
            }
            state_->displays.emplace(config.id, session);
            return Result<DisplayInfo>::ok(session->info);
        }

        // 2. Hyprland: hyprctl output create headless
        if (std::getenv("HYPRLAND_INSTANCE_SIGNATURE") && find_executable_in_path("hyprctl")) {
            const std::string out_name = "VMONI-" + std::to_string(seq);
            const std::string create_cmd = "hyprctl output create headless " + out_name + " >/dev/null 2>&1";
            if (std::system(create_cmd.c_str()) == 0) {
                std::ostringstream mode_cmd;
                mode_cmd << "hyprctl keyword monitor " << out_name << "," << config.resolution.width << "x"
                         << config.resolution.height << "@" << config.resolution.refresh_hz << ",auto,"
                         << config.resolution.scale << " >/dev/null 2>&1";
                [[maybe_unused]] int mrc = std::system(mode_cmd.str().c_str());

                session->using_hyprland = true;
                session->hyprland_output_name = out_name;
                session->info.native_handle = out_name;
                session->info.state = DisplayState::Running;
                session->info.status_message = "Hyprland headless output active (" + out_name + ")";

                std::lock_guard<std::mutex> lock(state_->mutex);
                state_->displays.emplace(config.id, session);
                return Result<DisplayInfo>::ok(session->info);
            }
        }

        // 3. Sway: swaymsg create_output
        if (std::getenv("SWAYSOCK") && find_executable_in_path("swaymsg")) {
            if (std::system("swaymsg create_output >/dev/null 2>&1") == 0) {
                session->info.native_handle = "HEADLESS-" + std::to_string(seq);
                session->info.state = DisplayState::Running;
                session->info.status_message = "Sway headless output created";

                std::lock_guard<std::mutex> lock(state_->mutex);
                state_->displays.emplace(config.id, session);
                return Result<DisplayInfo>::ok(session->info);
            }
        }

        // 4. Universal fallback: VKMS ConfigFS (for KDE/X11/generic DRM compositors)
        const std::string dev_name = sanitize_socket_component(config.id) + "_" + std::to_string(seq);
        auto vkms_res = vkms::create_vkms_device(dev_name);
        if (!vkms_res.is_ok()) {
            return Result<DisplayInfo>::err(vkms_res.error());
        }
        session->using_vkms = true;
        session->vkms_device_name = dev_name;
        session->info.native_handle = vkms_res.value();
        session->info.state = DisplayState::Running;
        session->info.status_message = "OS Extended Monitor active via VKMS (" + vkms_res.value() +
                                       ") — check your DE/WM Display Settings to position as 3rd monitor";

        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->displays.find(config.id) != state_->displays.end()) {
            session->teardown_compositor();
            return Result<DisplayInfo>::err("Virtual display already exists: " + config.id);
        }
        state_->displays.emplace(config.id, session);
        return Result<DisplayInfo>::ok(session->info);
    }

    const uint64_t seq = state_->socket_seq.fetch_add(1, std::memory_order_relaxed);
    const std::string desired_socket =
        "vmoni-" + std::to_string(::getpid()) + "-" + sanitize_socket_component(config.id) + "-" + std::to_string(seq);

    const char *xdg_runtime = std::getenv("XDG_RUNTIME_DIR");
    const bool runtime_writable = (xdg_runtime && *xdg_runtime && ::access(xdg_runtime, W_OK | X_OK) == 0);

#if defined(VMONI_HAS_WLROOTS)
    if (runtime_writable) {
        auto on_wlr_frame = [](void *ud, const uint8_t *rgba_data, uint32_t w, uint32_t h, uint32_t stride,
                               bool has_clients) {
            auto *sess = static_cast<VirtualDisplaySession *>(ud);
            if (!sess || !rgba_data || w == 0 || h == 0) {
                return;
            }
            sess->has_client_windows.store(has_clients, std::memory_order_release);
            if (!has_clients) {
                return;
            }
            CapturedFrame frame;
            frame.width = w;
            frame.height = h;
            frame.stride = stride;
            frame.timestamp_ns = steady_now_ns();
            frame.handle_type = GpuHandleType::CpuRGBA;
            frame.dma_buf_fd = -1;
            const size_t bytes = static_cast<size_t>(stride) * static_cast<size_t>(h);
            frame.cpu_rgba.assign(rgba_data, rgba_data + bytes);

            std::lock_guard<std::mutex> mlock(sess->mailbox_mutex);
            frame.frame_index = ++sess->frame_counter;
            sess->mailbox_frame = std::move(frame);
        };

        char actual_socket[128] = {};
        char actual_xwayland[64] = {};
        char err_buf[256] = {};
        session->wlr_session = vmoni_wlr_create(
            desired_socket.c_str(), config.preferred_gpu_id.empty() ? nullptr : config.preferred_gpu_id.c_str(),
            config.resolution.width, config.resolution.height, config.resolution.refresh_hz, config.resolution.scale,
            on_wlr_frame, session.get(), actual_socket, sizeof(actual_socket), actual_xwayland, sizeof(actual_xwayland),
            err_buf, sizeof(err_buf));
        if (session->wlr_session) {
            session->wayland_socket = actual_socket;
            session->wayland_socket_path = (std::filesystem::path(xdg_runtime) / actual_socket).string();
            session->xwayland_display = actual_xwayland;
            session->using_wayland_server = true;
            session->using_wlroots = true;
        }
    }
#endif

#if defined(VMONI_HAS_WAYLAND)
    if (!session->using_wlroots && runtime_writable) {
        session->wl_display_handle = wl_display_create();
        if (session->wl_display_handle) {
            if (wl_display_add_socket(session->wl_display_handle, desired_socket.c_str()) == 0) {
                session->wayland_socket = desired_socket;
                session->wayland_socket_path = (std::filesystem::path(xdg_runtime) / desired_socket).string();
                session->using_wayland_server = true;
            } else if (const char *auto_sock = wl_display_add_socket_auto(session->wl_display_handle)) {
                session->wayland_socket = auto_sock;
                session->wayland_socket_path = (std::filesystem::path(xdg_runtime) / auto_sock).string();
                session->using_wayland_server = true;
            } else {
                wl_display_destroy(session->wl_display_handle);
                session->wl_display_handle = nullptr;
            }
        }
    }

    if (session->wl_display_handle) {
        struct wl_display *dpy = session->wl_display_handle;
        session->event_loop_thread = std::thread([session_ptr = session.get(), dpy]() {
            struct wl_event_loop *loop = wl_display_get_event_loop(dpy);
            while (!session_ptr->loop_stop.load(std::memory_order_acquire)) {
                wl_event_loop_dispatch(loop, 16);
                wl_display_flush_clients(dpy);
            }
        });
    }
#else
    (void)runtime_writable;
#endif

    if (session->wayland_socket.empty()) {
        session->wayland_socket = desired_socket;
    }

    session->info.native_handle = session->wayland_socket;
    session->info.state = DisplayState::Running;
    if (session->using_wlroots) {
        session->info.status_message =
            "wlroots active (WAYLAND_DISPLAY=" + session->wayland_socket +
            (session->xwayland_display.empty() ? ")" : ", DISPLAY=" + session->xwayland_display + ")");
    } else if (session->using_wayland_server) {
        session->info.status_message = "Wayland server socket active (WAYLAND_DISPLAY=" + session->wayland_socket + ")";
    } else {
        session->info.status_message = "Headless virtual display fallback (socket=" + session->wayland_socket + ")";
    }

    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->displays.find(config.id) != state_->displays.end()) {
            // Race with another create_display for the same ID
            session->teardown_compositor();
            return Result<DisplayInfo>::err("Virtual display already exists: " + config.id);
        }
        if (config.temporary_primary) {
            for (auto &[other_id, other_session] : state_->displays) {
                other_session->info.config.temporary_primary = false;
            }
        }
        state_->displays.emplace(config.id, session);
    }

    return Result<DisplayInfo>::ok(session->info);
}

Result<DisplayInfo> LinuxVirtualDisplay::update_resolution(const DisplayId &id, const Resolution &res) {
    if (res.width == 0 || res.height == 0 || res.refresh_hz == 0) {
        return Result<DisplayInfo>::err("Resolution width, height, and refresh_hz must be positive");
    }

    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<DisplayInfo>::err("Virtual display not found: " + id);
    }

    auto &session = it->second;
    session->info.config.resolution = res;
    if (session->wlr_session) {
        vmoni_wlr_resize(session->wlr_session, res.width, res.height, res.refresh_hz, res.scale);
    }
    {
        std::lock_guard<std::mutex> mlock(session->mailbox_mutex);
        if (session->mailbox_frame.has_value()) {
            close_dma_buf_if_valid(*session->mailbox_frame);
            session->mailbox_frame.reset();
        }
    }
    return Result<DisplayInfo>::ok(session->info);
}

Result<void> LinuxVirtualDisplay::destroy_display(const DisplayId &id) {
    std::shared_ptr<VirtualDisplaySession> session;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto it = state_->displays.find(id);
        if (it == state_->displays.end()) {
            return Result<void>::err("Virtual display not found: " + id);
        }
        session = std::move(it->second);
        state_->displays.erase(it);
    }

    if (session) {
        session->teardown_compositor();
    }
    return Result<void>::ok();
}

Result<void> LinuxVirtualDisplay::destroy_all_displays() {
    state_->cleanup_all();
    return Result<void>::ok();
}

std::vector<DisplayInfo> LinuxVirtualDisplay::list_displays() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::vector<DisplayInfo> out;
    out.reserve(state_->displays.size());
    for (const auto &[id, session] : state_->displays) {
        out.push_back(session->info);
    }
    return out;
}

Result<void> LinuxVirtualDisplay::set_temporary_primary(const DisplayId &id, bool enable) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Virtual display not found: " + id);
    }

    if (enable) {
        for (auto &[other_id, other_session] : state_->displays) {
            other_session->info.config.temporary_primary = (other_id == id);
        }
    } else {
        it->second->info.config.temporary_primary = false;
    }
    return Result<void>::ok();
}

// ============================================================================
// LinuxFrameCapture
// ============================================================================

LinuxFrameCapture::LinuxFrameCapture(std::shared_ptr<LinuxBackendState> state) : state_(std::move(state)) {}

Result<void> LinuxFrameCapture::start(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Cannot start capture; display not found: " + id);
    }
    it->second->capture_active = true;
    return Result<void>::ok();
}

Result<void> LinuxFrameCapture::stop(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Cannot stop capture; display not found: " + id);
    }
    it->second->capture_active = false;
    {
        std::lock_guard<std::mutex> mlock(it->second->mailbox_mutex);
        if (it->second->mailbox_frame.has_value()) {
            close_dma_buf_if_valid(*it->second->mailbox_frame);
            it->second->mailbox_frame.reset();
        }
    }
    return Result<void>::ok();
}

std::optional<CapturedFrame> LinuxFrameCapture::acquire_latest_frame(const DisplayId &id) {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t frame_index = 0;
    float cursor_x = 0.5f;
    float cursor_y = 0.5f;
    uint8_t buttons_mask = 0;
    bool key_pressed = false;
    uint64_t input_events = 0;

    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto it = state_->displays.find(id);
        if (it == state_->displays.end() || !it->second->capture_active) {
            return std::nullopt;
        }
        auto &session = it->second;

        // Mailbox: if a real wlroots client frame was pushed, deliver the latest one immediately.
        {
            std::lock_guard<std::mutex> mlock(session->mailbox_mutex);
            if (session->mailbox_frame.has_value()) {
                CapturedFrame ready = std::move(*session->mailbox_frame);
                session->mailbox_frame.reset();
                return ready;
            }
        }
        // When real Wayland client windows are mapped, avoid flickering back to the test pattern
        // between compositor commits; ViewerWindow retains the last rendered texture.
        if (session->has_client_windows.load(std::memory_order_acquire)) {
            return std::nullopt;
        }

        width = session->info.config.resolution.width;
        height = session->info.config.resolution.height;
        frame_index = ++session->frame_counter;
        cursor_x = session->cursor_norm_x;
        cursor_y = session->cursor_norm_y;
        buttons_mask = session->mouse_buttons_mask;
        key_pressed = session->last_key_pressed;
        input_events = session->input_event_count;
    }

    if (width == 0 || height == 0) {
        return std::nullopt;
    }

    // Fast live CPU RGBA composited status/test frame so the interactive viewer renders immediately
    // at 60-120+ FPS even when no Wayland client has committed a DMA-BUF buffer yet.
    CapturedFrame frame;
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.frame_index = frame_index;
    frame.timestamp_ns = steady_now_ns();
    frame.handle_type = GpuHandleType::CpuRGBA;
    frame.dma_buf_fd = -1;
    frame.cpu_rgba.resize(static_cast<size_t>(frame.stride) * height);

    auto *pixels = reinterpret_cast<uint32_t *>(frame.cpu_rgba.data());

    // 1. Fast per-row dark slate gradient + subtle 64px grid
    const uint32_t grid_color = pack_rgba(38, 46, 62, 255);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t r = static_cast<uint8_t>(18 + (y * 16) / height);
        const uint8_t g = static_cast<uint8_t>(22 + (y * 22) / height);
        const uint8_t b = static_cast<uint8_t>(34 + (y * 34) / height);
        const uint32_t row_color = (y % 64 == 0) ? grid_color : pack_rgba(r, g, b, 255);
        uint32_t *row = pixels + static_cast<size_t>(y) * width;
        std::fill_n(row, width, row_color);
        if (y % 64 != 0) {
            for (uint32_t x = 0; x < width; x += 64) {
                row[x] = grid_color;
            }
        }
    }

    // 2. Animated motion bar at the top (visualizes live 60-120+ FPS refresh)
    const int bar_w = std::max(48, static_cast<int>(width / 8));
    const int bar_h = std::max(6, static_cast<int>(height / 90));
    const int travel = std::max(1, static_cast<int>(width) - bar_w);
    const int bar_x = static_cast<int>((frame_index * 12) % static_cast<uint64_t>(travel));
    draw_filled_rect(pixels, width, height, 0, 0, static_cast<int>(width), bar_h, pack_rgba(28, 36, 52, 255));
    draw_filled_rect(pixels, width, height, bar_x, 0, bar_x + bar_w, bar_h, pack_rgba(56, 189, 248, 255));

    // 3. Border accent (turns emerald when a key is pressed)
    const uint32_t border_color = key_pressed ? pack_rgba(52, 211, 153, 255) : pack_rgba(71, 85, 105, 255);
    draw_filled_rect(pixels, width, height, 0, static_cast<int>(height) - 3, static_cast<int>(width),
                     static_cast<int>(height), border_color);
    draw_filled_rect(pixels, width, height, 0, 0, 3, static_cast<int>(height), border_color);
    draw_filled_rect(pixels, width, height, static_cast<int>(width) - 3, 0, static_cast<int>(width),
                     static_cast<int>(height), border_color);

    // 4. Interactive cursor crosshair (reflects IInputInjector MouseMove / MouseButton events)
    const int cx = std::clamp(static_cast<int>(std::lround(cursor_x * static_cast<float>(width - 1))), 0,
                              static_cast<int>(width - 1));
    const int cy = std::clamp(static_cast<int>(std::lround(cursor_y * static_cast<float>(height - 1))), 0,
                              static_cast<int>(height - 1));
    const uint32_t cursor_color = (buttons_mask != 0) ? pack_rgba(251, 146, 60, 255) : pack_rgba(248, 250, 252, 255);
    draw_filled_rect(pixels, width, height, cx - 14, cy - 1, cx + 15, cy + 2, cursor_color);
    draw_filled_rect(pixels, width, height, cx - 1, cy - 14, cx + 2, cy + 15, cursor_color);
    if (buttons_mask != 0) {
        draw_filled_rect(pixels, width, height, cx - 6, cy - 6, cx + 7, cy + 7, pack_rgba(249, 115, 22, 255));
    }

    // 5. Input activity indicator pulse at bottom-left
    if (input_events > 0) {
        const int pulse_w = static_cast<int>(std::min<uint64_t>(width / 4, 16 + (input_events % 64) * 4));
        draw_filled_rect(pixels, width, height, 12, static_cast<int>(height) - 14, 12 + pulse_w,
                         static_cast<int>(height) - 8, pack_rgba(129, 140, 248, 255));
    }

    return frame;
}

// ============================================================================
// LinuxInputInjector
// ============================================================================

LinuxInputInjector::LinuxInputInjector(std::shared_ptr<LinuxBackendState> state) : state_(std::move(state)) {}

Result<void> LinuxInputInjector::send_input(const DisplayId &id, const InputEvent &event) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Cannot inject input; display not found: " + id);
    }

    auto &session = it->second;
    if (session->info.state != DisplayState::Running) {
        return Result<void>::err("Cannot inject input; display is not running: " + id);
    }

    const uint32_t width = std::max<uint32_t>(1, session->info.config.resolution.width);
    const uint32_t height = std::max<uint32_t>(1, session->info.config.resolution.height);
    const uint32_t now_ms = steady_now_ms();
    (void)now_ms;

    std::visit(
        [&](const auto &ev) {
            using T = std::decay_t<decltype(ev)>;
            if constexpr (std::is_same_v<T, MouseMoveEvent>) {
                if (ev.relative_mode) {
                    session->cursor_norm_x =
                        std::clamp(session->cursor_norm_x + ev.rel_dx / static_cast<float>(width), 0.0f, 1.0f);
                    session->cursor_norm_y =
                        std::clamp(session->cursor_norm_y + ev.rel_dy / static_cast<float>(height), 0.0f, 1.0f);
                } else {
                    session->cursor_norm_x = std::clamp(ev.norm_x, 0.0f, 1.0f);
                    session->cursor_norm_y = std::clamp(ev.norm_y, 0.0f, 1.0f);
                }
                if (session->wlr_session) {
                    const double sx = static_cast<double>(session->cursor_norm_x) * width;
                    const double sy = static_cast<double>(session->cursor_norm_y) * height;
                    vmoni_wlr_send_mouse_move(session->wlr_session, sx, sy);
                } else if (session->gnome_session && (ev.relative_mode || session->mouse_buttons_mask != 0)) {
                    // On GNOME Extended Monitor, only inject motion when dragging or in Pointer Lock
                    // so hovering over the Viewer window doesn't steal the physical system cursor.
                    const double sx = static_cast<double>(session->cursor_norm_x) * width;
                    const double sy = static_cast<double>(session->cursor_norm_y) * height;
                    vmoni_gnome_send_mouse_move(session->gnome_session, sx, sy);
                }
            } else if constexpr (std::is_same_v<T, MouseButtonEvent>) {
                session->cursor_norm_x = std::clamp(ev.norm_x, 0.0f, 1.0f);
                session->cursor_norm_y = std::clamp(ev.norm_y, 0.0f, 1.0f);
                const uint8_t bit = static_cast<uint8_t>(1u << std::min<uint8_t>(ev.button, 7));
                if (ev.pressed) {
                    session->mouse_buttons_mask |= bit;
                } else {
                    session->mouse_buttons_mask &= static_cast<uint8_t>(~bit);
                }
                if (session->wlr_session || session->gnome_session) {
                    uint32_t linux_btn = kBtnLeft;
                    if (ev.button == 2) {
                        linux_btn = kBtnMiddle;
                    } else if (ev.button == 3) {
                        linux_btn = kBtnRight;
                    }
                    const double sx = static_cast<double>(session->cursor_norm_x) * width;
                    const double sy = static_cast<double>(session->cursor_norm_y) * height;
                    if (session->wlr_session) {
                        vmoni_wlr_send_mouse_move(session->wlr_session, sx, sy);
                        vmoni_wlr_send_mouse_button(session->wlr_session, linux_btn, ev.pressed);
                    } else {
                        vmoni_gnome_send_mouse_move(session->gnome_session, sx, sy);
                        vmoni_gnome_send_mouse_button(session->gnome_session, linux_btn, ev.pressed);
                    }
                }
            } else if constexpr (std::is_same_v<T, MouseWheelEvent>) {
                session->wheel_accum_y += ev.dy;
                if (session->wlr_session) {
                    vmoni_wlr_send_mouse_wheel(session->wlr_session, ev.dx, ev.dy);
                } else if (session->gnome_session) {
                    vmoni_gnome_send_mouse_wheel(session->gnome_session, ev.dx, ev.dy);
                }
            } else if constexpr (std::is_same_v<T, KeyEvent>) {
                session->last_key_scancode = ev.scancode;
                session->last_key_pressed = ev.pressed;
                if (session->wlr_session) {
                    vmoni_wlr_send_key(session->wlr_session, ev.scancode, ev.pressed);
                } else if (session->gnome_session) {
                    vmoni_gnome_send_key(session->gnome_session, ev.scancode, ev.pressed);
                }
            }
        },
        event);

    if (session->input_queue.size() >= kMaxInputQueueSize) {
        session->input_queue.pop_front();
    }
    session->input_queue.push_back(event);
    ++session->input_event_count;

    return Result<void>::ok();
}

// ============================================================================
// LinuxAppLauncher
// ============================================================================

LinuxAppLauncher::LinuxAppLauncher(std::shared_ptr<LinuxBackendState> state) : state_(std::move(state)) {}

LinuxAppLauncher::~LinuxAppLauncher() = default;

Result<LaunchedProcess> LinuxAppLauncher::launch(const LaunchRequest &request) {
    if (request.executable.empty()) {
        return Result<LaunchedProcess>::err("Launch executable path must not be empty");
    }

    std::string target_wayland_socket;
    std::string target_xwayland_display;
    if (!request.target_display.empty()) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto it = state_->displays.find(request.target_display);
        if (it == state_->displays.end()) {
            return Result<LaunchedProcess>::err("Target virtual display not found: " + request.target_display);
        }
        target_wayland_socket = it->second->wayland_socket;
        target_xwayland_display = it->second->xwayland_display;
    }

    int err_pipe[2] = {-1, -1};
    if (::pipe(err_pipe) != 0) {
        return Result<LaunchedProcess>::err(std::string("Failed to create exec pipe: ") + std::strerror(errno));
    }
    ::fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);

    // Prepare argv before fork() so child only calls async-signal-safe functions.
    std::vector<std::string> arg_storage;
    arg_storage.reserve(1 + request.args.size());
    arg_storage.push_back(request.executable);
    for (const auto &arg : request.args) {
        arg_storage.push_back(arg);
    }

    std::vector<char *> argv;
    argv.reserve(arg_storage.size() + 1);
    for (auto &s : arg_storage) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);

    // Resolve preferred GPU info before fork() so child only touches precomputed strings.
    std::optional<GpuDeviceInfo> chosen_gpu;
    std::string mesa_vk_select;
    std::string dri_prime_idx;
    if (!request.preferred_gpu_id.empty()) {
        const auto all_gpus = enumerate_linux_gpus();
        for (size_t i = 0; i < all_gpus.size(); ++i) {
            if (all_gpus[i].id == request.preferred_gpu_id) {
                chosen_gpu = all_gpus[i];
                dri_prime_idx = std::to_string(i);
                if (!all_gpus[i].vendor_id.empty() && !all_gpus[i].device_id.empty()) {
                    mesa_vk_select =
                        strip_hex_prefix(all_gpus[i].vendor_id) + ":" + strip_hex_prefix(all_gpus[i].device_id) + "!";
                }
                break;
            }
        }
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        const int saved_errno = errno;
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        return Result<LaunchedProcess>::err(std::string("fork() failed: ") + std::strerror(saved_errno));
    }

    if (pid == 0) {
        // Child process
        ::close(err_pipe[0]);
        ::setsid();

        if (!target_wayland_socket.empty()) {
            ::setenv("WAYLAND_DISPLAY", target_wayland_socket.c_str(), 1);
            ::setenv("GDK_BACKEND", "wayland,x11", 1);
            ::setenv("QT_QPA_PLATFORM", "wayland;xcb", 1);
            ::setenv("SDL_VIDEODRIVER", target_xwayland_display.empty() ? "wayland" : "wayland,x11", 1);
            ::setenv("MOZ_ENABLE_WAYLAND", "1", 1);
            ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "wayland", 1);
        }
        if (!target_xwayland_display.empty()) {
            ::setenv("DISPLAY", target_xwayland_display.c_str(), 1);
        } else if (!target_wayland_socket.empty()) {
            // Prevent apps from escaping to the host X11 display when no XWayland is attached
            ::unsetenv("DISPLAY");
        }

        if (chosen_gpu.has_value()) {
            if (chosen_gpu->vendor_id == "0x10de" || chosen_gpu->driver == "nvidia") {
                ::setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 1);
                ::setenv("__NV_PRIME_RENDER_OFFLOAD_PROVIDER", "NVIDIA-G0", 1);
                ::setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 1);
                ::setenv("__VK_LAYER_NV_optimus", "NVIDIA_only", 1);
                ::unsetenv("DRI_PRIME");
                ::unsetenv("MESA_VK_DEVICE_SELECT");
            } else {
                ::unsetenv("__NV_PRIME_RENDER_OFFLOAD");
                ::unsetenv("__NV_PRIME_RENDER_OFFLOAD_PROVIDER");
                ::unsetenv("__GLX_VENDOR_LIBRARY_NAME");
                ::unsetenv("__VK_LAYER_NV_optimus");
                if (!dri_prime_idx.empty()) {
                    ::setenv("DRI_PRIME", dri_prime_idx.c_str(), 1);
                }
                if (!mesa_vk_select.empty()) {
                    ::setenv("MESA_VK_DEVICE_SELECT", mesa_vk_select.c_str(), 1);
                }
            }
        }

        if (!request.working_dir.empty()) {
            if (::chdir(request.working_dir.c_str()) != 0) {
                int err = errno;
                [[maybe_unused]] ssize_t ignored = ::write(err_pipe[1], &err, sizeof(err));
                _exit(126);
            }
        }

        ::execvp(argv[0], argv.data());
        int err = errno;
        [[maybe_unused]] ssize_t ignored = ::write(err_pipe[1], &err, sizeof(err));
        _exit(127);
    }

    // Parent process
    ::close(err_pipe[1]);
    int child_errno = 0;
    const ssize_t nread = ::read(err_pipe[0], &child_errno, sizeof(child_errno));
    ::close(err_pipe[0]);

    if (nread == static_cast<ssize_t>(sizeof(child_errno))) {
        int status = 0;
        ::waitpid(pid, &status, 0);
        return Result<LaunchedProcess>::err("Failed to execute '" + request.executable +
                                            "': " + std::strerror(child_errno));
    }

    LaunchedProcess proc;
    proc.pid = static_cast<uint64_t>(pid);
    proc.target_display = request.target_display;
    proc.executable = request.executable;
    proc.running = true;

    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->processes[proc.pid] = proc;
    }

    return Result<LaunchedProcess>::ok(std::move(proc));
}

bool LinuxAppLauncher::is_running(uint64_t pid) const {
    if (pid == 0) {
        return false;
    }

    const pid_t p = static_cast<pid_t>(pid);
    int status = 0;
    const pid_t w = ::waitpid(p, &status, WNOHANG);
    if (w == 0) {
        return true;
    }
    if (w == p) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto it = state_->processes.find(pid);
        if (it != state_->processes.end()) {
            it->second.running = false;
        }
        return false;
    }

    // ECHILD: not our direct child or already reaped; probe with signal 0
    if (errno == ECHILD) {
        const bool alive = (::kill(p, 0) == 0 || errno == EPERM);
        if (!alive) {
            std::lock_guard<std::mutex> lock(state_->mutex);
            auto it = state_->processes.find(pid);
            if (it != state_->processes.end()) {
                it->second.running = false;
            }
        }
        return alive;
    }

    return false;
}

Result<void> LinuxAppLauncher::terminate(uint64_t pid) {
    if (pid == 0) {
        return Result<void>::err("Invalid PID 0");
    }

    const bool ok = terminate_pid_impl(static_cast<pid_t>(pid));
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto it = state_->processes.find(pid);
        if (it != state_->processes.end()) {
            it->second.running = false;
            state_->processes.erase(it);
        }
    }

    if (!ok) {
        return Result<void>::err("Failed to terminate process PID " + std::to_string(pid));
    }
    return Result<void>::ok();
}

namespace {

std::string quote_desktop_exec_arg(std::string_view arg) {
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"' || c == '\\' || c == '$' || c == '`') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

std::string resolve_linux_self_exe(const std::string &fallback_exe) {
    std::error_code ec;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !self.empty()) {
        return self.string();
    }
    return fallback_exe;
}

} // namespace

LinuxStartupManager::LinuxStartupManager(std::filesystem::path desktop_file_override)
    : desktop_file_override_(std::move(desktop_file_override)) {}

std::filesystem::path LinuxStartupManager::startup_entry_path() const {
    if (!desktop_file_override_.empty()) {
        return desktop_file_override_;
    }
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "autostart" / "v-moni.desktop";
    }
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".config" / "autostart" / "v-moni.desktop";
    }
    return {};
}

bool LinuxStartupManager::is_supported() const { return !startup_entry_path().empty(); }

bool LinuxStartupManager::is_enabled() const {
    const auto path = startup_entry_path();
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return false;
    }

    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return false;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (line == "Hidden=true" || line == "X-GNOME-Autostart-enabled=false") {
            return false;
        }
    }
    return true;
}

Result<void> LinuxStartupManager::set_enabled(bool enable, const std::string &executable_path,
                                              const std::vector<std::string> &args) {
    const auto path = startup_entry_path();
    if (path.empty()) {
        return Result<void>::err("Cannot determine XDG autostart directory (HOME / XDG_CONFIG_HOME unset)");
    }

    if (!enable) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            std::filesystem::remove(path, ec);
            if (ec) {
                return Result<void>::err("Failed to remove autostart entry: " + ec.message());
            }
        }
        return Result<void>::ok();
    }

    const std::string resolved_exe = resolve_linux_self_exe(executable_path);
    if (resolved_exe.empty()) {
        return Result<void>::err("Cannot resolve v-moni executable path for startup registration");
    }

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return Result<void>::err("Failed to create autostart directory: " + ec.message());
    }

    std::string exec_cmd = quote_desktop_exec_arg(resolved_exe);
    for (const auto &arg : args) {
        exec_cmd.push_back(' ');
        exec_cmd += quote_desktop_exec_arg(arg);
    }

    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        return Result<void>::err("Failed to write autostart desktop entry: " + path.string());
    }

    ofs << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Version=1.0\n"
        << "Name=v-moni\n"
        << "Comment=Cross-platform GPU-accelerated virtual monitor manager\n"
        << "Exec=" << exec_cmd << "\n"
        << "Terminal=false\n"
        << "Categories=Utility;System;\n"
        << "X-GNOME-Autostart-enabled=true\n";

    if (!ofs.good()) {
        return Result<void>::err("Failed while writing autostart desktop entry: " + path.string());
    }

    return Result<void>::ok();
}

} // namespace vmoni::linux_backend

namespace vmoni {

PlatformBackend create_platform_backend() {
    auto shared_state = std::make_shared<linux_backend::LinuxBackendState>();
    PlatformBackend backend;
    backend.display = std::make_unique<linux_backend::LinuxVirtualDisplay>(shared_state);
    backend.capture = std::make_unique<linux_backend::LinuxFrameCapture>(shared_state);
    backend.input = std::make_unique<linux_backend::LinuxInputInjector>(shared_state);
    backend.launcher = std::make_unique<linux_backend::LinuxAppLauncher>(shared_state);
    backend.startup = std::make_unique<linux_backend::LinuxStartupManager>();
    return backend;
}

} // namespace vmoni
