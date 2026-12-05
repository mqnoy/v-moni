#pragma once

#include "platform/interfaces.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vmoni::linux_backend {

struct LinuxBackendState;

class LinuxVirtualDisplay final : public IVirtualDisplay {
  public:
    explicit LinuxVirtualDisplay(std::shared_ptr<LinuxBackendState> state);
    ~LinuxVirtualDisplay() override;

    [[nodiscard]] std::string backend_name() const override;
    [[nodiscard]] std::vector<PreflightCheck> run_preflight() override;
    [[nodiscard]] std::vector<GpuDeviceInfo> list_gpus() const override;
    Result<DisplayInfo> create_display(const DisplayConfig &config) override;
    Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &res) override;
    Result<void> destroy_display(const DisplayId &id) override;
    Result<void> destroy_all_displays() override;
    [[nodiscard]] std::vector<DisplayInfo> list_displays() const override;
    Result<void> set_temporary_primary(const DisplayId &id, bool enable) override;

  private:
    std::shared_ptr<LinuxBackendState> state_;
};

class LinuxFrameCapture final : public IFrameCapture {
  public:
    explicit LinuxFrameCapture(std::shared_ptr<LinuxBackendState> state);
    ~LinuxFrameCapture() override = default;

    Result<void> start(const DisplayId &id) override;
    Result<void> stop(const DisplayId &id) override;
    [[nodiscard]] std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id) override;

  private:
    std::shared_ptr<LinuxBackendState> state_;
};

class LinuxInputInjector final : public IInputInjector {
  public:
    explicit LinuxInputInjector(std::shared_ptr<LinuxBackendState> state);
    ~LinuxInputInjector() override = default;

    Result<void> send_input(const DisplayId &id, const InputEvent &event) override;

  private:
    std::shared_ptr<LinuxBackendState> state_;
};

class LinuxAppLauncher final : public IAppLauncher {
  public:
    explicit LinuxAppLauncher(std::shared_ptr<LinuxBackendState> state);
    ~LinuxAppLauncher() override;

    Result<LaunchedProcess> launch(const LaunchRequest &request) override;
    [[nodiscard]] bool is_running(uint64_t pid) const override;
    Result<void> terminate(uint64_t pid) override;

  private:
    std::shared_ptr<LinuxBackendState> state_;
};

class LinuxStartupManager final : public IStartupManager {
  public:
    explicit LinuxStartupManager(std::filesystem::path desktop_file_override = {});
    ~LinuxStartupManager() override = default;

    [[nodiscard]] bool is_supported() const override;
    [[nodiscard]] bool is_enabled() const override;
    Result<void> set_enabled(bool enable, const std::string &executable_path,
                             const std::vector<std::string> &args = {}) override;
    [[nodiscard]] std::filesystem::path startup_entry_path() const override;

  private:
    std::filesystem::path desktop_file_override_;
};

} // namespace vmoni::linux_backend
