# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.3.0] - 2026-12-06

### Added
- Windows **Isolated App Display** (`DisplayMode::IsolatedApp`) windowed fallback using `PrintWindow(..., PW_RENDERFULLCONTENT)` into `CpuRGBA`, automatic `HWND` binding (`!WS_EX_TOOLWINDOW`), and window-mapped `SendInput` — works out of the box without requiring an IddCx driver.
- Native `ParsecVDD` IOCTL support (`{00b41627-04c4-429e-a26e-0265cf50c8fa}`, `kIoctlParsecVddAdd` / `kIoctlParsecVddRemove` / `kIoctlParsecVddUpdate` 500 ms watchdog keepalive) and `MTTVirtualDisplayPipe` (`SETDISPLAYCOUNT`) support for `DisplayMode::ExtendedOS`.
- Windows `CursorOverlay` extraction (`GetCursorInfo` + `DrawIconEx` with dual-background alpha reconstruction) and per-display virtual cursor tracking across Normal Mode, Pointer Lock Mode, and physical virtual-monitor movement.
- Windows 1-click **Install VDD Driver (Admin)** button in the ImGui Pre-Flight Checks panel (`vmoni.exe`) and [install-windows-vdd.ps1](scripts/install-windows-vdd.ps1), supporting offline bundled `drivers/vdd/*.inf`, `winget`, and automatic GitHub Releases fallback with UAC elevation.
- Bundled signed `Virtual-Display-Driver` (`drivers/vdd/`) in the Windows release `.zip` and automatic `pnputil` driver installation in the NSIS `.exe` installer (`.github/workflows/release.yml`).
- Windows development guide ([docs/WINDOWS_DEV.md](docs/WINDOWS_DEV.md)) covering MSVC + vcpkg setup, IddCx VDD installation, architecture, and troubleshooting.
- Updated [assets/main.png](assets/main.png) with the verified Windows 10 screenshot.
- Displayed the current `vmoni::version()` string in the main window title bar (`v-moni vX.Y.Z — Virtual Display Manager`) and `--version` CLI output.

### Fixed
- Improved Windows IddCx Virtual Display Driver detection in `WindowsVirtualDisplay::detect_vdd_driver()` using `SetupDiGetClassDevsW` (`GUID_DEVCLASS_DISPLAY`), prevented `create_display()` from re-binding an already-active device, and skipped redundant `ChangeDisplaySettingsExW` calls when the target mode already matches.
- Added 1.5s DXGI output retry, `D3D11_USAGE_STAGING` CPU readback, and automatic GDI `BitBlt(..., SRCCOPY)` fallback in `WindowsFrameCapture` when `IDXGIOutput1::DuplicateOutput` is unavailable on hybrid GPUs.
- Guarded `ImGuiCol_TabSelected` vs `ImGuiCol_TabActive` in [src/ui/skeuo_theme.hpp](src/ui/skeuo_theme.hpp) for Dear ImGui 1.91+ / vcpkg `1.93.1` compatibility and fixed `status_message_` references in [src/ui/app_ui.cpp](src/ui/app_ui.cpp).
- Kept host cursor on the viewer window during Normal Mode mouse moves in `WindowsInputInjector` so the cursor never vanishes while hovering or clicking.
- Implemented Windows GPU telemetry in `SystemMonitor::sample_gpus()` ([src/core/system_monitor.cpp](src/core/system_monitor.cpp)) using DXGI 1.4 (`IDXGIAdapter3::QueryVideoMemoryInfo`), PDH GPU Engine utilization (`PdhAddEnglishCounterW`), and silent `nvidia-smi.exe` (`CREATE_NO_WINDOW`) enrichment.

### Removed
- Removed unnecessary `docs/DESIGN.md` from packaged Linux and Windows release artifacts in `.github/workflows/release.yml`.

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
