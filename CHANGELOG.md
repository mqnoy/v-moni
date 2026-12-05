# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-05

### Added
- Initial **v-moni** C++20 + CMake + SDL3 + Dear ImGui application with skeuomorphic studio console UI and interactive GPU viewer.
- Cross-platform backend architecture (`vmoni_core` + `vmoni_platform`) supporting Linux/NixOS (`wlroots`, `Xwayland`, GNOME PipeWire, VKMS ConfigFS `vmoni-vkmsd`), Windows (`IddCx` VDD / DXGI), and macOS (`CGVirtualDisplay` / `ScreenCaptureKit`).
- Catch2 unit test suite (`vmoni_tests`), Nix Flake (`flake.nix` + `nixosModules.default`), vcpkg manifest (`vcpkg.json`), and GitHub Actions CI/Release workflows.
- Agent configuration (`AGENTS.md`) and automated SemVer tagging workflow (`.github/workflows/auto-tag.yml`).
