#pragma once

#ifdef __APPLE__

#include "platform/interfaces.hpp"

#include <CoreGraphics/CoreGraphics.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace vmoni::macos {

struct MacOSDisplayRecord {
    DisplayInfo info;
    CGDirectDisplayID display_id = kCGNullDirectDisplay;
    void *virtual_display_obj = nullptr; // Retained CGVirtualDisplay*
    uint32_t serial_number = 0;
};

struct MacOSSharedState {
    mutable std::mutex mutex;
    std::unordered_map<DisplayId, MacOSDisplayRecord> displays;
    std::optional<CGDirectDisplayID> saved_primary_display;
    std::optional<DisplayId> temporary_primary_id;
    uint32_t next_serial = 1;

    std::optional<CGDirectDisplayID> get_cg_display_id(const DisplayId &id) const;
    std::optional<CGRect> get_display_bounds(const DisplayId &id) const;
};

class MacOSVirtualDisplay final : public IVirtualDisplay {
  public:
    explicit MacOSVirtualDisplay(std::shared_ptr<MacOSSharedState> state);
    ~MacOSVirtualDisplay() override;

    MacOSVirtualDisplay(const MacOSVirtualDisplay &) = delete;
    MacOSVirtualDisplay &operator=(const MacOSVirtualDisplay &) = delete;

    [[nodiscard]] std::string backend_name() const override;
    [[nodiscard]] std::vector<PreflightCheck> run_preflight() override;
    Result<DisplayInfo> create_display(const DisplayConfig &config) override;
    Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &res) override;
    Result<void> destroy_display(const DisplayId &id) override;
    Result<void> destroy_all_displays() override;
    [[nodiscard]] std::vector<DisplayInfo> list_displays() const override;
    Result<void> set_temporary_primary(const DisplayId &id, bool enable) override;

  private:
    Result<void> restore_primary_display_locked();

    std::shared_ptr<MacOSSharedState> state_;
};

struct MacOSCaptureSession;

class MacOSFrameCapture final : public IFrameCapture {
  public:
    explicit MacOSFrameCapture(std::shared_ptr<MacOSSharedState> state);
    ~MacOSFrameCapture() override;

    MacOSFrameCapture(const MacOSFrameCapture &) = delete;
    MacOSFrameCapture &operator=(const MacOSFrameCapture &) = delete;

    Result<void> start(const DisplayId &id) override;
    Result<void> stop(const DisplayId &id) override;
    [[nodiscard]] std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id) override;

  private:
    std::shared_ptr<MacOSSharedState> state_;
    std::mutex sessions_mutex_;
    std::unordered_map<DisplayId, std::shared_ptr<MacOSCaptureSession>> sessions_;
};

class MacOSInputInjector final : public IInputInjector {
  public:
    explicit MacOSInputInjector(std::shared_ptr<MacOSSharedState> state);
    ~MacOSInputInjector() override = default;

    Result<void> send_input(const DisplayId &id, const InputEvent &event) override;

  private:
    std::shared_ptr<MacOSSharedState> state_;
    std::mutex cursor_mutex_;
    CGPoint last_point_{0.0, 0.0};
    bool has_last_point_ = false;
};

class MacOSAppLauncher final : public IAppLauncher {
  public:
    MacOSAppLauncher(std::shared_ptr<MacOSSharedState> state, IVirtualDisplay *display_backend);
    ~MacOSAppLauncher() override = default;

    Result<LaunchedProcess> launch(const LaunchRequest &request) override;
    [[nodiscard]] bool is_running(uint64_t pid) const override;
    Result<void> terminate(uint64_t pid) override;

  private:
    static void place_app_windows_on_display(pid_t pid, CGRect target_bounds);

    std::shared_ptr<MacOSSharedState> state_;
    IVirtualDisplay *display_backend_ = nullptr;
    mutable std::mutex proc_mutex_;
    std::unordered_map<uint64_t, DisplayId> temp_primary_by_pid_;
};

class MacOSStartupManager final : public IStartupManager {
  public:
    MacOSStartupManager() = default;
    ~MacOSStartupManager() override = default;

    [[nodiscard]] bool is_supported() const override;
    [[nodiscard]] bool is_enabled() const override;
    Result<void> set_enabled(bool enable, const std::string &executable_path,
                             const std::vector<std::string> &args = {}) override;
    [[nodiscard]] std::filesystem::path startup_entry_path() const override;
};

} // namespace vmoni::macos

#endif // __APPLE__
