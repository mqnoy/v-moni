#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vmoni_gnome_virtual vmoni_gnome_virtual;

typedef struct vmoni_gnome_cursor {
    bool visible;
    int32_t x;
    int32_t y;
    int32_t hotspot_x;
    int32_t hotspot_y;
    uint32_t width;
    uint32_t height;
    bool bitmap_updated;
    bool is_bgra;
    const uint8_t *pixels;
    size_t pixels_size;
} vmoni_gnome_cursor;

typedef void (*vmoni_gnome_frame_cb)(void *user_data, const uint8_t *pixel_data, uint32_t width, uint32_t height,
                                     uint32_t stride, bool is_bgra, const vmoni_gnome_cursor *cursor);

typedef void (*vmoni_gnome_dmabuf_cb)(void *user_data, int dmabuf_fd, uint32_t width, uint32_t height, uint32_t stride,
                                      uint32_t offset, uint32_t drm_fourcc, uint64_t modifier,
                                      const vmoni_gnome_cursor *cursor);

/// Returns true if GNOME Mutter ScreenCast D-Bus service is reachable on the session bus.
bool vmoni_gnome_virtual_available(void);

/// Creates a native 3rd extended monitor inside GNOME (Mutter) via RecordVirtual + PipeWire.
/// No root/sudo/vkms required; appears immediately in GNOME Settings -> Displays.
vmoni_gnome_virtual *vmoni_gnome_virtual_create(uint32_t width, uint32_t height, uint32_t refresh_hz,
                                                vmoni_gnome_frame_cb on_frame, vmoni_gnome_dmabuf_cb on_dmabuf,
                                                void *user_data, uint32_t *out_pw_node_id, char *err_buf,
                                                size_t err_buf_len);

/// Stops the Mutter ScreenCast session and PipeWire stream, removing the virtual monitor.
void vmoni_gnome_virtual_destroy(vmoni_gnome_virtual *session);

/// Injects pointer & keyboard input into the GNOME virtual monitor via org.gnome.Mutter.RemoteDesktop.
void vmoni_gnome_send_mouse_move(vmoni_gnome_virtual *session, double abs_x, double abs_y);
void vmoni_gnome_send_mouse_button(vmoni_gnome_virtual *session, uint32_t linux_button, bool pressed);
void vmoni_gnome_send_mouse_wheel(vmoni_gnome_virtual *session, double dx, double dy);
void vmoni_gnome_send_key(vmoni_gnome_virtual *session, uint32_t sdl_scancode, bool pressed);

#ifdef __cplusplus
}
#endif
