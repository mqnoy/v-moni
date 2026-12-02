#include "core/display_manager.hpp"

#include "core/resolution_validator.hpp"

#include <algorithm>
#include <sstream>

namespace vmoni {

DisplayManager::DisplayManager(PlatformBackend backend, uint32_t max_displays)
    : backend_(std::move(backend)), max_displays_(std::max<uint32_t>(1, max_displays)) {}

DisplayManager::~DisplayManager() {
    if (!displays_.empty() || !tracked_processes_.empty() || !temp_primary_displays_.empty()) {
        (void)reset_all();
    }
}

std::string DisplayManager::backend_name() const {
    if (!backend_.display) {
        return "none";
    }
    return backend_.display->backend_name();
}

std::vector<PreflightCheck> DisplayManager::run_preflight() {
    if (!backend_.display) {
        return {
            PreflightCheck{
                .name = "Platform Backend",
                .passed = false,
                .required = true,
                .message = "No virtual display backend available",
                .action_hint = "Verify platform backend initialization",
            },
        };
    }
    return backend_.display->run_preflight();
}

uint32_t DisplayManager::max_displays() const noexcept { return max_displays_; }

void DisplayManager::set_max_displays(uint32_t max_displays) noexcept {
    max_displays_ = std::max<uint32_t>(1, max_displays);
}

DisplayId DisplayManager::generate_display_id() {
    while (true) {
        std::ostringstream oss;
        oss << "vmoni-" << next_display_seq_++;
        DisplayId candidate = oss.str();
        if (!displays_.contains(candidate)) {
            return candidate;
        }
    }
}

Result<DisplayInfo> DisplayManager::create_display(DisplayConfig config) {
    if (!backend_.display) {
        return Result<DisplayInfo>::err("Virtual display backend is not available");
    }

    if (displays_.size() >= max_displays_) {
        std::ostringstream oss;
        oss << "Maximum virtual display limit reached (" << max_displays_ << ")";
        return Result<DisplayInfo>::err(oss.str());
    }

    if (auto valid = ResolutionValidator::validate(config.resolution); !valid) {
        return Result<DisplayInfo>::err(valid.error());
    }

    if (config.id.empty()) {
        config.id = generate_display_id();
    } else if (displays_.contains(config.id)) {
        return Result<DisplayInfo>::err("Display already exists: " + config.id);
    }

    if (config.name.empty()) {
        config.name = config.id;
    }

    auto created = backend_.display->create_display(config);
    if (!created) {
        return created;
    }

    DisplayInfo info = created.value();
    const DisplayId id = info.config.id.empty() ? config.id : info.config.id;
    info.config.id = id;

    if (backend_.capture) {
        if (auto cap_res = backend_.capture->start(id); !cap_res) {
            (void)backend_.display->destroy_display(id);
            return Result<DisplayInfo>::err("Failed to start frame capture for display '" + id +
                                            "': " + cap_res.error());
        }
    }

    if (config.temporary_primary) {
        if (auto prim_res = backend_.display->set_temporary_primary(id, true); !prim_res) {
            if (backend_.capture) {
                (void)backend_.capture->stop(id);
            }
            (void)backend_.display->destroy_display(id);
            return Result<DisplayInfo>::err("Failed to set temporary primary for display '" + id +
                                            "': " + prim_res.error());
        }
        temp_primary_displays_.insert(id);
        info.config.temporary_primary = true;
    }

    displays_.emplace(id, info);
    return Result<DisplayInfo>::ok(std::move(info));
}

Result<DisplayInfo> DisplayManager::update_resolution(const DisplayId &id, const Resolution &resolution) {
    if (!backend_.display) {
        return Result<DisplayInfo>::err("Virtual display backend is not available");
    }

    auto it = displays_.find(id);
    if (it == displays_.end()) {
        return Result<DisplayInfo>::err("Display not found: " + id);
    }

    if (auto valid = ResolutionValidator::validate(resolution); !valid) {
        return Result<DisplayInfo>::err(valid.error());
    }

    auto updated = backend_.display->update_resolution(id, resolution);
    if (!updated) {
        return updated;
    }

    it->second = updated.value();
    it->second.config.temporary_primary = temp_primary_displays_.contains(id);
    return Result<DisplayInfo>::ok(it->second);
}

Result<void> DisplayManager::destroy_display(const DisplayId &id) {
    if (!backend_.display) {
        return Result<void>::err("Virtual display backend is not available");
    }

    if (!displays_.contains(id)) {
        return Result<void>::err("Display not found: " + id);
    }

    if (temp_primary_displays_.contains(id)) {
        (void)backend_.display->set_temporary_primary(id, false);
        temp_primary_displays_.erase(id);
    }

    for (auto &tracked : tracked_processes_) {
        if (tracked.process.target_display == id) {
            tracked.owns_temporary_primary = false;
        }
    }

    if (backend_.capture) {
        (void)backend_.capture->stop(id);
    }

    auto res = backend_.display->destroy_display(id);
    if (!res) {
        return res;
    }

    displays_.erase(id);
    return Result<void>::ok();
}

std::vector<DisplayInfo> DisplayManager::list_displays() const {
    std::vector<DisplayInfo> result;
    result.reserve(displays_.size());
    for (const auto &[id, info] : displays_) {
        result.push_back(info);
    }
    return result;
}

std::optional<DisplayInfo> DisplayManager::find_display(const DisplayId &id) const {
    const auto it = displays_.find(id);
    if (it == displays_.end()) {
        return std::nullopt;
    }
    return it->second;
}

size_t DisplayManager::active_display_count() const noexcept { return displays_.size(); }

Result<void> DisplayManager::set_temporary_primary(const DisplayId &id, bool enable) {
    if (!backend_.display) {
        return Result<void>::err("Virtual display backend is not available");
    }

    auto it = displays_.find(id);
    if (it == displays_.end()) {
        return Result<void>::err("Display not found: " + id);
    }

    auto res = backend_.display->set_temporary_primary(id, enable);
    if (!res) {
        return res;
    }

    if (enable) {
        temp_primary_displays_.insert(id);
    } else {
        temp_primary_displays_.erase(id);
    }
    it->second.config.temporary_primary = enable;
    return Result<void>::ok();
}

bool DisplayManager::is_temporary_primary(const DisplayId &id) const { return temp_primary_displays_.contains(id); }

std::optional<CapturedFrame> DisplayManager::acquire_latest_frame(const DisplayId &id) {
    if (!backend_.capture || !displays_.contains(id)) {
        return std::nullopt;
    }
    return backend_.capture->acquire_latest_frame(id);
}

Result<void> DisplayManager::send_input(const DisplayId &id, const InputEvent &event) {
    if (!backend_.input) {
        return Result<void>::err("Input injector backend is not available");
    }
    if (!displays_.contains(id)) {
        return Result<void>::err("Display not found: " + id);
    }
    return backend_.input->send_input(id, event);
}

Result<LaunchedProcess> DisplayManager::launch_app(const LaunchRequest &request) {
    if (!backend_.launcher) {
        return Result<LaunchedProcess>::err("App launcher backend is not available");
    }
    if (request.executable.empty()) {
        return Result<LaunchedProcess>::err("Executable path must not be empty");
    }
    if (!displays_.contains(request.target_display)) {
        return Result<LaunchedProcess>::err("Target display not found: " + request.target_display);
    }

    bool enabled_temp_primary = false;
    if (request.set_temporary_primary && !temp_primary_displays_.contains(request.target_display)) {
        if (!backend_.display) {
            return Result<LaunchedProcess>::err("Virtual display backend is not available");
        }
        auto prim_res = backend_.display->set_temporary_primary(request.target_display, true);
        if (!prim_res) {
            return Result<LaunchedProcess>::err("Failed to set temporary primary before launch: " + prim_res.error());
        }
        temp_primary_displays_.insert(request.target_display);
        displays_[request.target_display].config.temporary_primary = true;
        enabled_temp_primary = true;
    }

    auto launched = backend_.launcher->launch(request);
    if (!launched) {
        if (enabled_temp_primary && backend_.display) {
            (void)backend_.display->set_temporary_primary(request.target_display, false);
            temp_primary_displays_.erase(request.target_display);
            if (auto it = displays_.find(request.target_display); it != displays_.end()) {
                it->second.config.temporary_primary = false;
            }
        }
        return launched;
    }

    LaunchedProcess proc = launched.value();
    if (proc.target_display.empty()) {
        proc.target_display = request.target_display;
    }
    tracked_processes_.push_back(TrackedProcess{
        .process = proc,
        .owns_temporary_primary = request.set_temporary_primary,
    });
    return Result<LaunchedProcess>::ok(std::move(proc));
}

void DisplayManager::maybe_revert_temporary_primary(const DisplayId &id) {
    if (!backend_.display || !temp_primary_displays_.contains(id)) {
        return;
    }

    const bool still_needed =
        std::any_of(tracked_processes_.begin(), tracked_processes_.end(), [&id](const TrackedProcess &tracked) {
            return tracked.owns_temporary_primary && tracked.process.target_display == id;
        });

    if (!still_needed) {
        (void)backend_.display->set_temporary_primary(id, false);
        temp_primary_displays_.erase(id);
        if (auto it = displays_.find(id); it != displays_.end()) {
            it->second.config.temporary_primary = false;
        }
    }
}

std::vector<uint64_t> DisplayManager::poll_launched_apps() {
    std::vector<uint64_t> exited_pids;
    if (!backend_.launcher) {
        return exited_pids;
    }

    std::vector<DisplayId> displays_to_check;
    std::vector<TrackedProcess> still_running;
    still_running.reserve(tracked_processes_.size());

    for (auto &tracked : tracked_processes_) {
        if (backend_.launcher->is_running(tracked.process.pid)) {
            still_running.push_back(std::move(tracked));
        } else {
            exited_pids.push_back(tracked.process.pid);
            if (tracked.owns_temporary_primary) {
                displays_to_check.push_back(tracked.process.target_display);
            }
        }
    }

    tracked_processes_ = std::move(still_running);

    for (const auto &display_id : displays_to_check) {
        maybe_revert_temporary_primary(display_id);
    }

    return exited_pids;
}

Result<void> DisplayManager::terminate_app(uint64_t pid) {
    if (!backend_.launcher) {
        return Result<void>::err("App launcher backend is not available");
    }

    auto res = backend_.launcher->terminate(pid);
    if (!res) {
        return res;
    }

    DisplayId target_display;
    bool owned_temp_primary = false;

    auto it = std::find_if(tracked_processes_.begin(), tracked_processes_.end(),
                           [pid](const TrackedProcess &tracked) { return tracked.process.pid == pid; });

    if (it != tracked_processes_.end()) {
        target_display = it->process.target_display;
        owned_temp_primary = it->owns_temporary_primary;
        tracked_processes_.erase(it);
    }

    if (owned_temp_primary) {
        maybe_revert_temporary_primary(target_display);
    }

    return Result<void>::ok();
}

std::vector<LaunchedProcess> DisplayManager::active_processes() const {
    std::vector<LaunchedProcess> result;
    result.reserve(tracked_processes_.size());
    for (const auto &tracked : tracked_processes_) {
        result.push_back(tracked.process);
    }
    return result;
}

Result<void> DisplayManager::reset_all() {
    if (backend_.launcher) {
        for (const auto &tracked : tracked_processes_) {
            if (backend_.launcher->is_running(tracked.process.pid)) {
                (void)backend_.launcher->terminate(tracked.process.pid);
            }
        }
    }
    tracked_processes_.clear();

    if (backend_.display) {
        for (const auto &display_id : temp_primary_displays_) {
            (void)backend_.display->set_temporary_primary(display_id, false);
        }
    }
    temp_primary_displays_.clear();

    if (backend_.capture) {
        for (const auto &[id, info] : displays_) {
            (void)backend_.capture->stop(id);
        }
    }

    Result<void> destroy_result = Result<void>::ok();
    if (backend_.display) {
        destroy_result = backend_.display->destroy_all_displays();
    }

    displays_.clear();
    return destroy_result;
}

} // namespace vmoni
