#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace vmoni {

using DisplayId = std::string;

struct Resolution {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t refresh_hz = 60;
    float scale = 1.0f;

    bool operator==(const Resolution &) const = default;
};

struct GpuDeviceInfo {
    std::string id;        // e.g. "/dev/dri/renderD128", DXGI LUID, or Metal registry ID
    std::string name;      // Human-readable label
    std::string driver;    // e.g. "i915", "nvidia", "amdgpu"
    std::string vendor_id; // e.g. "0x8086", "0x10de", "0x1002"
    std::string device_id; // e.g. "0x3e9b", "0x1f91"
    bool is_discrete = false;
};

enum class DisplayMode {
    IsolatedApp, // User-space nested compositor (wlroots + Interactive Viewer)
    ExtendedOS   // OS-level extended monitor (VKMS ConfigFS on Linux, VDD on Win, CGVirtualDisplay on macOS)
};

struct DisplayConfig {
    DisplayId id;
    std::string name;
    Resolution resolution;
    bool temporary_primary = false;
    std::string preferred_gpu_id; // Empty = Auto
    DisplayMode mode = DisplayMode::IsolatedApp;

    bool operator==(const DisplayConfig &) const = default;
};

enum class DisplayState { Stopped, Starting, Running, Error };

struct DisplayInfo {
    DisplayConfig config;
    DisplayState state = DisplayState::Stopped;
    std::string native_handle;
    std::string status_message;
};

struct PreflightCheck {
    std::string name;
    bool passed = false;
    bool required = true;
    std::string message;
    std::string action_hint;
};

enum class GpuHandleType { None, CpuRGBA, VulkanDmaBuf, D3D11Texture, MetalTexture };

struct CursorOverlay {
    bool visible = false;
    int32_t x = 0;
    int32_t y = 0;
    int32_t hotspot_x = 0;
    int32_t hotspot_y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool bitmap_updated = false;
    bool is_bgra = false;
    std::vector<uint8_t> pixels;
};

struct CapturedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint64_t frame_index = 0;
    int64_t timestamp_ns = 0;
    GpuHandleType handle_type = GpuHandleType::None;
    void *native_texture = nullptr;
    int dma_buf_fd = -1;
    uint32_t dma_buf_offset = 0;
    uint32_t dma_buf_fourcc = 0;
    uint64_t dma_buf_modifier = 0x00ffffffffffffffULL; // DRM_FORMAT_MOD_INVALID
    bool is_bgra = false;
    std::vector<uint8_t> cpu_rgba;
    CursorOverlay cursor;
};

struct MouseMoveEvent {
    float norm_x = 0.0f;
    float norm_y = 0.0f;
    float rel_dx = 0.0f;
    float rel_dy = 0.0f;
    bool relative_mode = false;
};

struct MouseButtonEvent {
    uint8_t button = 1; // 1=Left, 2=Middle, 3=Right
    bool pressed = false;
    float norm_x = 0.0f;
    float norm_y = 0.0f;
};

struct MouseWheelEvent {
    float dx = 0.0f;
    float dy = 0.0f;
};

struct KeyEvent {
    uint32_t scancode = 0;
    uint32_t keycode = 0;
    uint16_t modifiers = 0;
    bool pressed = false;
};

using InputEvent = std::variant<MouseMoveEvent, MouseButtonEvent, MouseWheelEvent, KeyEvent>;

struct LaunchRequest {
    std::string executable;
    std::vector<std::string> args;
    std::string working_dir;
    DisplayId target_display;
    bool set_temporary_primary = false;
    std::string preferred_gpu_id; // Empty = Auto
};

struct LaunchedProcess {
    uint64_t pid = 0;
    DisplayId target_display;
    std::string executable;
    bool running = false;
};

class IVirtualDisplay {
  public:
    virtual ~IVirtualDisplay() = default;

    [[nodiscard]] virtual std::string backend_name() const = 0;
    [[nodiscard]] virtual std::vector<PreflightCheck> run_preflight() = 0;
    [[nodiscard]] virtual std::vector<GpuDeviceInfo> list_gpus() const { return {}; }
    virtual Result<DisplayInfo> create_display(const DisplayConfig &config) = 0;
    virtual Result<DisplayInfo> update_resolution(const DisplayId &id, const Resolution &res) = 0;
    virtual Result<void> destroy_display(const DisplayId &id) = 0;
    virtual Result<void> destroy_all_displays() = 0;
    [[nodiscard]] virtual std::vector<DisplayInfo> list_displays() const = 0;
    virtual Result<void> set_temporary_primary(const DisplayId &id, bool enable) = 0;
};

class IFrameCapture {
  public:
    virtual ~IFrameCapture() = default;

    virtual Result<void> start(const DisplayId &id) = 0;
    virtual Result<void> stop(const DisplayId &id) = 0;
    [[nodiscard]] virtual std::optional<CapturedFrame> acquire_latest_frame(const DisplayId &id) = 0;
};

class IInputInjector {
  public:
    virtual ~IInputInjector() = default;

    virtual Result<void> send_input(const DisplayId &id, const InputEvent &event) = 0;
};

class IAppLauncher {
  public:
    virtual ~IAppLauncher() = default;

    virtual Result<LaunchedProcess> launch(const LaunchRequest &request) = 0;
    [[nodiscard]] virtual bool is_running(uint64_t pid) const = 0;
    virtual Result<void> terminate(uint64_t pid) = 0;
};

class IStartupManager {
  public:
    virtual ~IStartupManager() = default;

    [[nodiscard]] virtual bool is_supported() const = 0;
    [[nodiscard]] virtual bool is_enabled() const = 0;
    virtual Result<void> set_enabled(bool enable, const std::string &executable_path,
                                     const std::vector<std::string> &args = {}) = 0;
    [[nodiscard]] virtual std::filesystem::path startup_entry_path() const { return {}; }
};

struct PlatformBackend {
    std::unique_ptr<IVirtualDisplay> display;
    std::unique_ptr<IFrameCapture> capture;
    std::unique_ptr<IInputInjector> input;
    std::unique_ptr<IAppLauncher> launcher;
    std::unique_ptr<IStartupManager> startup;
};

PlatformBackend create_platform_backend();

} // namespace vmoni
