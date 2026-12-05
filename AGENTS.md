# AGENTS.md

Guidance for coding agents working in **v-moni**.

## Project Overview

**v-moni** is a cross-platform, 100% local, GPU-accelerated virtual monitor manager with an interactive viewer and per-display application launcher, built in **C++20 + CMake + SDL3 + Dear ImGui**.

Before making architectural or UI changes, consult:
- [docs/DESIGN.md](docs/DESIGN.md) — System architecture, platform backend design, data flow, and decision log.
- [PRODUCT.md](PRODUCT.md) — Product scope, explicit v1 non-goals, reliability requirements, and skeuomorphic UI direction.

## Repository Structure

- `src/core/` (`vmoni_core` static library): Pure C++20 business logic (`config.*`, `display_manager.*`, `input_router.*`, `resolution_validator.*`, `result.hpp`, `system_monitor.*`, `version.cpp`).
- `src/platform/` (`vmoni_platform` static library):
  - `src/platform/interfaces.hpp` — Abstract platform contracts.
  - `src/platform/linux/` — Nested Wayland compositor (`wlroots` + `Xwayland`), GNOME PipeWire (`gnome_mutter_virtual.*`), VKMS ConfigFS (`vkms_manager.*`, `vkms_daemon.cpp` -> `vmoni-vkmsd`), and `linux_backend.*`.
  - `src/platform/windows/` — `windows_backend.*` (DXGI / D3D11 / Win32 / IddCx VDD bridge).
  - `src/platform/macos/` — `macos_backend.hpp`, `macos_backend.mm` (Objective-C++: `CGVirtualDisplay`, `ScreenCaptureKit`, `IOSurface`/`Metal`, `CGEvent`).
- `src/ui/` & `src/main.cpp` (`vmoni` executable): SDL3 + Dear ImGui UI (`app_ui.*`, `viewer_window.*`, `skeuo_theme.hpp`).
- `tests/` (`vmoni_tests` executable): Catch2 v3 unit tests (`test_core.cpp`, `mock_backend.hpp`).
- `flake.nix`: Nix devShell, declarative package build, and `nixosModules.default` (`services.v-moni` for `vmoni-vkmsd`).
- `vcpkg.json`: Cross-platform dependency manifest (`sdl3`, `imgui`, `nlohmann-json`, `catch2`).
- `.github/workflows/ci.yml`: CI matrix for Linux (GCC + vcpkg), Windows (MSVC + vcpkg), macOS (Xcode Clang + vcpkg), and Nix Flake checks.

## Build & Test Commands

### NixOS / Nix Flakes (Linux)

```bash
# Enter dev environment (sets VMONI_IMGUI_SRC_DIR and all Linux dependencies)
nix develop

# Configure, build, and run unit tests
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure

# Declarative Nix build and flake verification
nix build
nix flake check
```

### vcpkg (Linux / macOS / Windows)

```bash
# Linux / macOS
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build
ctest --test-dir build --output-on-failure
```

```powershell
# Windows (MSVC)
cmake -B build -G "Visual Studio 17 2022" -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Architectural & Code Conventions

1. **Strict Layer Separation:**
   - `src/core/` (`vmoni_core`) MUST remain pure C++20 with **zero** GUI (`SDL3`, `ImGui`) or OS-specific dependencies.
   - All OS-specific APIs belong behind `src/platform/interfaces.hpp` inside `src/platform/<os>/`.
   - `vmoni_core` compiles with `-Wall -Wextra -Wpedantic` (GCC/Clang) and `/W4 /permissive-` (MSVC). Keep builds warning-free.
2. **Standards & Formatting (`.editorconfig`):**
   - C11 (`CMAKE_C_STANDARD 11`), C++20 (`CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_EXTENSIONS OFF`), Objective-C++ on Apple.
   - UTF-8, LF line endings, final newline, trim trailing whitespace (except `*.md`).
   - 4 spaces for `*.{c,h,cpp,hpp,mm}` (max line length 120) and `CMakeLists.txt`/`*.cmake`.
   - 2 spaces for `*.{yml,yaml,json,nix,md}`.
3. **Reliability & Product Constraints:**
   - Virtual displays must always be cleaned up on exit or crash (do not leave orphaned virtual displays).
   - Input lock / pointer capture must always remain easy to release via the global escape hotkey (`Right Ctrl + Alt`).
   - Maintain the 100% local, offline-first scope (no network streaming, backend servers, or per-app audio routing).
   - UI changes should preserve the tactile, user-friendly skeuomorphic aesthetic in `src/ui/skeuo_theme.hpp` using SDL3 + Dear ImGui.
4. **Testing:**
   - Add or update Catch2 tests in `tests/` using `mock_backend.hpp` whenever modifying `src/core/` behavior.
   - Run `cmake --build build && ctest --test-dir build --output-on-failure` after edits and verify all tests pass.

## Git Workflow (TBD), Versioning & Changelog

1. **Trunk-Based Development (TBD):**
   - `master` is the protected trunk branch. **Never commit or push directly to `master`.**
   - For every change, create a short-lived temporary branch from `master` using a descriptive prefix:
     - `feature/<short-topic>` — new features or capabilities
     - `bugfix/<short-topic>` — non-urgent bug fixes
     - `hotfix/<short-topic>` — urgent production/release fixes
     - `chore/<short-topic>` — build, Nix, CI, or dependency maintenance
     - `docs/<short-topic>` — documentation updates
     - `refactor/<short-topic>` — code restructuring without behavior change
     - `test/<short-topic>` — test additions or fixes
   - Keep branches small and short-lived; merge into `master` via pull request after CI (`ci.yml`) passes, then delete the temporary branch.
   - Use Conventional Commits (`feat(scope): ...`, `fix(scope): ...`, `chore(scope): ...`, `docs: ...`, `refactor: ...`, `test: ...`) to match existing git history.

2. **Versioning (SemVer + TBD):**
   - The project follows **Semantic Versioning (`MAJOR.MINOR.PATCH`)** alongside TBD:
     - `PATCH` (`0.1.x`): backward-compatible bug fixes (`bugfix/`, `hotfix/`)
     - `MINOR` (`0.x.0`): backward-compatible new features (`feature/`)
     - `MAJOR` (`x.0.0`): breaking changes
   - Keep all four version declarations synchronized when bumping a version:
     - `CMakeLists.txt` (`project(vmoni VERSION X.Y.Z ...)`)
     - `flake.nix` (`version = "X.Y.Z";`)
     - `vcpkg.json` (`"version-string": "X.Y.Z"`)
     - `src/core/version.cpp` (`return "X.Y.Z";`)
   - Releases are cut from `master` by tagging `vX.Y.Z` (or automatically via `.github/workflows/auto-tag.yml` when a version bump is merged to `master`), which triggers `.github/workflows/release.yml`.

3. **Changelog (`CHANGELOG.md`):**
   - Always record notable changes in `CHANGELOG.md` (creating it if absent) following [Keep a Changelog](https://keepachangelog.com/) format (`Added`, `Changed`, `Fixed`, `Removed`, `Security`).
   - Add entries under `## [Unreleased]` in every `feature/`, `bugfix/`, `hotfix/`, or `refactor/` branch.
   - When preparing a release, move `[Unreleased]` entries under `## [X.Y.Z] - YYYY-MM-DD` matching the SemVer bump and `vX.Y.Z` tag.

