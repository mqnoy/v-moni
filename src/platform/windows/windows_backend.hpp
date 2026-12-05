#pragma once

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "platform/interfaces.hpp"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vmoni::win32 {

struct WindowsMonitorRecord {
    DisplayInfo info;
    std::wstring device_name; // e.g. L"\\\\.\\DISPLAY2"
    HMONITOR hmonitor = nullptr;
    RECT bounds{0, 0, 1920, 1080};
    uint32_t vdd_slot = 0;
    bool using_vdd_driver = false;
    HWND target_hwnd = nullptr;
    DWORD target_pid = 0;
    int32_t cursor_x = 0;
    int32_t cursor_y = 0;
    bool has_cursor = false;
};

struct WindowsSharedState {
    mutable std::mutex mutex;
    std::unordered_map<DisplayId, WindowsMonitorRecord> displays;
    std::optional<std::wstring> saved_primary_device;
    std::optional<DisplayId> temporary_primary_id;
    uint32_t next_vdd_slot = 1;
    HANDLE parsec_vdd_handle = INVALID_HANDLE_VALUE;

    // Refreshes HMONITOR and desktop RECT bounds for a registered display.
    bool refresh_monitor_bounds_locked(WindowsMonitorRecord &rec);
    std::optional<RECT> get_display_bounds(const DisplayId &id);
    std::optional<std::wstring> get_display_device_name(const DisplayId &id);
    std::optional<Resolution> get_display_resolution(const DisplayId &id);
    void set_display_target_window(const DisplayId &id, HWND hwnd, DWORD pid);
    HWND get_display_target_window(const DisplayId &id) const;
    void set_virtual_cursor(const DisplayId &id, int32_t x, int32_t y);
    std::optional<POINT> get_virtual_cursor(const DisplayId &id) const;
};

class WindowsVirtualDisplay final : public IVirtualDisplay {
  public:
    explicit WindowsVirtualDisplay(std::shared_ptr<WindowsSharedState> state);
    ~WindowsVirtualDisplay() override;

    WindowsVirtualDisplay(const WindowsVirtualDisplay &) = delete;
    WindowsVirtualDisplay &operator=(const WindowsVirtualDisplay &) = delete;

    [[nodiscard]] std::string backend_name() const override;
    [[nodiscard]] std::vector<PreflightCheck> run_preflight() override;
    Result<DisplayInfo> create_display(const DisplayConfig &config) override;
    Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &res) override;
    Result<void> destroy_display(const DisplayId &id) override;
    Result<void> destroy_all_displays() override;
    [[nodiscard]] std::vector<DisplayInfo> list_displays() const override;
    Result<void> set_temporary_primary(const DisplayId &id, bool enable) override;

  private:
    bool detect_vdd_driver(std::string &detail_out) const;
    Result<HANDLE> open_parsec_vdd_handle();
    Result<uint32_t> parsec_vdd_add_display();
    Result<void> parsec_vdd_remove_display(uint32_t index);
    Result<void> send_mttvdd_command(const std::wstring &command);
    Result<void> send_vdd_command(const std::string &command_json, std::string *response_out = nullptr);
    Result<void> send_vdd_ioctl(DWORD ioctl_code, const void *in_buf, DWORD in_size);
    Result<void> apply_display_mode(const std::wstring &device_name, const Resolution &res);
    Result<void> restore_primary_display_locked();
    void start_watchdog();
    void stop_watchdog();

    std::shared_ptr<WindowsSharedState> state_;
    std::atomic<bool> watchdog_running_{false};
    std::thread watchdog_thread_;
};

class WindowsFrameCapture final : public IFrameCapture {
  public:
    explicit WindowsFrameCapture(std::shared_ptr<WindowsSharedState> state);
    ~WindowsFrameCapture() override;

    WindowsFrameCapture(const WindowsFrameCapture &) = delete;
    WindowsFrameCapture &operator=(const WindowsFrameCapture &) = delete;

    Result<void> start(const DisplayId &id) override;
    Result<void> stop(const DisplayId &id) override;
    [[nodiscard]] std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id) override;

  private:
    struct CaptureSession {
        DisplayId display_id;
        std::atomic<bool> running{false};
        std::thread worker;
        bool is_isolated_window = false;

        Microsoft::WRL::ComPtr<ID3D11Device> device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication;

        // Latest-frame GPU/CPU mailbox.
        mutable std::mutex mailbox_mutex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> mailbox_texture;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_texture;
        std::vector<uint8_t> cpu_bgra_buffer;
        CapturedFrame latest_frame;
        bool has_frame = false;
        uint64_t frame_counter = 0;
    };

    Result<void> init_dxgi_for_session(CaptureSession &session, const std::wstring &device_name);
    void capture_loop(const std::shared_ptr<CaptureSession> &session);
    void desktop_region_capture_loop(const std::shared_ptr<CaptureSession> &session);
    void isolated_capture_loop(const std::shared_ptr<CaptureSession> &session);

    std::shared_ptr<WindowsSharedState> state_;
    std::mutex sessions_mutex_;
    std::unordered_map<DisplayId, std::shared_ptr<CaptureSession>> sessions_;
};

class WindowsInputInjector final : public IInputInjector {
  public:
    explicit WindowsInputInjector(std::shared_ptr<WindowsSharedState> state);
    ~WindowsInputInjector() override = default;

    Result<void> send_input(const DisplayId &id, const InputEvent &event) override;

  private:
    static void compute_virtual_desktop_coords(const RECT &monitor_bounds, float norm_x, float norm_y, LONG &out_abs_x,
                                               LONG &out_abs_y);

    std::shared_ptr<WindowsSharedState> state_;
};

class WindowsAppLauncher final : public IAppLauncher {
  public:
    WindowsAppLauncher(std::shared_ptr<WindowsSharedState> state, IVirtualDisplay *display_backend);
    ~WindowsAppLauncher() override;

    Result<LaunchedProcess> launch(const LaunchRequest &request) override;
    [[nodiscard]] bool is_running(uint64_t pid) const override;
    Result<void> terminate(uint64_t pid) override;

  private:
    static void place_process_windows_on_monitor(DWORD pid, const RECT &bounds);

    std::shared_ptr<WindowsSharedState> state_;
    IVirtualDisplay *display_backend_ = nullptr;
    mutable std::mutex proc_mutex_;
    std::unordered_map<uint64_t, DisplayId> temp_primary_by_pid_;
};

class WindowsStartupManager final : public IStartupManager {
  public:
    WindowsStartupManager() = default;
    ~WindowsStartupManager() override = default;

    [[nodiscard]] bool is_supported() const override;
    [[nodiscard]] bool is_enabled() const override;
    Result<void> set_enabled(bool enable, const std::string &executable_path,
                             const std::vector<std::string> &args = {}) override;
};

} // namespace vmoni::win32

#endif // _WIN32
