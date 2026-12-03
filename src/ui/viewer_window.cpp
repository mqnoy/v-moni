#include "ui/viewer_window.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(VMONI_HAS_EGL_DMABUF)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <drm_fourcc.h>
#include <unistd.h>
#ifndef GL_GLEXT_PROTOTYPES
typedef void (*PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)(GLenum target, void *image);
#endif
#endif

namespace vmoni::ui {

namespace {

uint8_t map_sdl_mouse_button(uint8_t sdl_button) {
    switch (sdl_button) {
    case SDL_BUTTON_LEFT:
        return 1;
    case SDL_BUTTON_MIDDLE:
        return 2;
    case SDL_BUTTON_RIGHT:
        return 3;
    case SDL_BUTTON_X1:
        return 4;
    case SDL_BUTTON_X2:
        return 5;
    default:
        return sdl_button;
    }
}

const char *gpu_handle_type_name(GpuHandleType type) {
    switch (type) {
    case GpuHandleType::None:
        return "None";
    case GpuHandleType::CpuRGBA:
        return "CpuRGBA";
    case GpuHandleType::VulkanDmaBuf:
        return "VulkanDmaBuf";
    case GpuHandleType::D3D11Texture:
        return "D3D11Texture";
    case GpuHandleType::MetalTexture:
        return "MetalTexture";
    }
    return "Unknown";
}

} // namespace

ViewerWindow::ViewerWindow(DisplayInfo display_info, IInputInjector *input_injector)
    : display_info_(std::move(display_info)), input_injector_(input_injector),
      fps_window_start_(std::chrono::steady_clock::now()) {}

ViewerWindow::~ViewerWindow() { close(); }

bool ViewerWindow::init() {
    if (open_) {
        return true;
    }

    const uint32_t src_w = std::max<uint32_t>(display_info_.config.resolution.width, 320u);
    const uint32_t src_h = std::max<uint32_t>(display_info_.config.resolution.height, 240u);

    // Fit initial viewer window comfortably on a typical desktop while preserving aspect ratio.
    int win_w = static_cast<int>(src_w);
    int win_h = static_cast<int>(src_h);
    constexpr int kMaxInitW = 1280;
    constexpr int kMaxInitH = 720;
    if (win_w > kMaxInitW || win_h > kMaxInitH) {
        const double sx = static_cast<double>(kMaxInitW) / static_cast<double>(win_w);
        const double sy = static_cast<double>(kMaxInitH) / static_cast<double>(win_h);
        const double s = std::min(sx, sy);
        win_w = std::max(320, static_cast<int>(std::round(win_w * s)));
        win_h = std::max(240, static_cast<int>(std::round(win_h * s)));
    }

    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    window_ = SDL_CreateWindow("v-moni Viewer", win_w, win_h, flags);
    if (!window_) {
        return false;
    }

#if defined(VMONI_HAS_EGL_DMABUF)
    // Prefer OpenGL/GLES2 renderer on Linux so SDL3 holds an active EGL context for zero-copy DMA-BUF import.
    renderer_ = SDL_CreateRenderer(window_, "opengl");
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, "opengles2");
    }
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, nullptr);
    }
#else
    renderer_ = SDL_CreateRenderer(window_, nullptr);
#endif
    if (!renderer_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }

    // Wayland compositors already present tear-free per wl_surface commit; disabling blocking VSync
    // avoids 60 -> 30 FPS halving when two windows share the main loop.
    SDL_SetRenderVSync(renderer_, 0);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

    window_id_ = SDL_GetWindowID(window_);
    open_ = true;
    fps_window_start_ = std::chrono::steady_clock::now();
    fps_window_frames_ = 0;

    update_window_title();
    return true;
}

void ViewerWindow::close() {
    if (pointer_lock_ && window_) {
        SDL_SetWindowRelativeMouseMode(window_, false);
        pointer_lock_ = false;
    }
    if (cursor_texture_) {
        SDL_DestroyTexture(cursor_texture_);
        cursor_texture_ = nullptr;
    }
    cursor_tex_w_ = 0;
    cursor_tex_h_ = 0;
    cursor_visible_ = false;
    if (dmabuf_src_tex_) {
        SDL_DestroyTexture(dmabuf_src_tex_);
        dmabuf_src_tex_ = nullptr;
    }
    if (texture_) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
#if defined(VMONI_HAS_EGL_DMABUF)
    if (active_egl_image_ != nullptr && active_egl_display_ != nullptr) {
        static auto fn_destroy_img =
            reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        if (fn_destroy_img) {
            fn_destroy_img(active_egl_display_, active_egl_image_);
        }
        active_egl_image_ = nullptr;
        active_egl_display_ = nullptr;
    }
    if (dmabuf_gl_tex_ != 0 && renderer_) {
        SDL_FlushRenderer(renderer_);
        GLuint tex = static_cast<GLuint>(dmabuf_gl_tex_);
        glDeleteTextures(1, &tex);
        dmabuf_gl_tex_ = 0;
    }
#endif
    texture_is_dmabuf_ = false;
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    window_id_ = 0;
    texture_width_ = 0;
    texture_height_ = 0;
    has_frame_ = false;
    open_ = false;
}

void ViewerWindow::update_display_info(const DisplayInfo &info) {
    display_info_ = info;
    if (open_) {
        update_window_title();
    }
}

void ViewerWindow::set_pointer_lock(bool enabled) {
    if (!open_ || !window_) {
        pointer_lock_ = false;
        return;
    }
    if (pointer_lock_ == enabled) {
        return;
    }
    if (SDL_SetWindowRelativeMouseMode(window_, enabled)) {
        pointer_lock_ = enabled;
        update_window_title();
    }
}

bool ViewerWindow::is_escape_hotkey(const SDL_KeyboardEvent &key_event) noexcept {
    if (!key_event.down) {
        return false;
    }
    const bool rctrl_held = (key_event.mod & SDL_KMOD_RCTRL) != 0 || key_event.scancode == SDL_SCANCODE_RCTRL;
    const bool alt_held = (key_event.mod & SDL_KMOD_ALT) != 0 || key_event.scancode == SDL_SCANCODE_LALT ||
                          key_event.scancode == SDL_SCANCODE_RALT;
    return rctrl_held && alt_held;
}

bool ViewerWindow::handle_event(const SDL_Event &event) {
    if (!open_) {
        return false;
    }

    switch (event.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event.window.windowID == window_id_) {
            close();
            return true;
        }
        return false;

    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (event.window.windowID == window_id_) {
            if (pointer_lock_) {
                set_pointer_lock(false);
            }
            return true;
        }
        return false;

    case SDL_EVENT_WINDOW_RESIZED:
        return event.window.windowID == window_id_;

    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        if (event.key.windowID != window_id_) {
            return false;
        }

        // Global Escape Hotkey (Right Ctrl + Alt) is ALWAYS intercepted at the SDL3 layer.
        if (event.type == SDL_EVENT_KEY_DOWN && is_escape_hotkey(event.key)) {
            if (pointer_lock_) {
                set_pointer_lock(false);
            }
            return true;
        }

        if (input_injector_) {
            KeyEvent key_ev{};
            key_ev.scancode = static_cast<uint32_t>(event.key.scancode);
            key_ev.keycode = static_cast<uint32_t>(event.key.key);
            key_ev.modifiers = static_cast<uint16_t>(event.key.mod);
            key_ev.pressed = (event.type == SDL_EVENT_KEY_DOWN);
            (void)input_injector_->send_input(display_info_.config.id, key_ev);
        }
        return true;
    }

    case SDL_EVENT_MOUSE_MOTION: {
        if (event.motion.windowID != window_id_) {
            return false;
        }
        if (!input_injector_) {
            return true;
        }

        MouseMoveEvent move_ev{};
        if (pointer_lock_) {
            move_ev.relative_mode = true;
            move_ev.rel_dx = event.motion.xrel;
            move_ev.rel_dy = event.motion.yrel;
            move_ev.norm_x = last_norm_x_;
            move_ev.norm_y = last_norm_y_;
        } else {
            float nx = last_norm_x_;
            float ny = last_norm_y_;
            if (map_window_point_to_normalized(event.motion.x, event.motion.y, nx, ny)) {
                last_norm_x_ = nx;
                last_norm_y_ = ny;
            }
            move_ev.relative_mode = false;
            move_ev.norm_x = last_norm_x_;
            move_ev.norm_y = last_norm_y_;
            move_ev.rel_dx = event.motion.xrel;
            move_ev.rel_dy = event.motion.yrel;
        }
        (void)input_injector_->send_input(display_info_.config.id, move_ev);
        return true;
    }

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (event.button.windowID != window_id_) {
            return false;
        }
        if (!input_injector_) {
            return true;
        }

        if (!pointer_lock_) {
            float nx = last_norm_x_;
            float ny = last_norm_y_;
            if (map_window_point_to_normalized(event.button.x, event.button.y, nx, ny)) {
                last_norm_x_ = nx;
                last_norm_y_ = ny;
            }
        }

        MouseButtonEvent btn_ev{};
        btn_ev.button = map_sdl_mouse_button(event.button.button);
        btn_ev.pressed = (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        btn_ev.norm_x = last_norm_x_;
        btn_ev.norm_y = last_norm_y_;
        (void)input_injector_->send_input(display_info_.config.id, btn_ev);
        return true;
    }

    case SDL_EVENT_MOUSE_WHEEL: {
        if (event.wheel.windowID != window_id_) {
            return false;
        }
        if (input_injector_) {
            MouseWheelEvent wheel_ev{};
            wheel_ev.dx = event.wheel.x;
            wheel_ev.dy = event.wheel.y;
            (void)input_injector_->send_input(display_info_.config.id, wheel_ev);
        }
        return true;
    }

    default:
        return false;
    }
}

bool ViewerWindow::ensure_streaming_texture(uint32_t width, uint32_t height, bool is_bgra) {
    if (!renderer_ || width == 0 || height == 0) {
        return false;
    }
    if (texture_ && !texture_is_dmabuf_ && texture_width_ == width && texture_height_ == height &&
        texture_is_bgra_ == is_bgra) {
        return true;
    }
    if (dmabuf_src_tex_) {
        SDL_DestroyTexture(dmabuf_src_tex_);
        dmabuf_src_tex_ = nullptr;
    }
    if (texture_) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    texture_is_dmabuf_ = false;
#if defined(VMONI_HAS_EGL_DMABUF)
    if (active_egl_image_ != nullptr && active_egl_display_ != nullptr) {
        static auto fn_destroy_img =
            reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        if (fn_destroy_img) {
            fn_destroy_img(active_egl_display_, active_egl_image_);
        }
        active_egl_image_ = nullptr;
        active_egl_display_ = nullptr;
    }
    if (dmabuf_gl_tex_ != 0 && renderer_) {
        SDL_FlushRenderer(renderer_);
        GLuint tex = static_cast<GLuint>(dmabuf_gl_tex_);
        glDeleteTextures(1, &tex);
        dmabuf_gl_tex_ = 0;
    }
#endif
    texture_is_dmabuf_ = false;

    texture_ = SDL_CreateTexture(renderer_, is_bgra ? SDL_PIXELFORMAT_BGRX32 : SDL_PIXELFORMAT_RGBA32,
                                 SDL_TEXTUREACCESS_STREAMING, static_cast<int>(width), static_cast<int>(height));
    if (!texture_) {
        texture_width_ = 0;
        texture_height_ = 0;
        return false;
    }

    SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR);
    texture_width_ = width;
    texture_height_ = height;
    texture_is_bgra_ = is_bgra;
    return true;
}

bool ViewerWindow::try_import_native_gpu_texture(const CapturedFrame &frame) {
    if (!renderer_ || frame.width == 0 || frame.height == 0) {
        return false;
    }

    // Hook for platform-native zero-copy GPU texture handles via SDL3 texture properties.
    // Backends may supply a Vulkan/D3D11/Metal texture handle; if the active SDL_Renderer
    // driver matches, SDL_CreateTextureWithProperties can wrap it without CPU copies.
    SDL_PropertiesID props = SDL_CreateProperties();
    if (props == 0) {
        return false;
    }

    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA32);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, static_cast<Sint64>(frame.width));
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, static_cast<Sint64>(frame.height));

    bool configured = false;
    switch (frame.handle_type) {
    case GpuHandleType::D3D11Texture:
        if (frame.native_texture != nullptr) {
            SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_D3D11_TEXTURE_POINTER, frame.native_texture);
            configured = true;
        }
        break;
    case GpuHandleType::MetalTexture:
        if (frame.native_texture != nullptr) {
            SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER, frame.native_texture);
            configured = true;
        }
        break;
    case GpuHandleType::VulkanDmaBuf: {
#if defined(VMONI_HAS_EGL_DMABUF)
        if (frame.dma_buf_fd >= 0) {
            // Force SDL3 to make ViewerWindow's OpenGL/EGL context current (a bare FlushRenderer
            // is a no-op if no draw command is queued, leaving Manager's GL context current!).
            SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
            SDL_RenderClear(renderer_);
            SDL_FlushRenderer(renderer_);
            EGLDisplay egl_dpy = eglGetCurrentDisplay();
            static auto fn_create_img =
                reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
            static auto fn_destroy_img =
                reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
            static auto fn_bind_tex = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
                eglGetProcAddress("glEGLImageTargetTexture2DOES"));

            bool dmabuf_ok = false;
            if (egl_dpy != EGL_NO_DISPLAY && fn_create_img && fn_destroy_img && fn_bind_tex) {
                const uint32_t fourcc = frame.dma_buf_fourcc != 0 ? frame.dma_buf_fourcc : DRM_FORMAT_XRGB8888;
                EGLint attribs[24];
                int ai = 0;
                attribs[ai++] = EGL_WIDTH;
                attribs[ai++] = static_cast<EGLint>(frame.width);
                attribs[ai++] = EGL_HEIGHT;
                attribs[ai++] = static_cast<EGLint>(frame.height);
                attribs[ai++] = EGL_LINUX_DRM_FOURCC_EXT;
                attribs[ai++] = static_cast<EGLint>(fourcc);
                attribs[ai++] = EGL_DMA_BUF_PLANE0_FD_EXT;
                attribs[ai++] = frame.dma_buf_fd;
                attribs[ai++] = EGL_DMA_BUF_PLANE0_OFFSET_EXT;
                attribs[ai++] = static_cast<EGLint>(frame.dma_buf_offset);
                attribs[ai++] = EGL_DMA_BUF_PLANE0_PITCH_EXT;
                attribs[ai++] = static_cast<EGLint>(frame.stride > 0 ? frame.stride : frame.width * 4u);
                if (frame.dma_buf_modifier != DRM_FORMAT_MOD_INVALID) {
                    attribs[ai++] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
                    attribs[ai++] = static_cast<EGLint>(frame.dma_buf_modifier & 0xFFFFFFFFu);
                    attribs[ai++] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
                    attribs[ai++] = static_cast<EGLint>((frame.dma_buf_modifier >> 32) & 0xFFFFFFFFu);
                }
                attribs[ai++] = EGL_NONE;

                EGLImageKHR img = fn_create_img(egl_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attribs);
                if (img != EGL_NO_IMAGE_KHR) {
                    if (!texture_is_dmabuf_ || dmabuf_gl_tex_ == 0 || !dmabuf_src_tex_ || !texture_ ||
                        texture_width_ != frame.width || texture_height_ != frame.height) {
                        if (dmabuf_src_tex_) {
                            SDL_DestroyTexture(dmabuf_src_tex_);
                            dmabuf_src_tex_ = nullptr;
                        }
                        if (texture_) {
                            SDL_DestroyTexture(texture_);
                            texture_ = nullptr;
                        }
                        if (dmabuf_gl_tex_ != 0) {
                            GLuint old_tex = static_cast<GLuint>(dmabuf_gl_tex_);
                            glDeleteTextures(1, &old_tex);
                            dmabuf_gl_tex_ = 0;
                        }
                        GLuint new_tex = 0;
                        glGenTextures(1, &new_tex);
                        glBindTexture(GL_TEXTURE_2D, new_tex);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                        dmabuf_gl_tex_ = static_cast<uint32_t>(new_tex);

                        const char *rname = SDL_GetRendererName(renderer_);
                        const bool is_gles2 = (rname && std::strcmp(rname, "opengles2") == 0);
                        SDL_SetNumberProperty(props,
                                              is_gles2 ? SDL_PROP_TEXTURE_CREATE_OPENGLES2_TEXTURE_NUMBER
                                                       : SDL_PROP_TEXTURE_CREATE_OPENGL_TEXTURE_NUMBER,
                                              static_cast<Sint64>(dmabuf_gl_tex_));
                        dmabuf_src_tex_ = SDL_CreateTextureWithProperties(renderer_, props);
                        // Create an owned VRAM render target to snapshot each DMA-BUF frame
                        // via GPU-to-GPU blit so Mutter overwriting its swapchain never flickers.
                        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                                     static_cast<int>(frame.width), static_cast<int>(frame.height));
                        if (dmabuf_src_tex_ && texture_) {
                            texture_width_ = frame.width;
                            texture_height_ = frame.height;
                            texture_is_dmabuf_ = true;
                            SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR);
                        }
                    }

                    if (dmabuf_src_tex_ && texture_ && dmabuf_gl_tex_ != 0) {
                        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(dmabuf_gl_tex_));
                        fn_bind_tex(GL_TEXTURE_2D, img);
                        glBindTexture(GL_TEXTURE_2D, 0);

                        // GPU-to-GPU VRAM copy into ViewerWindow's owned render target
                        SDL_SetRenderTarget(renderer_, texture_);
                        SDL_RenderTexture(renderer_, dmabuf_src_tex_, nullptr, nullptr);
                        SDL_SetRenderTarget(renderer_, nullptr);
                        SDL_FlushRenderer(renderer_);
                        glFlush();

                        dmabuf_ok = true;
                        last_native_hook_note_.clear();
                    }
                    fn_destroy_img(egl_dpy, img);
                } else {
                    last_native_hook_note_ = "eglCreateImageKHR failed for DMA-BUF";
                }
            }
            ::close(frame.dma_buf_fd);
            SDL_DestroyProperties(props);
            return dmabuf_ok;
        }
#endif
        last_native_hook_note_ = "Vulkan DMA-BUF fd=" + std::to_string(frame.dma_buf_fd);
        break;
    }
    default:
        break;
    }

    SDL_Texture *imported = nullptr;
    if (configured) {
        imported = SDL_CreateTextureWithProperties(renderer_, props);
        if (imported) {
            if (texture_) {
                SDL_DestroyTexture(texture_);
            }
            texture_ = imported;
            texture_width_ = frame.width;
            texture_height_ = frame.height;
            SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR);
            last_native_hook_note_.clear();
        } else {
            last_native_hook_note_ = std::string("Native texture import fallback: ") + SDL_GetError();
        }
    }

    SDL_DestroyProperties(props);
    return imported != nullptr;
}

void ViewerWindow::submit_frame(const CapturedFrame &frame) {
    if (!open_ || !renderer_ || frame.width == 0 || frame.height == 0) {
        return;
    }

    const bool cursor_only = (frame.handle_type == GpuHandleType::None && frame.cpu_rgba.empty());
    if (!cursor_only) {
        stats_.frame_width = frame.width;
        stats_.frame_height = frame.height;
        stats_.last_handle_type = frame.handle_type;

        bool uploaded = false;
        if (frame.handle_type == GpuHandleType::VulkanDmaBuf || frame.handle_type == GpuHandleType::D3D11Texture ||
            frame.handle_type == GpuHandleType::MetalTexture) {
            uploaded = try_import_native_gpu_texture(frame);
        }

        if (!uploaded && !frame.cpu_rgba.empty()) {
            if (ensure_streaming_texture(frame.width, frame.height, frame.is_bgra)) {
                const uint32_t min_stride = frame.width * 4u;
                const uint32_t src_stride = (frame.stride >= min_stride) ? frame.stride : min_stride;
                const size_t required_bytes = static_cast<size_t>(src_stride) * frame.height;
                if (frame.cpu_rgba.size() >= required_bytes) {
                    if (SDL_UpdateTexture(texture_, nullptr, frame.cpu_rgba.data(), static_cast<int>(src_stride))) {
                        uploaded = true;
                    }
                }
            }
        }

        if (uploaded) {
            has_frame_ = true;
        }
    }

    // Update hardware cursor overlay from SPA_META_Cursor metadata (GNOME Mutter DMA-BUF)
    cursor_visible_ = frame.cursor.visible;
    cursor_x_ = frame.cursor.x;
    cursor_y_ = frame.cursor.y;
    cursor_hotspot_x_ = frame.cursor.hotspot_x;
    cursor_hotspot_y_ = frame.cursor.hotspot_y;
    if ((frame.cursor.bitmap_updated || !cursor_texture_) && frame.cursor.width > 0 && frame.cursor.height > 0 &&
        frame.cursor.pixels.size() >= static_cast<size_t>(frame.cursor.width) * frame.cursor.height * 4u) {
        if (!cursor_texture_ || cursor_tex_w_ != frame.cursor.width || cursor_tex_h_ != frame.cursor.height ||
            cursor_tex_bgra_ != frame.cursor.is_bgra) {
            if (cursor_texture_) {
                SDL_DestroyTexture(cursor_texture_);
            }
            cursor_texture_ =
                SDL_CreateTexture(renderer_, frame.cursor.is_bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32,
                                  SDL_TEXTUREACCESS_STREAMING, static_cast<int>(frame.cursor.width),
                                  static_cast<int>(frame.cursor.height));
            if (cursor_texture_) {
                SDL_SetTextureBlendMode(cursor_texture_, SDL_BLENDMODE_BLEND);
                cursor_tex_w_ = frame.cursor.width;
                cursor_tex_h_ = frame.cursor.height;
                cursor_tex_bgra_ = frame.cursor.is_bgra;
            }
        }
        if (cursor_texture_) {
            SDL_UpdateTexture(cursor_texture_, nullptr, frame.cursor.pixels.data(),
                              static_cast<int>(frame.cursor.width * 4u));
        }
    }

    if (cursor_only) {
        return;
    }

    // Update FPS & capture-to-submit latency metrics.
    stats_.total_frames++;
    fps_window_frames_++;

    const auto now = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(now - fps_window_start_).count();
    if (elapsed_sec >= 0.5) {
        stats_.fps = static_cast<double>(fps_window_frames_) / elapsed_sec;
        fps_window_start_ = now;
        fps_window_frames_ = 0;
    }

    if (frame.timestamp_ns > 0) {
        const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        const int64_t delta_ns = now_ns - frame.timestamp_ns;
        if (delta_ns >= 0 && delta_ns < 5'000'000'000LL) {
            stats_.latency_ms = static_cast<double>(delta_ns) / 1'000'000.0;
        }
    }
}

SDL_FRect ViewerWindow::compute_viewport_rect() const {
    int out_w = 0;
    int out_h = 0;
    if (renderer_) {
        SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    }
    if (out_w <= 0 || out_h <= 0) {
        return SDL_FRect{0.0f, 0.0f, 0.0f, 0.0f};
    }

    const float src_w = static_cast<float>(
        texture_width_ > 0 ? texture_width_ : std::max<uint32_t>(display_info_.config.resolution.width, 1u));
    const float src_h = static_cast<float>(
        texture_height_ > 0 ? texture_height_ : std::max<uint32_t>(display_info_.config.resolution.height, 1u));

    const float dst_w = static_cast<float>(out_w);
    const float dst_h = static_cast<float>(out_h);
    const float src_aspect = src_w / src_h;
    const float dst_aspect = dst_w / dst_h;

    SDL_FRect rect{};
    if (dst_aspect > src_aspect) {
        rect.h = dst_h;
        rect.w = dst_h * src_aspect;
        rect.x = (dst_w - rect.w) * 0.5f;
        rect.y = 0.0f;
    } else {
        rect.w = dst_w;
        rect.h = dst_w / src_aspect;
        rect.x = 0.0f;
        rect.y = (dst_h - rect.h) * 0.5f;
    }
    return rect;
}

bool ViewerWindow::map_window_point_to_normalized(float win_x, float win_y, float &norm_x, float &norm_y) const {
    if (!window_ || !renderer_) {
        return false;
    }

    int win_w = 0;
    int win_h = 0;
    int out_w = 0;
    int out_h = 0;
    SDL_GetWindowSize(window_, &win_w, &win_h);
    SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    if (win_w <= 0 || win_h <= 0 || out_w <= 0 || out_h <= 0) {
        return false;
    }

    // Convert logical window coordinates to renderer pixel coordinates (for HiDPI).
    const float scale_x = static_cast<float>(out_w) / static_cast<float>(win_w);
    const float scale_y = static_cast<float>(out_h) / static_cast<float>(win_h);
    const float px = win_x * scale_x;
    const float py = win_y * scale_y;

    const SDL_FRect vp = compute_viewport_rect();
    if (vp.w <= 0.0f || vp.h <= 0.0f) {
        return false;
    }

    norm_x = std::clamp((px - vp.x) / vp.w, 0.0f, 1.0f);
    norm_y = std::clamp((py - vp.y) / vp.h, 0.0f, 1.0f);
    return true;
}

void ViewerWindow::update_window_title() {
    if (!window_) {
        return;
    }
    const auto &cfg = display_info_.config;
    const std::string label = cfg.name.empty() ? cfg.id : cfg.name;
    std::string title = "v-moni Viewer — " + label + " (" + std::to_string(cfg.resolution.width) + "x" +
                        std::to_string(cfg.resolution.height) + "@" + std::to_string(cfg.resolution.refresh_hz) + "Hz)";
    if (pointer_lock_) {
        title += " [POINTER LOCKED — Right Ctrl+Alt to release]";
    }
    SDL_SetWindowTitle(window_, title.c_str());
}

void ViewerWindow::render_placeholder(const SDL_FRect &viewport) {
    // Recessed studio monitor standby screen
    SDL_SetRenderDrawColor(renderer_, 16, 18, 22, 255);
    SDL_RenderFillRect(renderer_, &viewport);

    // Physical inner bezel bevel
    SDL_SetRenderDrawColor(renderer_, 10, 12, 15, 255);
    SDL_RenderRect(renderer_, &viewport);
    const SDL_FRect inner{viewport.x + 2.0f, viewport.y + 2.0f, viewport.w - 4.0f, viewport.h - 4.0f};
    SDL_SetRenderDrawColor(renderer_, 42, 48, 58, 255);
    SDL_RenderRect(renderer_, &inner);

    const float cx = viewport.x + 28.0f;
    const float cy = viewport.y + 34.0f;
    SDL_SetRenderDrawColor(renderer_, 243, 156, 18, 255);
    SDL_RenderDebugText(renderer_, cx, cy, "[ STANDBY ]  NO SIGNAL");

    SDL_SetRenderDrawColor(renderer_, 215, 222, 234, 255);
    const std::string header =
        "Waiting for frames from: " +
        (display_info_.config.name.empty() ? display_info_.config.id : display_info_.config.name);
    SDL_RenderDebugText(renderer_, cx, cy + 20.0f, header.c_str());

    char res_buf[128];
    std::snprintf(res_buf, sizeof(res_buf), "Target: %ux%u @ %uHz (scale %.2fx) | Handle: %s",
                  display_info_.config.resolution.width, display_info_.config.resolution.height,
                  display_info_.config.resolution.refresh_hz, display_info_.config.resolution.scale,
                  gpu_handle_type_name(stats_.last_handle_type));
    SDL_SetRenderDrawColor(renderer_, 150, 160, 175, 255);
    SDL_RenderDebugText(renderer_, cx, cy + 38.0f, res_buf);

    if (!last_native_hook_note_.empty()) {
        SDL_SetRenderDrawColor(renderer_, 240, 190, 90, 255);
        SDL_RenderDebugText(renderer_, cx, cy + 56.0f, last_native_hook_note_.c_str());
    }
}

void ViewerWindow::render_overlay() {
    // Hardware OSD module with drop shadow & top bevel highlight
    const SDL_FRect shadow{12.0f, 12.0f, 446.0f, 56.0f};
    SDL_SetRenderDrawColor(renderer_, 6, 8, 10, 170);
    SDL_RenderFillRect(renderer_, &shadow);

    const SDL_FRect box{10.0f, 10.0f, 446.0f, 56.0f};
    SDL_SetRenderDrawColor(renderer_, 24, 27, 33, 225);
    SDL_RenderFillRect(renderer_, &box);
    SDL_SetRenderDrawColor(renderer_, 66, 73, 86, 255);
    SDL_RenderRect(renderer_, &box);

    // Status LED dot
    const SDL_FRect led{box.x + 12.0f, box.y + 13.0f, 8.0f, 8.0f};
    if (pointer_lock_) {
        SDL_SetRenderDrawColor(renderer_, 243, 156, 18, 255);
    } else {
        SDL_SetRenderDrawColor(renderer_, 46, 204, 113, 255);
    }
    SDL_RenderFillRect(renderer_, &led);

    char line1[160];
    std::snprintf(line1, sizeof(line1), "%ux%u | %.1f FPS | %.2f ms | %s",
                  stats_.frame_width > 0 ? stats_.frame_width : display_info_.config.resolution.width,
                  stats_.frame_height > 0 ? stats_.frame_height : display_info_.config.resolution.height, stats_.fps,
                  stats_.latency_ms, gpu_handle_type_name(stats_.last_handle_type));

    const char *mode_line = pointer_lock_ ? "Mode: POINTER LOCK (Right Ctrl + Alt to release)"
                                          : "Mode: Normal (Viewport Mapping) | Escape: Right Ctrl + Alt";

    SDL_SetRenderDrawColor(renderer_, 232, 236, 242, 255);
    SDL_RenderDebugText(renderer_, box.x + 28.0f, box.y + 13.0f, line1);
    SDL_SetRenderDrawColor(renderer_, pointer_lock_ ? 243 : 158, pointer_lock_ ? 180 : 210, pointer_lock_ ? 70 : 175,
                           255);
    SDL_RenderDebugText(renderer_, box.x + 12.0f, box.y + 34.0f, mode_line);
}

void ViewerWindow::render() {
    if (!open_ || !renderer_) {
        return;
    }

    SDL_SetRenderDrawColor(renderer_, 10, 12, 16, 255);
    SDL_RenderClear(renderer_);

    const SDL_FRect viewport = compute_viewport_rect();
    if (has_frame_ && texture_) {
        SDL_RenderTexture(renderer_, texture_, nullptr, &viewport);

        // Composite hardware cursor bitmap from SPA_META_Cursor on top of the DMA-BUF frame
        if (cursor_visible_ && texture_width_ > 0 && texture_height_ > 0) {
            const float sx = viewport.w / static_cast<float>(texture_width_);
            const float sy = viewport.h / static_cast<float>(texture_height_);
            if (cursor_texture_ && cursor_tex_w_ > 0 && cursor_tex_h_ > 0) {
                const SDL_FRect dst{
                    viewport.x + static_cast<float>(cursor_x_ - cursor_hotspot_x_) * sx,
                    viewport.y + static_cast<float>(cursor_y_ - cursor_hotspot_y_) * sy,
                    static_cast<float>(cursor_tex_w_) * sx,
                    static_cast<float>(cursor_tex_h_) * sy,
                };
                SDL_RenderTexture(renderer_, cursor_texture_, nullptr, &dst);
            } else {
                const float cx = viewport.x + static_cast<float>(cursor_x_) * sx;
                const float cy = viewport.y + static_cast<float>(cursor_y_) * sy;
                SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
                const SDL_FRect hbar{cx - 6.0f, cy - 1.0f, 13.0f, 2.0f};
                const SDL_FRect vbar{cx - 1.0f, cy - 6.0f, 2.0f, 13.0f};
                SDL_RenderFillRect(renderer_, &hbar);
                SDL_RenderFillRect(renderer_, &vbar);
            }
        }
    } else {
        render_placeholder(viewport);
    }

    if (show_overlay_) {
        render_overlay();
    }

    SDL_RenderPresent(renderer_);
}

} // namespace vmoni::ui
