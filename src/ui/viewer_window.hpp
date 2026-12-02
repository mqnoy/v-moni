#pragma once

#include "platform/interfaces.hpp"

#include <SDL3/SDL.h>

#include <chrono>
#include <cstdint>
#include <string>

namespace vmoni::ui {

struct ViewerStats {
    double fps = 0.0;
    double latency_ms = 0.0;
    uint64_t total_frames = 0;
    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    GpuHandleType last_handle_type = GpuHandleType::None;
};

class ViewerWindow {
  public:
    ViewerWindow(DisplayInfo display_info, IInputInjector *input_injector);
    ~ViewerWindow();

    ViewerWindow(const ViewerWindow &) = delete;
    ViewerWindow &operator=(const ViewerWindow &) = delete;
    ViewerWindow(ViewerWindow &&) = delete;
    ViewerWindow &operator=(ViewerWindow &&) = delete;

    [[nodiscard]] bool init();
    void close();

    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] SDL_WindowID window_id() const noexcept { return window_id_; }
    [[nodiscard]] const DisplayId &display_id() const noexcept { return display_info_.config.id; }
    [[nodiscard]] const DisplayInfo &display_info() const noexcept { return display_info_; }

    void update_display_info(const DisplayInfo &info);

    /// Returns true if the event belonged to this viewer window and was handled.
    bool handle_event(const SDL_Event &event);

    /// Uploads a newly captured frame (CpuRGBA or native GPU texture hook).
    void submit_frame(const CapturedFrame &frame);

    /// Renders the latest frame and optional FPS/latency HUD overlay.
    void render();

    void set_pointer_lock(bool enabled);
    void toggle_pointer_lock() { set_pointer_lock(!pointer_lock_); }
    [[nodiscard]] bool is_pointer_locked() const noexcept { return pointer_lock_; }

    void set_show_overlay(bool show) noexcept { show_overlay_ = show; }
    [[nodiscard]] bool show_overlay() const noexcept { return show_overlay_; }

    [[nodiscard]] ViewerStats stats() const noexcept { return stats_; }

    /// Checks if the given key event triggers the global Right Ctrl + Alt escape hotkey.
    [[nodiscard]] static bool is_escape_hotkey(const SDL_KeyboardEvent &key_event) noexcept;

  private:
    bool ensure_streaming_texture(uint32_t width, uint32_t height, bool is_bgra);
    bool try_import_native_gpu_texture(const CapturedFrame &frame);
    [[nodiscard]] SDL_FRect compute_viewport_rect() const;
    bool map_window_point_to_normalized(float win_x, float win_y, float &norm_x, float &norm_y) const;
    void update_window_title();
    void render_placeholder(const SDL_FRect &viewport);
    void render_overlay();

    DisplayInfo display_info_;
    IInputInjector *input_injector_ = nullptr;

    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    SDL_Texture *texture_ = nullptr;
    SDL_WindowID window_id_ = 0;

    uint32_t texture_width_ = 0;
    uint32_t texture_height_ = 0;
    bool texture_is_bgra_ = false;
    bool texture_is_dmabuf_ = false;
    uint32_t dmabuf_gl_tex_ = 0;
    SDL_Texture *dmabuf_src_tex_ = nullptr;
    SDL_Texture *cursor_texture_ = nullptr;
    uint32_t cursor_tex_w_ = 0;
    uint32_t cursor_tex_h_ = 0;
    bool cursor_tex_bgra_ = false;
    bool cursor_visible_ = false;
    int32_t cursor_x_ = 0;
    int32_t cursor_y_ = 0;
    int32_t cursor_hotspot_x_ = 0;
    int32_t cursor_hotspot_y_ = 0;
    void *active_egl_display_ = nullptr;
    void *active_egl_image_ = nullptr;
    bool has_frame_ = false;
    bool open_ = false;
    bool pointer_lock_ = false;
    bool show_overlay_ = true;

    float last_norm_x_ = 0.5f;
    float last_norm_y_ = 0.5f;

    ViewerStats stats_{};
    std::chrono::steady_clock::time_point fps_window_start_{};
    uint64_t fps_window_frames_ = 0;
    std::string last_native_hook_note_;
};

} // namespace vmoni::ui
