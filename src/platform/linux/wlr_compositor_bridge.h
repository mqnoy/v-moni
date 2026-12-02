#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vmoni_wlr_session vmoni_wlr_session;

typedef void (*vmoni_wlr_frame_cb)(void *user_data, const uint8_t *rgba_data, uint32_t width, uint32_t height,
                                   uint32_t stride, bool has_client_windows);

vmoni_wlr_session *vmoni_wlr_create(const char *preferred_socket_name, const char *preferred_drm_device, uint32_t width,
                                    uint32_t height, uint32_t refresh_hz, float scale, vmoni_wlr_frame_cb on_frame,
                                    void *user_data, char *out_socket_name, size_t out_socket_len,
                                    char *out_xwayland_display, size_t out_xwayland_len, char *err_buf,
                                    size_t err_buf_len);

void vmoni_wlr_destroy(vmoni_wlr_session *session);

bool vmoni_wlr_resize(vmoni_wlr_session *session, uint32_t width, uint32_t height, uint32_t refresh_hz, float scale);

void vmoni_wlr_send_mouse_move(vmoni_wlr_session *session, double abs_x, double abs_y);

void vmoni_wlr_send_mouse_button(vmoni_wlr_session *session, uint32_t linux_button, bool pressed);

void vmoni_wlr_send_mouse_wheel(vmoni_wlr_session *session, double dx, double dy);

void vmoni_wlr_send_key(vmoni_wlr_session *session, uint32_t sdl_scancode, bool pressed);

uint32_t vmoni_wlr_client_count(const vmoni_wlr_session *session);

#ifdef __cplusplus
}
#endif
