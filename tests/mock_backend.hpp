#pragma once

#include "platform/interfaces.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vmoni::test {

class MockVirtualDisplay : public IVirtualDisplay {
  public:
    std::string name = "mock-backend";
    std::vector<PreflightCheck> preflight_checks = {
        PreflightCheck{
            .name = "Mock GPU",
            .passed = true,
            .required = true,
            .message = "Mock GPU ready",
            .action_hint = "",
        },
    };

    bool fail_create = false;
    bool fail_update = false;
    bool fail_destroy = false;
    bool fail_destroy_all = false;
    bool fail_temp_primary = false;

    std::unordered_map<DisplayId, DisplayInfo> displays;
    std::unordered_set<DisplayId> temporary_primaries;
    std::vector<std::pair<DisplayId, bool>> temp_primary_history;
    int destroy_all_calls = 0;
    int *external_destroy_all_counter = nullptr;

    [[nodiscard]] std::string backend_name() const override { return name; }

    [[nodiscard]] std::vector<PreflightCheck> run_preflight() override { return preflight_checks; }

    Result<DisplayInfo> create_display(const DisplayConfig &config) override {
        if (fail_create) {
            return Result<DisplayInfo>::err("mock create_display failure");
        }
        DisplayInfo info;
        info.config = config;
        info.state = DisplayState::Running;
        info.native_handle = "mock://" + config.id;
        info.status_message = "Running";
        displays[config.id] = info;
        return Result<DisplayInfo>::ok(info);
    }

    Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &res) override {
        if (fail_update) {
            return Result<DisplayInfo>::err("mock update_resolution failure");
        }
        auto it = displays.find(id);
        if (it == displays.end()) {
            return Result<DisplayInfo>::err("mock display not found: " + id);
        }
        it->second.config.resolution = res;
        return Result<DisplayInfo>::ok(it->second);
    }

    Result<void> destroy_display(const DisplayId &id) override {
        if (fail_destroy) {
            return Result<void>::err("mock destroy_display failure");
        }
        auto it = displays.find(id);
        if (it == displays.end()) {
            return Result<void>::err("mock display not found: " + id);
        }
        displays.erase(it);
        temporary_primaries.erase(id);
        return Result<void>::ok();
    }

    Result<void> destroy_all_displays() override {
        ++destroy_all_calls;
        if (external_destroy_all_counter != nullptr) {
            ++(*external_destroy_all_counter);
        }
        if (fail_destroy_all) {
            return Result<void>::err("mock destroy_all_displays failure");
        }
        displays.clear();
        temporary_primaries.clear();
        return Result<void>::ok();
    }

    [[nodiscard]] std::vector<DisplayInfo> list_displays() const override {
        std::vector<DisplayInfo> out;
        out.reserve(displays.size());
        for (const auto &[id, info] : displays) {
            out.push_back(info);
        }
        return out;
    }

    Result<void> set_temporary_primary(const DisplayId &id, bool enable) override {
        temp_primary_history.emplace_back(id, enable);
        if (fail_temp_primary) {
            return Result<void>::err("mock set_temporary_primary failure");
        }
        if (enable) {
            temporary_primaries.insert(id);
        } else {
            temporary_primaries.erase(id);
        }
        return Result<void>::ok();
    }
};

class MockFrameCapture : public IFrameCapture {
  public:
    bool fail_start = false;
    std::unordered_set<DisplayId> active_captures;
    std::vector<DisplayId> started_history;
    std::vector<DisplayId> stopped_history;
    std::unordered_map<DisplayId, CapturedFrame> frames;
    int *external_stop_counter = nullptr;

    Result<void> start(const DisplayId &id) override {
        started_history.push_back(id);
        if (fail_start) {
            return Result<void>::err("mock capture start failure");
        }
        active_captures.insert(id);
        return Result<void>::ok();
    }

    Result<void> stop(const DisplayId &id) override {
        stopped_history.push_back(id);
        if (external_stop_counter != nullptr) {
            ++(*external_stop_counter);
        }
        active_captures.erase(id);
        return Result<void>::ok();
    }

    [[nodiscard]] std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id) override {
        auto it = frames.find(id);
        if (it == frames.end()) {
            return std::nullopt;
        }
        return it->second;
    }
};

class MockInputInjector : public IInputInjector {
  public:
    bool fail_send = false;
    std::vector<std::pair<DisplayId, InputEvent>> sent_events;

    Result<void> send_input(const DisplayId &id, const InputEvent &event) override {
        if (fail_send) {
            return Result<void>::err("mock send_input failure");
        }
        sent_events.emplace_back(id, event);
        return Result<void>::ok();
    }
};

class MockAppLauncher : public IAppLauncher {
  public:
    bool fail_launch = false;
    bool fail_terminate = false;
    uint64_t next_pid = 1000;
    std::unordered_map<uint64_t, LaunchedProcess> processes;
    std::vector<LaunchRequest> launch_history;
    std::vector<uint64_t> terminated_pids;

    Result<LaunchedProcess> launch(const LaunchRequest &request) override {
        launch_history.push_back(request);
        if (fail_launch) {
            return Result<LaunchedProcess>::err("mock launch failure");
        }
        LaunchedProcess proc{
            .pid = next_pid++,
            .target_display = request.target_display,
            .executable = request.executable,
            .running = true,
        };
        processes[proc.pid] = proc;
        return Result<LaunchedProcess>::ok(proc);
    }

    [[nodiscard]] bool is_running(uint64_t pid) const override {
        auto it = processes.find(pid);
        return it != processes.end() && it->second.running;
    }

    Result<void> terminate(uint64_t pid) override {
        if (fail_terminate) {
            return Result<void>::err("mock terminate failure");
        }
        auto it = processes.find(pid);
        if (it == processes.end()) {
            return Result<void>::err("mock process not found");
        }
        it->second.running = false;
        terminated_pids.push_back(pid);
        return Result<void>::ok();
    }

    void simulate_exit(uint64_t pid) {
        if (auto it = processes.find(pid); it != processes.end()) {
            it->second.running = false;
        }
    }
};

struct MockBackendBundle {
    PlatformBackend backend;
    MockVirtualDisplay *display = nullptr;
    MockFrameCapture *capture = nullptr;
    MockInputInjector *input = nullptr;
    MockAppLauncher *launcher = nullptr;
};

inline MockBackendBundle make_mock_backend() {
    auto display = std::make_unique<MockVirtualDisplay>();
    auto capture = std::make_unique<MockFrameCapture>();
    auto input = std::make_unique<MockInputInjector>();
    auto launcher = std::make_unique<MockAppLauncher>();

    MockBackendBundle bundle;
    bundle.display = display.get();
    bundle.capture = capture.get();
    bundle.input = input.get();
    bundle.launcher = launcher.get();
    bundle.backend = PlatformBackend{
        .display = std::move(display),
        .capture = std::move(capture),
        .input = std::move(input),
        .launcher = std::move(launcher),
    };
    return bundle;
}

} // namespace vmoni::test
