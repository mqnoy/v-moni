# Product

<!-- impeccable:product-schema 1 -->

## Platform

adaptive

## Users

General desktop users and power users (gaming, video editing, 3D applications) on Linux (including NixOS), Windows 10/11, and macOS 12+ who need local virtual monitors on a single device.

## Product Purpose

v-moni creates and manages local virtual monitors with custom resolutions and refresh rates, paired with a GPU-accelerated interactive viewer window (view while clicking and typing directly into the virtual screen) and a built-in launcher to start specific applications directly on a virtual display. Success means effortless, low-latency, full-GUI control of virtual displays without network streaming overhead or orphaned windows on crash.

## Positioning

100% local, offline-first, GPU-accelerated virtual display manager (targeting 60–120+ FPS with ultra-low input and display latency) that combines virtual monitor creation, an interactive live viewer, and direct app launching in a single native desktop application.

## Operating Context

- Desktop-first workflow across Linux (Wayland/XWayland + NixOS), Windows (DXGI/IddCx), and macOS (CGVirtualDisplay/ScreenCaptureKit).
- Bounded by local GPU/VRAM (typically 1–4 concurrent active virtual displays).
- Distributed via GitHub Releases (AppImage, `.exe`, `.dmg`) and Nix Flake.

## Capabilities and Constraints

- **Technical Stack:** C++20, CMake, SDL3, Dear ImGui (strictly preserved; custom rendering via ImGui draw-lists, bevels, shadows, and tactile controls).
- **Core Surfaces:** Dashboard / main control panel (monitor list, presets, app launcher), Interactive viewer window (bezel, toolbar, input lock/overlay), Onboarding / first-run setup & empty states, and Settings & diagnostics.
- **Explicit Non-Goals (v1):** No network/USB screen streaming to external devices, no per-app audio routing, no backend servers or user accounts.
- **Reliability:** Must clean up virtual displays on exit or crash so users do not lose windows on invisible monitors.

## Brand Commitments

- **Name:** v-moni
- **Aesthetic Direction (user-specified):** User-friendly skeuomorphic design.

## Product Principles

1. **Local & Immediate:** Everything runs locally with zero network dependency and ultra-low latency.
2. **Tactile Clarity:** Controls should feel physical, legible, and self-evident—borrowing real-world hardware/studio monitor affordances.
3. **Safe by Default:** Virtual displays and input locks must always be easy to release, inspect, and clean up.
4. **Cross-OS Consistency:** Unified SDL3 + Dear ImGui experience across Linux, Windows, and macOS.
