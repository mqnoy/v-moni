#include "core/config.hpp"
#include "core/display_manager.hpp"
#include "core/input_router.hpp"
#include "core/resolution_validator.hpp"
#include "mock_backend.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <limits>
#include <variant>

using namespace vmoni;
using namespace vmoni::test;
using Catch::Approx;

// ============================================================================
// ResolutionValidator Tests
// ============================================================================

TEST_CASE("ResolutionValidator accepts valid boundary resolutions", "[resolution]") {
    REQUIRE(ResolutionValidator::validate({320, 240, 15, 0.5f}).is_ok());
    REQUIRE(ResolutionValidator::validate({1920, 1080, 60, 1.0f}).is_ok());
    REQUIRE(ResolutionValidator::validate({2560, 1440, 144, 1.25f}).is_ok());
    REQUIRE(ResolutionValidator::validate({7680, 4320, 360, 4.0f}).is_ok());
}

TEST_CASE("ResolutionValidator rejects out-of-range and odd resolutions", "[resolution]") {
    SECTION("Width out of range") {
        REQUIRE(ResolutionValidator::validate({318, 240, 60, 1.0f}).is_err());
        REQUIRE(ResolutionValidator::validate({7682, 1080, 60, 1.0f}).is_err());
    }

    SECTION("Height out of range") {
        REQUIRE(ResolutionValidator::validate({1920, 238, 60, 1.0f}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 4322, 60, 1.0f}).is_err());
    }

    SECTION("Odd dimensions rejected") {
        REQUIRE(ResolutionValidator::validate({1921, 1080, 60, 1.0f}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 1081, 60, 1.0f}).is_err());
    }

    SECTION("Refresh rate out of range") {
        REQUIRE(ResolutionValidator::validate({1920, 1080, 14, 1.0f}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 1080, 361, 1.0f}).is_err());
    }

    SECTION("Scale out of range or non-finite") {
        REQUIRE(ResolutionValidator::validate({1920, 1080, 60, 0.49f}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 1080, 60, 4.01f}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 1080, 60, std::numeric_limits<float>::quiet_NaN()}).is_err());
        REQUIRE(ResolutionValidator::validate({1920, 1080, 60, std::numeric_limits<float>::infinity()}).is_err());
    }
}

TEST_CASE("ResolutionValidator presets are complete and valid", "[resolution]") {
    const auto all_presets = ResolutionValidator::presets();
    REQUIRE(all_presets.size() == 4);

    for (const auto &preset : all_presets) {
        INFO("Preset: " << preset.name);
        REQUIRE(ResolutionValidator::validate(preset.resolution).is_ok());
    }

    auto p1080 = ResolutionValidator::find_preset("1080p60");
    REQUIRE(p1080.has_value());
    REQUIRE(p1080->resolution == Resolution{1920, 1080, 60, 1.0f});

    auto p1440 = ResolutionValidator::find_preset("1440p120");
    REQUIRE(p1440.has_value());
    REQUIRE(p1440->resolution == Resolution{2560, 1440, 120, 1.0f});

    auto p4k = ResolutionValidator::find_preset("4K60");
    REQUIRE(p4k.has_value());
    REQUIRE(p4k->resolution == Resolution{3840, 2160, 60, 1.0f});

    auto puw = ResolutionValidator::find_preset("Ultrawide");
    REQUIRE(puw.has_value());
    REQUIRE(puw->resolution == Resolution{3440, 1440, 120, 1.0f});

    REQUIRE_FALSE(ResolutionValidator::find_preset("NonExistent").has_value());
}

TEST_CASE("ResolutionValidator::clamp normalizes invalid inputs", "[resolution]") {
    const Resolution clamped =
        ResolutionValidator::clamp(Resolution{101, 5001, 500, std::numeric_limits<float>::quiet_NaN()});
    REQUIRE(ResolutionValidator::validate(clamped).is_ok());
    REQUIRE(clamped.width == ResolutionValidator::kMinWidth);
    REQUIRE(clamped.height == ResolutionValidator::kMaxHeight);
    REQUIRE(clamped.refresh_hz == ResolutionValidator::kMaxRefreshHz);
    REQUIRE(clamped.scale == Approx(1.0f));
}

// ============================================================================
// InputRouter Tests
// ============================================================================

TEST_CASE("InputRouter maps viewport coordinates to normalized [0, 1]", "[input]") {
    const ViewportRect vp{.x = 100.0f, .y = 50.0f, .width = 800.0f, .height = 400.0f};

    SECTION("Top-left, center, and bottom-right") {
        auto tl = InputRouter::map_to_normalized(vp, 100.0f, 50.0f);
        REQUIRE(tl.inside);
        REQUIRE(tl.x == Approx(0.0f));
        REQUIRE(tl.y == Approx(0.0f));

        auto center = InputRouter::map_to_normalized(vp, 500.0f, 250.0f);
        REQUIRE(center.inside);
        REQUIRE(center.x == Approx(0.5f));
        REQUIRE(center.y == Approx(0.5f));

        auto br = InputRouter::map_to_normalized(vp, 900.0f, 450.0f);
        REQUIRE(br.inside);
        REQUIRE(br.x == Approx(1.0f));
        REQUIRE(br.y == Approx(1.0f));
    }

    SECTION("Outside viewport is clamped and marked outside") {
        auto outside = InputRouter::map_to_normalized(vp, 50.0f, 600.0f);
        REQUIRE_FALSE(outside.inside);
        REQUIRE(outside.x == Approx(0.0f));
        REQUIRE(outside.y == Approx(1.0f));
    }

    SECTION("Degenerate viewport returns outside (0, 0)") {
        auto bad = InputRouter::map_to_normalized(ViewportRect{0, 0, 0, 400}, 10, 10);
        REQUIRE_FALSE(bad.inside);
        REQUIRE(bad.x == Approx(0.0f));
        REQUIRE(bad.y == Approx(0.0f));
    }
}

TEST_CASE("InputRouter handles normal mode and relative pointer-lock mode", "[input]") {
    InputRouter router;
    const ViewportRect vp{.x = 10.0f, .y = 20.0f, .width = 200.0f, .height = 100.0f};

    REQUIRE_FALSE(router.is_pointer_locked());

    // Normal mode rejects outside movement by default
    REQUIRE_FALSE(router.route_mouse_move(vp, 5.0f, 25.0f).has_value());

    // Normal mode maps inside movement
    auto move = router.route_mouse_move(vp, 110.0f, 70.0f, 4.0f, -2.0f);
    REQUIRE(move.has_value());
    REQUIRE_FALSE(move->relative_mode);
    REQUIRE(move->norm_x == Approx(0.5f));
    REQUIRE(move->norm_y == Approx(0.5f));
    REQUIRE(move->rel_dx == Approx(4.0f));
    REQUIRE(move->rel_dy == Approx(-2.0f));

    // Normal mode rejects button press outside viewport, allows release (clamped)
    REQUIRE_FALSE(router.route_mouse_button(vp, 1, true, 0.0f, 0.0f).has_value());
    auto release = router.route_mouse_button(vp, 1, false, 0.0f, 0.0f);
    REQUIRE(release.has_value());
    REQUIRE_FALSE(release->pressed);
    REQUIRE(release->norm_x == Approx(0.0f));
    REQUIRE(release->norm_y == Approx(0.0f));

    // Pointer lock mode emits relative deltas regardless of viewport bounds
    router.set_pointer_lock(true);
    REQUIRE(router.is_pointer_locked());

    auto rel_move = router.route_mouse_move(ViewportRect{}, -999.0f, -999.0f, 12.5f, -7.25f);
    REQUIRE(rel_move.has_value());
    REQUIRE(rel_move->relative_mode);
    REQUIRE(rel_move->rel_dx == Approx(12.5f));
    REQUIRE(rel_move->rel_dy == Approx(-7.25f));

    auto locked_btn = router.route_mouse_button(ViewportRect{}, 3, true, 0.0f, 0.0f);
    REQUIRE(locked_btn.has_value());
    REQUIRE(locked_btn->button == 3);
    REQUIRE(locked_btn->pressed);

    auto wheel = router.route_mouse_wheel(0.0f, 3.0f);
    REQUIRE(wheel.dx == Approx(0.0f));
    REQUIRE(wheel.dy == Approx(3.0f));
}

TEST_CASE("InputRouter detects global escape hotkey (Right Ctrl + Alt)", "[input]") {
    InputRouter router;
    router.set_pointer_lock(true);

    // Regular key is forwarded and does not trigger escape
    KeyEvent normal_key{.scancode = 4, .keycode = 'a', .modifiers = KeyModifier::kLeftCtrl, .pressed = true};
    auto normal_res = router.route_key(normal_key);
    REQUIRE_FALSE(normal_res.escape_triggered);
    REQUIRE(normal_res.event.has_value());
    REQUIRE(router.is_pointer_locked());

    // Left Ctrl + Alt is NOT the escape hotkey
    KeyEvent left_ctrl_alt{
        .scancode = 226,
        .keycode = 0,
        .modifiers = static_cast<uint16_t>(KeyModifier::kLeftCtrl | KeyModifier::kLeftAlt),
        .pressed = true,
    };
    auto lca_res = router.route_key(left_ctrl_alt);
    REQUIRE_FALSE(lca_res.escape_triggered);
    REQUIRE(lca_res.event.has_value());
    REQUIRE(router.is_pointer_locked());

    // Right Ctrl + Left Alt triggers escape, unlocks pointer, and suppresses forwarding
    KeyEvent escape_key{
        .scancode = 226,
        .keycode = 0,
        .modifiers = static_cast<uint16_t>(KeyModifier::kRightCtrl | KeyModifier::kLeftAlt),
        .pressed = true,
    };
    auto esc_res = router.route_key(escape_key);
    REQUIRE(esc_res.escape_triggered);
    REQUIRE_FALSE(esc_res.event.has_value());
    REQUIRE_FALSE(router.is_pointer_locked());

    // Right Ctrl + Right Alt also triggers escape
    router.set_pointer_lock(true);
    KeyEvent escape_ralt{
        .scancode = 230,
        .keycode = 0,
        .modifiers = static_cast<uint16_t>(KeyModifier::kRightCtrl | KeyModifier::kRightAlt),
        .pressed = true,
    };
    auto esc_res2 = router.route_key(escape_ralt);
    REQUIRE(esc_res2.escape_triggered);
    REQUIRE_FALSE(esc_res2.event.has_value());
    REQUIRE_FALSE(router.is_pointer_locked());
}

// ============================================================================
// ConfigStore Tests
// ============================================================================

TEST_CASE("ConfigStore serializes and deserializes JSON cleanly", "[config]") {
    AppConfig original;
    original.schema_version = 2;
    original.max_displays = 3;
    original.display_profiles = {
        DisplayConfig{
            .id = "gaming-1",
            .name = "Gaming QHD",
            .resolution = Resolution{2560, 1440, 120, 1.0f},
            .temporary_primary = true,
            .preferred_gpu_id = "/dev/dri/renderD128",
            .mode = DisplayMode::IsolatedApp,
        },
        DisplayConfig{
            .id = "work-2",
            .name = "4K Editing",
            .resolution = Resolution{3840, 2160, 60, 1.5f},
            .temporary_primary = false,
            .preferred_gpu_id = "",
            .mode = DisplayMode::ExtendedOS,
        },
    };
    original.app_presets = {
        AppLaunchPreset{
            .name = "Blender",
            .executable = "/usr/bin/blender",
            .args = {"--window-geometry", "0", "0", "2560", "1440"},
            .working_dir = "/tmp",
            .preferred_display_id = "gaming-1",
            .set_temporary_primary = true,
            .preferred_gpu_id = "/dev/dri/renderD128",
        },
    };
    original.ui_settings = UiSettings{
        .display_name = "Studio Display",
        .width = 2560,
        .height = 1440,
        .refresh_preset = 1,
        .custom_refresh_hz = 120,
        .scale = 1.25f,
        .temporary_primary = true,
        .display_mode = 1,
        .preferred_gpu_id = "/dev/dri/renderD128",
        .launcher_executable = "/usr/bin/vkcube",
        .launcher_args = "--present_mode 1",
        .launcher_working_dir = "/tmp",
        .launcher_temp_primary = true,
        .launcher_gpu_id = "/dev/dri/renderD128",
        .launcher_target_display_id = "gaming-1",
    };
    original.startup = StartupConfig{
        .run_at_startup = true,
        .auto_restore_displays = true,
        .auto_open_viewers = true,
        .auto_launch_presets = true,
    };

    const std::string json_str = ConfigStore::to_json_string(original);
    auto parsed = ConfigStore::from_json_string(json_str);
    REQUIRE(parsed.is_ok());

    const auto &cfg = parsed.value();
    REQUIRE(cfg.schema_version == 2);
    REQUIRE(cfg.max_displays == 3);
    REQUIRE(cfg.display_profiles.size() == 2);
    REQUIRE(cfg.display_profiles[0] == original.display_profiles[0]);
    REQUIRE(cfg.display_profiles[1] == original.display_profiles[1]);
    REQUIRE(cfg.app_presets.size() == 1);
    REQUIRE(cfg.app_presets[0] == original.app_presets[0]);
    REQUIRE(cfg.ui_settings == original.ui_settings);
    REQUIRE(cfg.startup == original.startup);
}

TEST_CASE("ConfigStore rejects malformed JSON and invalid fields", "[config]") {
    REQUIRE(ConfigStore::from_json_string("{not valid json").is_err());
    REQUIRE(ConfigStore::from_json_string("[]").is_err());
    REQUIRE(ConfigStore::from_json_string(R"({"max_displays": 0})").is_err());
    REQUIRE(ConfigStore::from_json_string(R"({"display_profiles": "wrong"})").is_err());
    REQUIRE(ConfigStore::from_json_string(R"({"app_presets": [123]})").is_err());
    REQUIRE(ConfigStore::from_json_string(R"({"ui_settings": 42})").is_err());
    REQUIRE(ConfigStore::from_json_string(R"({"startup": []})").is_err());
}

TEST_CASE("ConfigStore::default_config_path returns a valid config.json path", "[config]") {
    const auto path = ConfigStore::default_config_path();
    REQUIRE_FALSE(path.empty());
    REQUIRE((path.filename() == "config.json" || path.filename() == "v-moni-config.json"));
}

TEST_CASE("ConfigStore saves and loads config files on disk", "[config]") {
    const auto temp_dir = std::filesystem::temp_directory_path() / "vmoni_test_config_store";
    const auto config_file = temp_dir / "nested" / "config.json";
    std::filesystem::remove_all(temp_dir);

    AppConfig cfg;
    cfg.display_profiles.push_back(DisplayConfig{
        .id = "disp-1",
        .name = "Main Virtual",
        .resolution = Resolution{1920, 1080, 60, 1.0f},
        .temporary_primary = false,
    });

    REQUIRE(ConfigStore::save_to_file(config_file, cfg).is_ok());
    REQUIRE(std::filesystem::exists(config_file));

    auto loaded = ConfigStore::load_from_file(config_file);
    REQUIRE(loaded.is_ok());
    REQUIRE(loaded.value().display_profiles.size() == 1);
    REQUIRE(loaded.value().display_profiles[0].id == "disp-1");

    REQUIRE(ConfigStore::load_from_file(temp_dir / "does_not_exist.json").is_err());

    std::filesystem::remove_all(temp_dir);
}

// ============================================================================
// DisplayManager Tests
// ============================================================================

TEST_CASE("DisplayManager manages display lifecycle and max display limit", "[display_manager]") {
    auto bundle = make_mock_backend();
    auto *mock_display = bundle.display;
    auto *mock_capture = bundle.capture;

    DisplayManager mgr(std::move(bundle.backend));
    REQUIRE(mgr.backend_name() == "mock-backend");
    REQUIRE(mgr.max_displays() == 4);
    REQUIRE(mgr.run_preflight().size() == 1);
    REQUIRE(mgr.run_preflight()[0].passed);

    // Invalid resolution is rejected before touching backend
    auto bad_res = mgr.create_display(DisplayConfig{
        .id = "bad",
        .name = "Bad",
        .resolution = Resolution{100, 100, 60, 1.0f},
    });
    REQUIRE(bad_res.is_err());
    REQUIRE(mgr.active_display_count() == 0);

    // Create up to max_displays (4) with auto-generated IDs
    std::vector<DisplayId> ids;
    for (int i = 0; i < 4; ++i) {
        auto created = mgr.create_display(DisplayConfig{
            .id = "",
            .name = "",
            .resolution = Resolution{1920, 1080, 60, 1.0f},
        });
        REQUIRE(created.is_ok());
        ids.push_back(created.value().config.id);
        REQUIRE(mock_capture->active_captures.contains(ids.back()));
    }
    REQUIRE(mgr.active_display_count() == 4);

    // 5th display is rejected
    auto fifth = mgr.create_display(DisplayConfig{
        .id = "fifth",
        .name = "Fifth",
        .resolution = Resolution{1920, 1080, 60, 1.0f},
    });
    REQUIRE(fifth.is_err());

    // Update resolution works for valid resolution and rejects invalid
    REQUIRE(mgr.update_resolution(ids[0], Resolution{2560, 1440, 120, 1.0f}).is_ok());
    REQUIRE(mgr.find_display(ids[0])->config.resolution == Resolution{2560, 1440, 120, 1.0f});
    REQUIRE(mgr.update_resolution(ids[0], Resolution{2561, 1440, 120, 1.0f}).is_err());

    // Destroying one frees a slot and stops capture
    REQUIRE(mgr.destroy_display(ids[0]).is_ok());
    REQUIRE_FALSE(mock_capture->active_captures.contains(ids[0]));
    REQUIRE(mgr.active_display_count() == 3);

    // Duplicate ID rejected
    REQUIRE(mgr.create_display(DisplayConfig{
                                   .id = ids[1],
                                   .name = "Dup",
                                   .resolution = Resolution{1920, 1080, 60, 1.0f},
                               })
                .is_err());

    // Creating a new display succeeds again
    REQUIRE(mgr.create_display(DisplayConfig{
                                   .id = "fifth",
                                   .name = "Fifth",
                                   .resolution = Resolution{1920, 1080, 60, 1.0f},
                               })
                .is_ok());
    REQUIRE(mock_display->displays.size() == 4);
}

TEST_CASE("DisplayManager rolls back display creation if capture start fails", "[display_manager]") {
    auto bundle = make_mock_backend();
    auto *mock_display = bundle.display;
    auto *mock_capture = bundle.capture;
    mock_capture->fail_start = true;

    DisplayManager mgr(std::move(bundle.backend));
    auto res = mgr.create_display(DisplayConfig{
        .id = "disp-cap-fail",
        .name = "Cap Fail",
        .resolution = Resolution{1920, 1080, 60, 1.0f},
    });

    REQUIRE(res.is_err());
    REQUIRE(mgr.active_display_count() == 0);
    REQUIRE(mock_display->displays.empty());
}

TEST_CASE("DisplayManager routes frames and input for active displays", "[display_manager]") {
    auto bundle = make_mock_backend();
    auto *mock_capture = bundle.capture;
    auto *mock_input = bundle.input;

    DisplayManager mgr(std::move(bundle.backend));
    auto created = mgr.create_display(DisplayConfig{
        .id = "d1",
        .name = "D1",
        .resolution = Resolution{1920, 1080, 60, 1.0f},
    });
    REQUIRE(created.is_ok());

    CapturedFrame frame;
    frame.width = 1920;
    frame.height = 1080;
    frame.frame_index = 42;
    frame.handle_type = GpuHandleType::CpuRGBA;
    mock_capture->frames["d1"] = frame;

    auto acquired = mgr.acquire_latest_frame("d1");
    REQUIRE(acquired.has_value());
    REQUIRE(acquired->frame_index == 42);
    REQUIRE_FALSE(mgr.acquire_latest_frame("unknown").has_value());

    REQUIRE(mgr.send_input("d1", MouseMoveEvent{0.5f, 0.5f, 0.0f, 0.0f, false}).is_ok());
    REQUIRE(mock_input->sent_events.size() == 1);
    REQUIRE(mock_input->sent_events[0].first == "d1");
    REQUIRE(mgr.send_input("unknown", MouseWheelEvent{0.0f, 1.0f}).is_err());
}

TEST_CASE("DisplayManager auto-reverts temporary primary when launched app exits", "[display_manager]") {
    auto bundle = make_mock_backend();
    auto *mock_display = bundle.display;
    auto *mock_launcher = bundle.launcher;

    DisplayManager mgr(std::move(bundle.backend));
    REQUIRE(mgr.create_display(DisplayConfig{
                                   .id = "game-disp",
                                   .name = "Game Display",
                                   .resolution = Resolution{2560, 1440, 120, 1.0f},
                               })
                .is_ok());

    auto proc1 = mgr.launch_app(LaunchRequest{
        .executable = "/usr/bin/game1",
        .args = {},
        .working_dir = "",
        .target_display = "game-disp",
        .set_temporary_primary = true,
    });
    REQUIRE(proc1.is_ok());
    REQUIRE(mgr.is_temporary_primary("game-disp"));
    REQUIRE(mock_display->temporary_primaries.contains("game-disp"));

    // Launch a second app also requesting temporary primary on the same display
    auto proc2 = mgr.launch_app(LaunchRequest{
        .executable = "/usr/bin/game2",
        .args = {},
        .working_dir = "",
        .target_display = "game-disp",
        .set_temporary_primary = true,
    });
    REQUIRE(proc2.is_ok());
    REQUIRE(mgr.active_processes().size() == 2);

    // First app exits -> second still running -> temporary primary stays active
    mock_launcher->simulate_exit(proc1.value().pid);
    auto exited1 = mgr.poll_launched_apps();
    REQUIRE(exited1.size() == 1);
    REQUIRE(exited1[0] == proc1.value().pid);
    REQUIRE(mgr.is_temporary_primary("game-disp"));
    REQUIRE(mock_display->temporary_primaries.contains("game-disp"));

    // Second app exits -> temporary primary auto-reverts
    mock_launcher->simulate_exit(proc2.value().pid);
    auto exited2 = mgr.poll_launched_apps();
    REQUIRE(exited2.size() == 1);
    REQUIRE(exited2[0] == proc2.value().pid);
    REQUIRE_FALSE(mgr.is_temporary_primary("game-disp"));
    REQUIRE_FALSE(mock_display->temporary_primaries.contains("game-disp"));
    REQUIRE(mgr.active_processes().empty());
}

TEST_CASE("DisplayManager reverts temporary primary on launch failure or terminate", "[display_manager]") {
    auto bundle = make_mock_backend();
    auto *mock_display = bundle.display;
    auto *mock_launcher = bundle.launcher;

    DisplayManager mgr(std::move(bundle.backend));
    REQUIRE(mgr.create_display(DisplayConfig{
                                   .id = "d1",
                                   .name = "D1",
                                   .resolution = Resolution{1920, 1080, 60, 1.0f},
                               })
                .is_ok());

    SECTION("Launch failure reverts temporary primary immediately") {
        mock_launcher->fail_launch = true;
        auto res = mgr.launch_app(LaunchRequest{
            .executable = "/usr/bin/broken",
            .args = {},
            .working_dir = "",
            .target_display = "d1",
            .set_temporary_primary = true,
        });
        REQUIRE(res.is_err());
        REQUIRE_FALSE(mgr.is_temporary_primary("d1"));
        REQUIRE_FALSE(mock_display->temporary_primaries.contains("d1"));
    }

    SECTION("terminate_app reverts temporary primary") {
        auto proc = mgr.launch_app(LaunchRequest{
            .executable = "/usr/bin/app",
            .args = {},
            .working_dir = "",
            .target_display = "d1",
            .set_temporary_primary = true,
        });
        REQUIRE(proc.is_ok());
        REQUIRE(mgr.is_temporary_primary("d1"));

        REQUIRE(mgr.terminate_app(proc.value().pid).is_ok());
        REQUIRE_FALSE(mgr.is_temporary_primary("d1"));
        REQUIRE_FALSE(mock_display->temporary_primaries.contains("d1"));
        REQUIRE(mgr.active_processes().empty());
    }
}

TEST_CASE("DisplayManager::reset_all and RAII destructor perform full cleanup", "[display_manager]") {
    SECTION("Explicit reset_all cleans up processes, temp primary, capture, and displays") {
        auto bundle = make_mock_backend();
        auto *mock_display = bundle.display;
        auto *mock_capture = bundle.capture;
        auto *mock_launcher = bundle.launcher;

        DisplayManager mgr(std::move(bundle.backend));
        REQUIRE(mgr.create_display(DisplayConfig{
                                       .id = "d1",
                                       .name = "D1",
                                       .resolution = Resolution{1920, 1080, 60, 1.0f},
                                   })
                    .is_ok());
        REQUIRE(mgr.create_display(DisplayConfig{
                                       .id = "d2",
                                       .name = "D2",
                                       .resolution = Resolution{2560, 1440, 120, 1.0f},
                                   })
                    .is_ok());
        auto proc = mgr.launch_app(LaunchRequest{
            .executable = "/usr/bin/app",
            .args = {},
            .working_dir = "",
            .target_display = "d1",
            .set_temporary_primary = true,
        });
        REQUIRE(proc.is_ok());

        REQUIRE(mgr.reset_all().is_ok());
        REQUIRE(mgr.active_display_count() == 0);
        REQUIRE(mgr.active_processes().empty());
        REQUIRE(mock_display->displays.empty());
        REQUIRE(mock_display->temporary_primaries.empty());
        REQUIRE(mock_display->destroy_all_calls == 1);
        REQUIRE(mock_capture->active_captures.empty());
        REQUIRE_FALSE(mock_launcher->is_running(proc.value().pid));
    }

    SECTION("Destructor invokes cleanup automatically") {
        int destroy_all_count = 0;
        int capture_stop_count = 0;

        auto bundle = make_mock_backend();
        bundle.display->external_destroy_all_counter = &destroy_all_count;
        bundle.capture->external_stop_counter = &capture_stop_count;

        {
            DisplayManager mgr(std::move(bundle.backend));
            REQUIRE(mgr.create_display(DisplayConfig{
                                           .id = "raii-disp",
                                           .name = "RAII",
                                           .resolution = Resolution{1920, 1080, 60, 1.0f},
                                       })
                        .is_ok());
            REQUIRE(destroy_all_count == 0);
            REQUIRE(capture_stop_count == 0);
        }

        REQUIRE(destroy_all_count == 1);
        REQUIRE(capture_stop_count == 1);
    }
}

#include "core/system_monitor.hpp"

TEST_CASE("SystemMonitor samples valid CPU/RAM bounds and stops cleanly", "[system_monitor]") {
    vmoni::SystemMonitor monitor;
    const auto m1 = monitor.sample_once();
    REQUIRE(m1.sample_count == 1);
    REQUIRE(m1.cpu_percent >= 0.0f);
    REQUIRE(m1.cpu_percent <= 100.0f);
    REQUIRE(m1.ram_total_mb > 0);
    REQUIRE(m1.ram_percent >= 0.0f);
    REQUIRE(m1.ram_percent <= 100.0f);
#if defined(__linux__)
    REQUIRE(!m1.cpu_core_percents.empty());
    for (float pct : m1.cpu_core_percents) {
        REQUIRE(pct >= 0.0f);
        REQUIRE(pct <= 100.0f);
    }
#endif

    monitor.start(250);
    const auto snap = monitor.latest();
    REQUIRE(snap.sample_count >= 2);
    monitor.stop();
}
