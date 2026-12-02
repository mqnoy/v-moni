#pragma once

#include "core/result.hpp"
#include "platform/interfaces.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace vmoni {

class DisplayManager {
  public:
    static constexpr uint32_t kDefaultMaxDisplays = 4;

    explicit DisplayManager(PlatformBackend backend, uint32_t max_displays = kDefaultMaxDisplays);
    ~DisplayManager();

    DisplayManager(const DisplayManager &) = delete;
    DisplayManager &operator=(const DisplayManager &) = delete;
    DisplayManager(DisplayManager &&) = delete;
    DisplayManager &operator=(DisplayManager &&) = delete;

    [[nodiscard]] std::string backend_name() const;
    [[nodiscard]] std::vector<PreflightCheck> run_preflight();

    [[nodiscard]] uint32_t max_displays() const noexcept;
    void set_max_displays(uint32_t max_displays) noexcept;

    [[nodiscard]] Result<DisplayInfo> create_display(DisplayConfig config);
    [[nodiscard]] Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &resolution);
    [[nodiscard]] Result<void> destroy_display(const DisplayId &id);

    [[nodiscard]] std::vector<DisplayInfo> list_displays() const;
    [[nodiscard]] std::optional<DisplayInfo> find_display(const DisplayId &id) const;
    [[nodiscard]] size_t active_display_count() const noexcept;

    [[nodiscard]] Result<void> set_temporary_primary(const DisplayId &id, bool enable);
    [[nodiscard]] bool is_temporary_primary(const DisplayId &id) const;

    [[nodiscard]] std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id);
    [[nodiscard]] Result<void> send_input(const DisplayId &id, const InputEvent &event);

    [[nodiscard]] Result<LaunchedProcess> launch_app(const LaunchRequest &request);
    std::vector<uint64_t> poll_launched_apps();
    [[nodiscard]] Result<void> terminate_app(uint64_t pid);
    [[nodiscard]] std::vector<LaunchedProcess> active_processes() const;

    Result<void> reset_all();

  private:
    struct TrackedProcess {
        LaunchedProcess process;
        bool owns_temporary_primary = false;
    };

    DisplayId generate_display_id();
    void maybe_revert_temporary_primary(const DisplayId &id);

    PlatformBackend backend_;
    uint32_t max_displays_ = kDefaultMaxDisplays;
    uint64_t next_display_seq_ = 1;

    std::unordered_map<DisplayId, DisplayInfo> displays_;
    std::unordered_set<DisplayId> temp_primary_displays_;
    std::vector<TrackedProcess> tracked_processes_;
};

} // namespace vmoni
