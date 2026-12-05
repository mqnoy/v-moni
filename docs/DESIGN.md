# v-moni — Design & Architecture Document

> **Status:** Validated (Brainstorming Outcome)  
> **Date:** 2026-12-02  
> **Target Platforms:** Linux (including NixOS), Windows 10/11, macOS 12+ (Apple Silicon & Intel)

---

## 1. Understanding Summary

- **What is being built:** A cross-OS desktop application (*v-moni*) for creating and managing **local virtual monitors with custom resolutions & refresh rates**, equipped with an **interactive viewer window** (view while clicking/typing directly into the virtual screen) and a feature to **launch specific applications directly on that virtual display**.
- **Primary goal:** Provide high-performance virtual displays on a single device that can be fully controlled via GUI, supporting heavy graphical workloads (gaming, video editing, 3D applications).
- **Target users:** General users (public distribution, starting with **GitHub Releases** per platform and a **Nix Flake** for NixOS) with the simplest possible installation.
- **Team & release strategy:** Built by a solo developer / small team targeting Linux (including NixOS), Windows, and macOS from the start.
- **Performance requirements (NFR):** Requires **full GPU acceleration**, targeting **60–120+ FPS**, with **ultra-low input & display latency**.
- **Explicit Non-Goals (v1):**
  - Excludes screen streaming to other devices over network/USB (e.g., phones/tablets like Spacedesk/Moonlight).
  - Excludes per-application/per-virtual-display audio routing in v1.
  - Excludes backend servers, user accounts, or remote collaboration.

---

## 2. Key Assumptions & Risks

### Assumptions
1. **Scale & Privacy:** 100% local (*offline-first*); capacity is bounded by local GPU/VRAM (typically 1–4 concurrent active virtual displays). No frames are transmitted over the internet.
2. **Initial Distribution:** Initial public releases are distributed via **GitHub Releases** (AppImage, `.exe`, `.dmg`) and **Nix Flake** for NixOS; upgrading to full *code signing* (Apple Developer ID notarization & Windows EV/WHQL signing) will be done incrementally.
3. **Target OS Versions:** Windows 10/11 (64-bit), macOS 12+ (Apple Silicon & Intel), and modern Linux (Wayland + XWayland, including NixOS).
4. **Reliability:** The application must clean up virtual displays on exit or crash so users do not lose windows on invisible virtual monitors.

### Acknowledged Key Risks
- **Windows Virtual Display Driver (`IddCx`):** Relying on an existing signed open-source driver integration in v1 introduces a dependency on third-party driver compatibility & licensing until a first-party driver (and EV/WHQL certificate) is ready.
- **macOS Private API (`CGVirtualDisplay`):** `CGVirtualDisplay` is a private CoreGraphics API; stably used by many projects (BetterDisplay, DeskPad, Chromium), yet still carries the risk of changing across major macOS releases and is unsuitable for the Mac App Store (safe for GitHub Releases / Developer ID distribution).
- **Cross-OS C++ Build Complexity:** Compiler and dependency differences across 3 OSes are mitigated by isolating dependencies via **Nix Flake** (Linux/NixOS), **vcpkg** (Windows/macOS), and **GitHub Actions Native Matrix Runners** (no local cross-compilation).

---

## 3. Decision Log

| # | Decision | Alternatives Considered | Rationale |
|---|---|---|---|
| 1 | Local-first focus + interactive viewer window + app launcher (no network streaming & audio routing in v1) | Network streaming (Spacedesk-style), headless without viewer | Aligns with the primary use case & YAGNI principle |
| 2 | Initial distribution via per-platform GitHub Releases + explicit Linux NixOS support | App Store / full commercial distribution from day one | Fast releases & declarative packaging (Nix Flake) for a solo dev / small team |
| 3 | **C++20 + CMake + SDL3 + Dear ImGui** | Rust (`wgpu` + `egui`/Tauri), C++20 + Qt 6, Electron/WebRTC | Direct access to Win32/DXGI, Objective-C++/Metal, and `wlroots` without cross-language FFI; zero-copy GPU; permissive licensing; lighter builds than Qt 6 |
| 4 | **Linux/NixOS Backend:** Nested Wayland compositor (`wlroots`) + XWayland (user-space) | Kernel module `vkms`/`evdi`, X11 `xrandr` dummy | 100% user-space (no root/kernel modules), NixOS-friendly, clean app isolation via `WAYLAND_DISPLAY`, DMA-BUF zero-copy |
| 5 | **Windows VDD:** Integrate open-source `IddCx` driver in v1 (e.g., SudoVDA / VDD) | Writing & signing a custom `IddCx` driver from day one | Avoids EV/WHQL signing costs & friction during initial GitHub releases |
| 6 | **Build & CI:** GitHub Actions Native Runners (`ubuntu-latest`, `windows-latest`, `macos-latest`) + Nix Flake + vcpkg | Local cross-compile (`osxcross`, `MinGW`/`xwin`) | Cross-compiling macOS (`Metal`/`ScreenCaptureKit`) & Windows (`WinRT`/`WDK`) from Linux is too fragile |

---

## 4. Final Design

### 4.1 High-Level Architecture

```mermaid
flowchart TD
    UI["UI & Interactive Viewer (SDL3 + Dear ImGui)"]
    Core["vmoni-core (Pure C++20: DisplayManager, InputRouter, AppLauncher, Watchdog)"]
    IF["Platform Interfaces (IVirtualDisplay, IFrameCapture, IInputInjector, IAppLauncher)"]

    Linux["Linux / NixOS Backend (wlroots + XWayland + DMA-BUF)"]
    Win["Windows Backend (DXGI Duplication + IddCx VDD + SendInput + Win32)"]
    Mac["macOS Backend (Obj-C++: CGVirtualDisplay + ScreenCaptureKit + CGEvent)"]

    UI --> Core
    Core --> IF
    IF --> Linux
    IF --> Win
    IF --> Mac
```

- **UI & Interactive Viewer:** Built with **SDL3 + Dear ImGui**. SDL3 handles windowing, raw/relative mouse input (critical for gaming), and direct access to native graphics handles (Vulkan / D3D11 / Metal).
- **Core Engine (`vmoni-core`):** Pure C++20 with zero OS API dependencies. Manages virtual display lifecycle, resolution/FPS profiles, configuration, input mapping, and crash-cleanup watchdog.
- **Platform Layer:** Four *abstract interfaces* (`IVirtualDisplay`, `IFrameCapture`, `IInputInjector`, `IAppLauncher`) implemented separately per OS.

---

### 4.2 Platform Backend Components

| Component | Linux & NixOS (`src/platform/linux/`) | Windows (`src/platform/windows/`) | macOS (`src/platform/macos/`, `.mm`) |
|---|---|---|---|
| **Virtual Display** | Nested Wayland compositor (`wlroots`) + XWayland (user-space) | Windowed `IsolatedApp` mode + `IddCx` driver bridge (`ParsecVDD` IOCTL / `MttVDD` / `SudoVDA`) for `ExtendedOS` | `CGVirtualDisplay` (CoreGraphics, macOS 12+) |
| **GPU Capture** | DMA-BUF fd → `VkImage` (zero-copy) | DXGI Desktop Duplication (D3D11 staging) with `BitBlt` / `PrintWindow` fallback + `CursorOverlay` | `ScreenCaptureKit` (`SCStream`) → `IOSurface` / `MTLTexture` |
| **Input Injection** | Direct Wayland seat events (`wlr_seat`) | `SendInput` (absolute & relative mapping to `HMONITOR`) | `CGEventPost` (mapped to virtual display coordinates) |
| **App Launcher** | Spawn child process with `WAYLAND_DISPLAY` / `DISPLAY` | `CreateProcess` + `SetWinEventHook` → `SetWindowPos` | `NSWorkspace` + `AXUIElement` window placement |

---

### 4.3 Data Flow & Performance Pipeline (60–120+ FPS)

1. **Zero-Copy GPU Frame Pipeline:**
   - GPU texture handles from the capture backend are bound directly to the SDL3 renderer without `memcpy` to CPU RAM.
   - Uses a **Latest-Frame (Mailbox)** policy: if a new frame arrives before the previous frame is rendered, the stale frame is discarded so input latency always stays under 1 frame.
2. **Interactive Input Routing:**
   - **Normal Mode (Desktop/Editing):** Pointer coordinates in the viewer viewport are normalized to the native resolution of the virtual display before being sent to `IInputInjector`.
   - **Pointer Lock Mode (Gaming/3D):** Uses `SDL_SetWindowRelativeMouseMode` to support 360° camera movement.
   - **Global Escape Hotkey:** A fixed key combination (e.g., `Right Ctrl + Alt`) is always intercepted at the SDL3 level to release focus/pointer lock immediately.
3. **Application Launch Flow:**
   - User selects an application & resolution profile → `DisplayManager` activates the virtual display → `AppLauncher` spawns the target process and routes its output/window to the virtual display.

---

### 4.4 Error Handling, Edge Cases & OS Permissions

- **Orphan/Ghost Monitor Prevention on Crash:**
  - Linux (`wlroots`) & macOS (`CGVirtualDisplay`) automatically clean up virtual displays when the process terminates.
  - Windows (`IddCx`) is protected by a **lightweight watchdog/heartbeat** to automatically *unplug* displays if the process terminates unexpectedly, plus a **"Reset All Virtual Displays"** button in the GUI.
- **Startup Pre-Flight Checks:**
  - Windows: Detect VDD driver + 1-click installation wizard (with UAC prompt).
  - macOS: Check *Screen Recording* & *Accessibility* permissions + direct button to *System Settings*.
  - Linux/NixOS: Check `/dev/dri/renderD*` (DRM/DMA-BUF) and the `Xwayland` binary with clear diagnostic messages.
- **Application & Resolution Edge Cases:**
  - *"Set Virtual Display as Temporary Primary"* option (auto-reverts when the app closes) for exclusive fullscreen games on Windows/macOS.
  - Validate resolution & refresh rate against GPU capability limits + *HiDPI / fractional scaling* support.

---

### 4.5 Repository Structure, Packaging & Testing Strategy

```text
v-moni/
├── CMakeLists.txt
├── flake.nix                # NixOS devShell & declarative package
├── vcpkg.json               # Windows/macOS dependencies (SDL3, ImGui, Catch2)
├── docs/
│   └── DESIGN.md            # This design document
├── src/
│   ├── main.cpp
│   ├── core/                # Pure C++20 (DisplayManager, InputRouter, Config, Watchdog)
│   ├── ui/                  # SDL3 + Dear ImGui (Dashboard, Interactive Viewer)
│   └── platform/
│       ├── interfaces.hpp   # IVirtualDisplay, IFrameCapture, IInputInjector, IAppLauncher
│       ├── linux/           # wlroots nested compositor + XWayland + DMA-BUF
│       ├── windows/         # DXGI Duplication + IddCx VDD bridge + SendInput + Win32
│       └── macos/           # Objective-C++ (CGVirtualDisplay + ScreenCaptureKit + CGEvent)
├── tests/                   # Unit tests (Catch2) with Mock Platform Backend
└── .github/workflows/
    ├── ci.yml               # Build & unit tests on 3 OSes on every push/PR
    └── release.yml          # Automatically build GitHub Releases artifacts per tag
```

- **Release Artifacts:**
  - **NixOS:** `flake.nix` (`nix run github:<user>/v-moni` & declarative package module).
  - **General Linux:** AppImage (built on `ubuntu-latest`).
  - **Windows:** `.exe` installer (NSIS/Inno Setup, MSVC + vcpkg on `windows-latest`) with VDD bundle/guide.
  - **macOS:** `.dmg` (Clang/Xcode on `macos-latest`, *ad-hoc signed* for initial releases, ready to upgrade to Apple Developer ID notarization).
- **Testing Strategy:**
  - **Unit Tests (Catch2 across 3-OS CI):** Test `vmoni-core` (state machine, resolution validation, input coordinate mapping, configuration) using a *Mock Backend*.
  - **Integration & Performance Checklist (Manual/Semi-automated):** Verify 60–120 FPS zero-copy, *pointer lock*, crash-cleanup, and app launcher on each OS before tagging a GitHub release.
