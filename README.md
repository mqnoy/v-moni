<p align="center">
  <img src="assets/v-moni.png" alt="v-moni icon" width="128" height="128" />
</p>

<h1 align="center">v-moni</h1>

<p align="center">
  Cross-platform GPU-accelerated virtual monitor manager with an interactive viewer and per-display application launcher, built in <strong>C++20 + CMake + SDL3 + Dear ImGui</strong>.
</p>

<p align="center">
  <img src="assets/main.png" alt="v-moni Studio Console" width="840" />
</p>

## Features

- **Custom Virtual Monitors:** Create and dynamically resize virtual displays with custom resolutions, refresh rates (60–120+ Hz), and HiDPI scaling.
- **Interactive GPU Viewer:** View and interact directly (mouse/keyboard + Pointer Lock for 3D/gaming) with a global Escape Hotkey (`Right Ctrl + Alt`).
- **Per-Display App Launcher:** Launch specific applications directly onto a target virtual display, with optional *Temporary Primary* auto-revert.
- **Pre-Flight Diagnostics & Crash Safety:** Startup checks per OS and automatic cleanup (`destroy_all_displays`) + *Emergency Reset All* button.
- **Cross-Platform + NixOS First-Class Support:**
  - **Linux & NixOS:** User-space nested Wayland compositor (`wlroots` + `Xwayland`), zero root/kernel modules required, DMA-BUF / RGBA mailbox capture, and `flake.nix`.
  - **Windows 10/11:** `IddCx` Virtual Display Driver bridge (VDD/SudoVDA) + DXGI Desktop Duplication (D3D11) + `SendInput` + Win32 window placement.
  - **macOS 12+:** Objective-C++ `CGVirtualDisplay` + `ScreenCaptureKit` (`IOSurface`/`MTLTexture`) + `CGEvent` + `AXUIElement`.

## Quick Start

### NixOS / Nix Flakes

```bash
# Enter development shell
nix develop

# Configure, build, and run tests
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure

# Run the application
./build/vmoni

# Or build declaratively via Nix
nix build
```

#### Enabling OS Extended 3rd Monitor (VKMS ConfigFS — All DEs/WMs) on NixOS

Import `v-moni.nixosModules.default` in your NixOS flake configuration and add your user to the `video` group:

```nix
{
  imports = [ v-moni.nixosModules.default ];
  services.v-moni.enable = true;
  users.users.<your-user>.extraGroups = [ "video" ];
}
```

Then in `v-moni`, choose **Display Mode → OS Extended Monitor (3rd Monitor via VKMS — All DE/WM)** to hotplug a real OS-level 3rd display visible in any desktop environment (GNOME, KDE, Hyprland, Sway, XFCE, i3).

### Windows (MSVC + vcpkg)

- **Isolated App Display** works out of the box with no external driver required.
- For **OS Extended Monitor**, install a signed open-source/free IddCx driver (recommended on Windows 10/11: `Parsec.ParsecVDD`):
   ```powershell
   winget install --id Parsec.ParsecVDD -e --accept-package-agreements --accept-source-agreements
   ```
   (Alternatively, run `scripts/install-windows-vdd.ps1` or click **Install VDD Driver (Admin)** in the `vmoni` Pre-Flight Checks panel.)
- Build and run tests (see [docs/WINDOWS_DEV.md](docs/WINDOWS_DEV.md) for full toolchain setup):
   ```powershell
   cmake -B build -G "Visual Studio 17 2022" -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
   cmake --build build --config Release
   ctest --test-dir build -C Release --output-on-failure
   ```

### macOS (Xcode Clang + vcpkg)

```bash
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build
ctest --test-dir build --output-on-failure
```

## Dependencies

### Core Libraries
- **[SDL3](https://github.com/libsdl-org/SDL)** (`zlib`) — Cross-platform windowing, input, and GPU rendering backend
- **[Dear ImGui](https://github.com/ocornut/imgui)** (`MIT`) — Immediate-mode GUI (`sdl3-binding`, `sdlrenderer3-binding`)
- **[nlohmann/json](https://github.com/nlohmann/json)** (`MIT`) — JSON configuration and serialization
- **[Catch2](https://github.com/catchorg/Catch2)** (`BSL-1.0`) — Unit testing framework

### Platform Backends
- **Linux & NixOS:** `wlroots` (`MIT`), `Xwayland`, Wayland / DMA-BUF, VKMS ConfigFS
- **Windows 10/11:** Windowed `IsolatedApp` capture (`PrintWindow`), `IddCx` Virtual Display Driver (`ParsecVDD` IOCTL / `MttVDD` / `SudoVDA`), DXGI Desktop Duplication + GDI `BitBlt` fallback, Win32 `SendInput` + `CursorOverlay`
- **macOS 12+:** `CGVirtualDisplay`, `ScreenCaptureKit`, `IOSurface` / `Metal`, `CGEvent`, `AXUIElement`

## Documentation

- [docs/DESIGN.md](docs/DESIGN.md) — Full architecture, platform backend details, data flow, and Decision Log.
- [docs/WINDOWS_DEV.md](docs/WINDOWS_DEV.md) — Windows 10/11 toolchain setup, IddCx VDD configuration, building, and troubleshooting.

## License

This project is licensed under the [MIT License](LICENSE).
