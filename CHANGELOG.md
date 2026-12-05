# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-12-06

### Added
- Cross-platform OS run-at-startup registration via `IStartupManager` (`LinuxStartupManager` using XDG autostart `.desktop`, `WindowsStartupManager` using `HKCU\...\Run`, `MacOSStartupManager` using `~/Library/LaunchAgents/com.vmoni.app.plist`).
- Persistent UI settings (`UiSettings`) and startup automation options (`StartupConfig`: `run_at_startup`, `auto_restore_displays`, `auto_open_viewers`, `auto_launch_presets`) in `AppConfig` (schema v2, backward-compatible with v1).
- `ConfigStore::default_config_path()` for platform-standard configuration storage.
- CLI flags `--autostart` and `--config <path>` in `vmoni`.
- **Startup & Configuration** rack module in the Dear ImGui dashboard (and **Save Config** / **Startup** controls in the SDL3 fallback UI) with automatic restoration of saved displays and settings on launch and automatic settings save on exit.
- Catch2 unit tests for `UiSettings`, `StartupConfig`, `DisplayConfig::mode`/`preferred_gpu_id` serialization, and `ConfigStore::default_config_path()`.

### Changed
- Extended `DisplayConfig` and `AppLaunchPreset` JSON serialization in `ConfigStore` to persist `preferred_gpu_id` and `mode`.
- Linked `advapi32` for `vmoni_platform` on Windows builds to support Registry startup entries.

## [0.1.0] - 2026-12-05

### Added
- Initial **v-moni** C++20 + CMake + SDL3 + Dear ImGui application with skeuomorphic studio console UI and interactive GPU viewer.
- Cross-platform backend architecture (`vmoni_core` + `vmoni_platform`) supporting Linux/NixOS (`wlroots`, `Xwayland`, GNOME PipeWire, VKMS ConfigFS `vmoni-vkmsd`), Windows (`IddCx` VDD / DXGI), and macOS (`CGVirtualDisplay` / `ScreenCaptureKit`).
- Catch2 unit test suite (`vmoni_tests`), Nix Flake (`flake.nix` + `nixosModules.default`), vcpkg manifest (`vcpkg.json`), and GitHub Actions CI/Release workflows.
- Agent configuration (`AGENTS.md`) and automated SemVer tagging workflow (`.github/workflows/auto-tag.yml`).
