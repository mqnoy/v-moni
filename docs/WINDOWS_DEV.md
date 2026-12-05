# Windows Development Guide

This guide covers setting up a local Windows 10/11 build environment, configuring an **IddCx Virtual Display Driver (VDD)** for **OS Extended Monitor** mode, compiling **v-moni**, and running the Catch2 test suite.

## 1. Prerequisites & Toolchain Setup

Open **PowerShell as Administrator** and install CMake, Visual Studio 2022 Build Tools (or Visual Studio 2022 Community with the **Desktop development with C++** workload), and `vcpkg`:

```powershell
# 1. Install CMake and Visual Studio 2022 Build Tools (MSVC + Windows SDK)
winget install --id Kitware.CMake -e --accept-package-agreements --accept-source-agreements
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"

# 2. Clone and bootstrap vcpkg
git clone https://github.com/microsoft/vcpkg.git C:\vcpkg
C:\vcpkg\bootstrap-vcpkg.bat
```

Set `VCPKG_ROOT` in your PowerShell session (or permanently in Windows Environment Variables):

```powershell
$env:VCPKG_ROOT = "C:\vcpkg"
```

> **Note:** On first configure, `vcpkg` automatically builds the dependencies declared in [vcpkg.json](../vcpkg.json) (`sdl3`, `imgui`, `nlohmann-json`, `catch2`).

## 2. Display Modes & Windows IddCx Driver Setup

On Windows 10/11, **v-moni** supports two display modes:

- **Isolated App Display (`DisplayMode::IsolatedApp`):** Works out of the box with **no external driver required**. Launches applications via `CreateProcessW`, binds their main `HWND`, captures via `PrintWindow(..., PW_RENDERFULLCONTENT)` into a `CpuRGBA` (`BGRA`) framebuffer, and routes viewer input to the target window.
- **OS Extended Monitor (`DisplayMode::ExtendedOS`):** Exposes a real Windows monitor (`\\.\DISPLAYx`) using an **Indirect Display Driver (`IddCx`)**.

### Recommended Driver: Parsec Virtual Display Driver (`ParsecVDD`)

`Parsec.ParsecVDD` is signed, works reliably on both Windows 10 (`19041+`) and Windows 11, and automatically unplugs virtual monitors when the driver handle closes:

```powershell
winget install --id Parsec.ParsecVDD -e --accept-package-agreements --accept-source-agreements
```

### Alternative Driver: `Virtual-Display-Driver` (`MttVDD`) / `SudoVDA`

You can also run the automated UAC-elevated script from PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\install-windows-vdd.ps1
```

Or click **Install VDD Driver (Admin)** in the **Pre-Flight Checks** panel inside `vmoni.exe`, then click **Re-run Pre-flight**.

## 3. Configure, Build & Test

From the repository root (in a PowerShell prompt with `cmake` and `VCPKG_ROOT` set):

```powershell
cmake -B build -G "Visual Studio 17 2022" -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

To run the application:

```powershell
.\build\Release\vmoni.exe
```

## 4. Windows Backend Architecture & Key Files

- [src/platform/windows/windows_backend.hpp](../src/platform/windows/windows_backend.hpp) & [src/platform/windows/windows_backend.cpp](../src/platform/windows/windows_backend.cpp):
  - `WindowsVirtualDisplay`:
    - Driver detection via named pipes (`\\.\pipe\MTTVirtualDisplayPipe`, `SudoVDA`, `MttVDD`, `vmoni_vdd`), device symlinks, `EnumDisplayDevicesW`, and `SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, ...)`.
    - `ParsecVDD` IOCTL integration (`{00b41627-04c4-429e-a26e-0265cf50c8fa}`, `kIoctlParsecVddAdd` / `kIoctlParsecVddRemove` / `kIoctlParsecVddUpdate` kept alive on a **500 ms** watchdog tick).
    - `MttVDD` (`SETDISPLAYCOUNT <N>` UTF-16LE pipe commands) and generic JSON/IOCTL VDD fallback.
    - Clean separation between `DisplayMode::IsolatedApp` (windowed isolation) and `DisplayMode::ExtendedOS` (VDD monitor hotplug + `set_temporary_primary`).
  - `WindowsFrameCapture`:
    - `IsolatedApp`: `isolated_capture_loop()` using `PrintWindow(..., PW_RENDERFULLCONTENT)` into a `DIBSection` (`CpuRGBA`, `is_bgra = true`).
    - `ExtendedOS`: `init_dxgi_for_session()` (with 1.5s DWM attachment retry) + `D3D11_USAGE_STAGING` readback in `capture_loop()`, automatically falling back to `desktop_region_capture_loop()` (`BitBlt(..., SRCCOPY)`) when `IDXGIOutput1::DuplicateOutput` is unavailable (e.g. hybrid Intel/NVIDIA adapters).
    - **Cursor Overlay (`CursorOverlay`):** `extract_cursor_bitmap()` + `populate_cursor_overlay()` capture `GetCursorInfo` + `DrawIconEx` (with dual black/white alpha reconstruction for legacy monochrome/XOR cursors) and fall back to per-display virtual cursor coordinates in Normal & Pointer Lock modes.
  - `WindowsInputInjector`: Win32 `SendInput` mapped to virtual desktop coordinates (`MOUSEEVENTF_VIRTUALDESK`). In Normal Mode, mouse moves update the viewer's virtual cursor without stealing the host cursor from the viewer window, and clicks restore `SetCursorPos` after targeting the virtual monitor.
  - `WindowsAppLauncher`: `CreateProcessW` process launcher that binds main `HWND`s (`!WS_EX_TOOLWINDOW`, `>= 50x50`) in `IsolatedApp` mode or places windows on the virtual `HMONITOR` bounds in `ExtendedOS` mode.
- [src/ui/app_ui.cpp](../src/ui/app_ui.cpp): Includes the Windows-only **Install VDD Driver (Admin)** button in `render_imgui_preflight_section()`.
- [src/ui/skeuo_theme.hpp](../src/ui/skeuo_theme.hpp): Supports both Dear ImGui `< 1.91` (`ImGuiCol_TabActive`) and `>= 1.91` (`ImGuiCol_TabSelected`, e.g. vcpkg `1.93.1`).
- [src/core/system_monitor.cpp](../src/core/system_monitor.cpp): Windows GPU telemetry via `DXGI 1.4` (`IDXGIAdapter3::QueryVideoMemoryInfo`), `PDH` `\GPU Engine(*)\Utilization Percentage`, and silent `nvidia-smi.exe` (`CREATE_NO_WINDOW`).
- [scripts/install-windows-vdd.ps1](../scripts/install-windows-vdd.ps1): Standalone UAC-elevated VDD + `Root\MttVDD` device node installer.
- [.github/workflows/release.yml](../.github/workflows/release.yml): Bundles signed `Virtual-Display-Driver` into `drivers/vdd/` for the Windows `.zip` and NSIS `.exe` installer.

## 5. Troubleshooting

- **`MttVDD` (`26.12.3`) crashes (`Code 43` / `0xc0000005` in `mttvdd.dll`) on Windows 10 `19041`:**
  Install `Parsec.ParsecVDD` instead (`winget install --id Parsec.ParsecVDD -e --accept-package-agreements --accept-source-agreements`). `v-moni` prefers `ParsecVDD` automatically when present.
- **No IddCx driver installed:**
  **Isolated App Display** works without any driver. For **OS Extended Monitor**, install `Parsec.ParsecVDD` and verify with:
  ```powershell
  Get-PnpDevice -Class Display | Select-Object Status, FriendlyName, InstanceId
  ```
- **Build failures with `LNK1104: cannot open file '...\vmoni.exe'`:**
  Close any running `vmoni.exe` instance before running `cmake --build build --config Release`.
- **Compiler warnings:** `vmoni_core` compiles with `/W4 /permissive-` on MSVC. Keep all changes warning-free.
