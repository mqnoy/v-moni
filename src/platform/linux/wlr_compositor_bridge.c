#define _POSIX_C_SOURCE 200809L

#include "platform/linux/wlr_compositor_bridge.h"

#include <stdio.h>

#if defined(VMONI_HAS_WLROOTS)

#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/xwayland.h>

enum vmoni_cmd_type {
    VMONI_CMD_QUIT = 1,
    VMONI_CMD_RESIZE = 2,
    VMONI_CMD_MOUSE_MOVE = 3,
    VMONI_CMD_MOUSE_BUTTON = 4,
    VMONI_CMD_MOUSE_WHEEL = 5,
    VMONI_CMD_KEY = 6,
};

struct vmoni_cmd {
    enum vmoni_cmd_type type;
    uint32_t u1;
    uint32_t u2;
    uint32_t u3;
    float f1;
    double d1;
    double d2;
    bool b1;
};

struct vmoni_toplevel_view {
    struct wl_list link;
    struct vmoni_wlr_session *session;
    struct wlr_xdg_toplevel *xdg_toplevel;
    struct wlr_scene_tree *scene_tree;
    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener commit;
    struct wl_listener destroy;
    bool mapped;
};

struct vmoni_xwayland_view {
    struct wl_list link;
    struct vmoni_wlr_session *session;
    struct wlr_xwayland_surface *xsurface;
    struct wlr_scene_tree *scene_tree;
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener request_configure;
    struct wl_listener destroy;
    bool associated;
    bool mapped;
};

struct vmoni_wlr_session {
    struct wl_display *display;
    struct wl_event_loop *event_loop;
    struct wlr_backend *backend;
    struct wlr_renderer *renderer;
    struct wlr_allocator *allocator;
    struct wlr_compositor *compositor;
    struct wlr_subcompositor *subcompositor;
    struct wlr_data_device_manager *data_device_mgr;
    struct wlr_scene *scene;
    struct wlr_scene_rect *bg_rect;
    struct wlr_output_layout *output_layout;
    struct wlr_scene_output_layout *scene_layout;
    struct wlr_xdg_shell *xdg_shell;
    struct wlr_xwayland *xwayland;
    struct wlr_seat *seat;
    struct wlr_keyboard keyboard;
    struct wlr_output *output;
    struct wlr_scene_output *scene_output;

    struct wl_listener new_xdg_toplevel;
    struct wl_listener new_xwayland_surface;
    struct wl_listener output_frame;
    struct wl_listener output_commit;
    struct wl_listener output_destroy;

    struct wl_list views;          // struct vmoni_toplevel_view::link
    struct wl_list xwayland_views; // struct vmoni_xwayland_view::link
    atomic_uint_fast32_t mapped_view_count;

    struct wl_event_source *cmd_source;
    struct wl_event_source *frame_timer;
    int cmd_pipe[2];

    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    float scale;
    double cursor_x;
    double cursor_y;

    uint8_t *readback_buf;
    size_t readback_cap;

    vmoni_wlr_frame_cb on_frame;
    void *user_data;

    char socket_name[128];
    char preferred_drm_device[128];
    char xwayland_display[64];
    char init_error[256];
    bool init_done;
    bool init_ok;
    pthread_mutex_t init_mu;
    pthread_cond_t init_cv;
    pthread_t thread;
    bool thread_started;
};

static uint32_t now_msec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static uint32_t sdl_scancode_to_evdev(uint32_t sc) {
    // Standard USB HID / SDL3 scancode -> Linux evdev keycode mapping
    switch (sc) {
    case 4:
        return KEY_A;
    case 5:
        return KEY_B;
    case 6:
        return KEY_C;
    case 7:
        return KEY_D;
    case 8:
        return KEY_E;
    case 9:
        return KEY_F;
    case 10:
        return KEY_G;
    case 11:
        return KEY_H;
    case 12:
        return KEY_I;
    case 13:
        return KEY_J;
    case 14:
        return KEY_K;
    case 15:
        return KEY_L;
    case 16:
        return KEY_M;
    case 17:
        return KEY_N;
    case 18:
        return KEY_O;
    case 19:
        return KEY_P;
    case 20:
        return KEY_Q;
    case 21:
        return KEY_R;
    case 22:
        return KEY_S;
    case 23:
        return KEY_T;
    case 24:
        return KEY_U;
    case 25:
        return KEY_V;
    case 26:
        return KEY_W;
    case 27:
        return KEY_X;
    case 28:
        return KEY_Y;
    case 29:
        return KEY_Z;
    case 30:
        return KEY_1;
    case 31:
        return KEY_2;
    case 32:
        return KEY_3;
    case 33:
        return KEY_4;
    case 34:
        return KEY_5;
    case 35:
        return KEY_6;
    case 36:
        return KEY_7;
    case 37:
        return KEY_8;
    case 38:
        return KEY_9;
    case 39:
        return KEY_0;
    case 40:
        return KEY_ENTER;
    case 41:
        return KEY_ESC;
    case 42:
        return KEY_BACKSPACE;
    case 43:
        return KEY_TAB;
    case 44:
        return KEY_SPACE;
    case 45:
        return KEY_MINUS;
    case 46:
        return KEY_EQUAL;
    case 47:
        return KEY_LEFTBRACE;
    case 48:
        return KEY_RIGHTBRACE;
    case 49:
        return KEY_BACKSLASH;
    case 51:
        return KEY_SEMICOLON;
    case 52:
        return KEY_APOSTROPHE;
    case 53:
        return KEY_GRAVE;
    case 54:
        return KEY_COMMA;
    case 55:
        return KEY_DOT;
    case 56:
        return KEY_SLASH;
    case 57:
        return KEY_CAPSLOCK;
    case 58:
        return KEY_F1;
    case 59:
        return KEY_F2;
    case 60:
        return KEY_F3;
    case 61:
        return KEY_F4;
    case 62:
        return KEY_F5;
    case 63:
        return KEY_F6;
    case 64:
        return KEY_F7;
    case 65:
        return KEY_F8;
    case 66:
        return KEY_F9;
    case 67:
        return KEY_F10;
    case 68:
        return KEY_F11;
    case 69:
        return KEY_F12;
    case 73:
        return KEY_INSERT;
    case 74:
        return KEY_HOME;
    case 75:
        return KEY_PAGEUP;
    case 76:
        return KEY_DELETE;
    case 77:
        return KEY_END;
    case 78:
        return KEY_PAGEDOWN;
    case 79:
        return KEY_RIGHT;
    case 80:
        return KEY_LEFT;
    case 81:
        return KEY_DOWN;
    case 82:
        return KEY_UP;
    case 224:
        return KEY_LEFTCTRL;
    case 225:
        return KEY_LEFTSHIFT;
    case 226:
        return KEY_LEFTALT;
    case 227:
        return KEY_LEFTMETA;
    case 228:
        return KEY_RIGHTCTRL;
    case 229:
        return KEY_RIGHTSHIFT;
    case 230:
        return KEY_RIGHTALT;
    case 231:
        return KEY_RIGHTMETA;
    default:
        return 0;
    }
}

static void focus_view(struct vmoni_wlr_session *s, struct vmoni_toplevel_view *view) {
    if (!s || !s->seat) {
        return;
    }
    if (!view || !view->mapped) {
        wlr_seat_keyboard_clear_focus(s->seat);
        return;
    }

    struct wlr_surface *prev = s->seat->keyboard_state.focused_surface;
    struct wlr_surface *surface = view->xdg_toplevel->base->surface;
    if (prev == surface) {
        return;
    }

    if (prev) {
        struct wlr_xdg_toplevel *prev_tl = wlr_xdg_toplevel_try_from_wlr_surface(prev);
        if (prev_tl) {
            wlr_xdg_toplevel_set_activated(prev_tl, false);
        }
    }

    wlr_scene_node_raise_to_top(&view->scene_tree->node);
    wlr_xdg_toplevel_set_activated(view->xdg_toplevel, true);

    struct wlr_keyboard *kb = wlr_seat_get_keyboard(s->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(s->seat, surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
    }
}

static void update_pointer_focus(struct vmoni_wlr_session *s, double x, double y, uint32_t time_ms) {
    if (!s || !s->scene || !s->seat) {
        return;
    }
    double sx = 0.0;
    double sy = 0.0;
    struct wlr_scene_node *node = wlr_scene_node_at(&s->scene->tree.node, x, y, &sx, &sy);
    struct wlr_surface *surface = NULL;
    if (node && node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *sb = wlr_scene_buffer_from_node(node);
        struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(sb);
        if (ss) {
            surface = ss->surface;
        }
    }

    if (surface) {
        wlr_seat_pointer_notify_enter(s->seat, surface, sx, sy);
        wlr_seat_pointer_notify_motion(s->seat, time_ms, sx, sy);
    } else {
        wlr_seat_pointer_clear_focus(s->seat);
    }
    wlr_seat_pointer_notify_frame(s->seat);
}

static void handle_xdg_toplevel_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_toplevel_view *view = wl_container_of(listener, view, commit);
    if (view->xdg_toplevel->base->initial_commit) {
        wlr_xdg_toplevel_set_size(view->xdg_toplevel, (int32_t)view->session->width, (int32_t)view->session->height);
        wlr_xdg_toplevel_set_activated(view->xdg_toplevel, true);
    }
}

static void handle_xdg_toplevel_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_toplevel_view *view = wl_container_of(listener, view, map);
    view->mapped = true;
    wl_list_insert(&view->session->views, &view->link);
    atomic_fetch_add(&view->session->mapped_view_count, 1);
    focus_view(view->session, view);
    update_pointer_focus(view->session, view->session->cursor_x, view->session->cursor_y, now_msec());
}

static void handle_xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_toplevel_view *view = wl_container_of(listener, view, unmap);
    if (view->mapped) {
        view->mapped = false;
        wl_list_remove(&view->link);
        wl_list_init(&view->link);
        atomic_fetch_sub(&view->session->mapped_view_count, 1);
    }

    if (!wl_list_empty(&view->session->views)) {
        struct vmoni_toplevel_view *next = wl_container_of(view->session->views.next, next, link);
        focus_view(view->session, next);
    } else {
        focus_view(view->session, NULL);
    }
}

static void handle_xdg_toplevel_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_toplevel_view *view = wl_container_of(listener, view, destroy);
    if (view->mapped) {
        view->mapped = false;
        wl_list_remove(&view->link);
        atomic_fetch_sub(&view->session->mapped_view_count, 1);
    }
    wl_list_remove(&view->map.link);
    wl_list_remove(&view->unmap.link);
    wl_list_remove(&view->commit.link);
    wl_list_remove(&view->destroy.link);
    free(view);
}

static void handle_new_xdg_toplevel(struct wl_listener *listener, void *data) {
    struct vmoni_wlr_session *s = wl_container_of(listener, s, new_xdg_toplevel);
    struct wlr_xdg_toplevel *toplevel = (struct wlr_xdg_toplevel *)data;

    struct vmoni_toplevel_view *view = calloc(1, sizeof(*view));
    if (!view) {
        return;
    }
    view->session = s;
    view->xdg_toplevel = toplevel;
    wl_list_init(&view->link);

    view->scene_tree = wlr_scene_xdg_surface_create(&s->scene->tree, toplevel->base);
    if (!view->scene_tree) {
        free(view);
        return;
    }
    view->scene_tree->node.data = view;

    view->map.notify = handle_xdg_toplevel_map;
    wl_signal_add(&toplevel->base->surface->events.map, &view->map);

    view->unmap.notify = handle_xdg_toplevel_unmap;
    wl_signal_add(&toplevel->base->surface->events.unmap, &view->unmap);

    view->commit.notify = handle_xdg_toplevel_commit;
    wl_signal_add(&toplevel->base->surface->events.commit, &view->commit);

    view->destroy.notify = handle_xdg_toplevel_destroy;
    wl_signal_add(&toplevel->events.destroy, &view->destroy);
}

static void focus_xwayland_view(struct vmoni_wlr_session *s, struct vmoni_xwayland_view *xv) {
    if (!s || !s->seat || !xv || !xv->mapped || !xv->xsurface || !xv->xsurface->surface) {
        return;
    }
    if (xv->scene_tree) {
        wlr_scene_node_raise_to_top(&xv->scene_tree->node);
    }
    wlr_xwayland_surface_activate(xv->xsurface, true);
    struct wlr_keyboard *kb = wlr_seat_get_keyboard(s->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(s->seat, xv->xsurface->surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
    }
}

static void handle_xwayland_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, map);
    struct vmoni_wlr_session *s = xv->session;
    if (!xv->xsurface || !xv->xsurface->surface) {
        return;
    }

    xv->scene_tree = wlr_scene_subsurface_tree_create(&s->scene->tree, xv->xsurface->surface);
    if (xv->scene_tree) {
        if (!xv->xsurface->override_redirect) {
            wlr_xwayland_surface_configure(xv->xsurface, 0, 0, (uint16_t)s->width, (uint16_t)s->height);
            wlr_scene_node_set_position(&xv->scene_tree->node, 0, 0);
        } else {
            wlr_scene_node_set_position(&xv->scene_tree->node, xv->xsurface->x, xv->xsurface->y);
        }
    }

    xv->mapped = true;
    wl_list_insert(&s->xwayland_views, &xv->link);
    atomic_fetch_add(&s->mapped_view_count, 1);
    if (!xv->xsurface->override_redirect) {
        focus_xwayland_view(s, xv);
    }
    update_pointer_focus(s, s->cursor_x, s->cursor_y, now_msec());
}

static void handle_xwayland_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, unmap);
    if (xv->scene_tree) {
        wlr_scene_node_destroy(&xv->scene_tree->node);
        xv->scene_tree = NULL;
    }
    if (xv->mapped) {
        xv->mapped = false;
        wl_list_remove(&xv->link);
        wl_list_init(&xv->link);
        atomic_fetch_sub(&xv->session->mapped_view_count, 1);
    }
}

static void handle_xwayland_associate(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, associate);
    if (xv->associated || !xv->xsurface || !xv->xsurface->surface) {
        return;
    }
    xv->map.notify = handle_xwayland_map;
    wl_signal_add(&xv->xsurface->surface->events.map, &xv->map);
    xv->unmap.notify = handle_xwayland_unmap;
    wl_signal_add(&xv->xsurface->surface->events.unmap, &xv->unmap);
    xv->associated = true;
}

static void handle_xwayland_dissociate(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, dissociate);
    if (xv->associated) {
        wl_list_remove(&xv->map.link);
        wl_list_remove(&xv->unmap.link);
        xv->associated = false;
    }
}

static void handle_xwayland_request_configure(struct wl_listener *listener, void *data) {
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, request_configure);
    struct wlr_xwayland_surface_configure_event *ev = (struct wlr_xwayland_surface_configure_event *)data;
    if (!xv->xsurface || !ev) {
        return;
    }
    if (!xv->xsurface->override_redirect) {
        wlr_xwayland_surface_configure(xv->xsurface, 0, 0, (uint16_t)xv->session->width, (uint16_t)xv->session->height);
    } else {
        wlr_xwayland_surface_configure(xv->xsurface, ev->x, ev->y, ev->width, ev->height);
        if (xv->scene_tree) {
            wlr_scene_node_set_position(&xv->scene_tree->node, ev->x, ev->y);
        }
    }
}

static void handle_xwayland_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_xwayland_view *xv = wl_container_of(listener, xv, destroy);
    if (xv->scene_tree) {
        wlr_scene_node_destroy(&xv->scene_tree->node);
        xv->scene_tree = NULL;
    }
    if (xv->mapped) {
        xv->mapped = false;
        wl_list_remove(&xv->link);
        atomic_fetch_sub(&xv->session->mapped_view_count, 1);
    }
    if (xv->associated) {
        wl_list_remove(&xv->map.link);
        wl_list_remove(&xv->unmap.link);
        xv->associated = false;
    }
    wl_list_remove(&xv->associate.link);
    wl_list_remove(&xv->dissociate.link);
    wl_list_remove(&xv->request_configure.link);
    wl_list_remove(&xv->destroy.link);
    free(xv);
}

static void handle_new_xwayland_surface(struct wl_listener *listener, void *data) {
    struct vmoni_wlr_session *s = wl_container_of(listener, s, new_xwayland_surface);
    struct wlr_xwayland_surface *xsurf = (struct wlr_xwayland_surface *)data;

    struct vmoni_xwayland_view *xv = calloc(1, sizeof(*xv));
    if (!xv) {
        return;
    }
    xv->session = s;
    xv->xsurface = xsurf;
    wl_list_init(&xv->link);

    xv->associate.notify = handle_xwayland_associate;
    wl_signal_add(&xsurf->events.associate, &xv->associate);

    xv->dissociate.notify = handle_xwayland_dissociate;
    wl_signal_add(&xsurf->events.dissociate, &xv->dissociate);

    xv->request_configure.notify = handle_xwayland_request_configure;
    wl_signal_add(&xsurf->events.request_configure, &xv->request_configure);

    xv->destroy.notify = handle_xwayland_destroy;
    wl_signal_add(&xsurf->events.destroy, &xv->destroy);
}

static void handle_output_frame(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_wlr_session *s = wl_container_of(listener, s, output_frame);
    if (!s->scene_output) {
        return;
    }

    wlr_scene_output_commit(s->scene_output, NULL);

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(s->scene_output, &now);
}

static void handle_output_commit(struct wl_listener *listener, void *data) {
    struct vmoni_wlr_session *s = wl_container_of(listener, s, output_commit);
    const struct wlr_output_event_commit *ev = (const struct wlr_output_event_commit *)data;
    if (!ev || !ev->state || !(ev->state->committed & WLR_OUTPUT_STATE_BUFFER) || !ev->state->buffer) {
        return;
    }
    if (!s->on_frame || !s->renderer) {
        return;
    }

    struct wlr_buffer *buffer = ev->state->buffer;
    const uint32_t w = (uint32_t)buffer->width;
    const uint32_t h = (uint32_t)buffer->height;
    if (w == 0 || h == 0) {
        return;
    }

    const uint32_t stride = w * 4u;
    const size_t needed = (size_t)stride * (size_t)h;
    if (s->readback_cap < needed) {
        uint8_t *grown = (uint8_t *)realloc(s->readback_buf, needed);
        if (!grown) {
            return;
        }
        s->readback_buf = grown;
        s->readback_cap = needed;
    }

    struct wlr_texture *tex = wlr_texture_from_buffer(s->renderer, buffer);
    if (!tex) {
        return;
    }

    uint32_t read_fmt = wlr_texture_preferred_read_format(tex);
    if (read_fmt == DRM_FORMAT_INVALID) {
        read_fmt = DRM_FORMAT_ABGR8888;
    }

    struct wlr_texture_read_pixels_options opts = {
        .data = s->readback_buf,
        .format = read_fmt,
        .stride = stride,
        .dst_x = 0,
        .dst_y = 0,
        .src_box = {0, 0, (int)w, (int)h},
    };
    const bool ok = wlr_texture_read_pixels(tex, &opts);
    wlr_texture_destroy(tex);

    if (ok) {
        if (read_fmt == DRM_FORMAT_ARGB8888 || read_fmt == DRM_FORMAT_XRGB8888) {
            // Little-endian BGRA/BGRX -> RGBA32 expected by SDL_PIXELFORMAT_RGBA32
            const size_t pixel_count = (size_t)w * (size_t)h;
            uint8_t *px = s->readback_buf;
            for (size_t i = 0; i < pixel_count; ++i) {
                const uint8_t b = px[0];
                px[0] = px[2];
                px[2] = b;
                px[3] = 255;
                px += 4;
            }
        } else if (read_fmt == DRM_FORMAT_XBGR8888) {
            const size_t pixel_count = (size_t)w * (size_t)h;
            uint8_t *px = s->readback_buf;
            for (size_t i = 0; i < pixel_count; ++i) {
                px[3] = 255;
                px += 4;
            }
        }
        const bool has_clients = atomic_load(&s->mapped_view_count) > 0;
        s->on_frame(s->user_data, s->readback_buf, w, h, stride, has_clients);
    }
}

static void handle_output_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct vmoni_wlr_session *s = wl_container_of(listener, s, output_destroy);
    wl_list_remove(&s->output_frame.link);
    wl_list_remove(&s->output_commit.link);
    wl_list_remove(&s->output_destroy.link);
    s->output = NULL;
    s->scene_output = NULL;
}

static int handle_frame_timer(void *data) {
    struct vmoni_wlr_session *s = (struct vmoni_wlr_session *)data;
    if (s->output) {
        wlr_output_schedule_frame(s->output);
    }
    const uint32_t hz = s->refresh_hz > 0 ? s->refresh_hz : 60u;
    uint32_t interval_ms = 1000u / hz;
    if (interval_ms < 4u) {
        interval_ms = 4u;
    }
    if (s->frame_timer) {
        wl_event_source_timer_update(s->frame_timer, (int)interval_ms);
    }
    return 0;
}

static void apply_resize_on_loop(struct vmoni_wlr_session *s, uint32_t w, uint32_t h, uint32_t hz, float scale) {
    if (!s->output) {
        return;
    }
    s->width = w;
    s->height = h;
    s->refresh_hz = hz > 0 ? hz : 60u;
    s->scale = scale > 0.0f ? scale : 1.0f;

    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    wlr_output_state_set_custom_mode(&state, (int32_t)w, (int32_t)h, (int32_t)(s->refresh_hz * 1000u));
    wlr_output_state_set_scale(&state, s->scale);
    wlr_output_commit_state(s->output, &state);
    wlr_output_state_finish(&state);

    if (s->bg_rect) {
        wlr_scene_rect_set_size(s->bg_rect, (int)w, (int)h);
    }

    struct vmoni_toplevel_view *view;
    wl_list_for_each(view, &s->views, link) {
        if (view->mapped && view->xdg_toplevel) {
            wlr_xdg_toplevel_set_size(view->xdg_toplevel, (int32_t)w, (int32_t)h);
        }
    }
    struct vmoni_xwayland_view *xv;
    wl_list_for_each(xv, &s->xwayland_views, link) {
        if (xv->mapped && xv->xsurface && !xv->xsurface->override_redirect) {
            wlr_xwayland_surface_configure(xv->xsurface, 0, 0, (uint16_t)w, (uint16_t)h);
        }
    }
    wlr_output_schedule_frame(s->output);
}

static int handle_cmd_pipe(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct vmoni_wlr_session *s = (struct vmoni_wlr_session *)data;
    struct vmoni_cmd cmd;
    while (read(fd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd)) {
        const uint32_t t = now_msec();
        switch (cmd.type) {
        case VMONI_CMD_QUIT:
            wl_display_terminate(s->display);
            return 0;
        case VMONI_CMD_RESIZE:
            apply_resize_on_loop(s, cmd.u1, cmd.u2, cmd.u3, cmd.f1);
            break;
        case VMONI_CMD_MOUSE_MOVE:
            s->cursor_x = cmd.d1;
            s->cursor_y = cmd.d2;
            update_pointer_focus(s, cmd.d1, cmd.d2, t);
            break;
        case VMONI_CMD_MOUSE_BUTTON:
            update_pointer_focus(s, s->cursor_x, s->cursor_y, t);
            if (cmd.b1 && s->scene && s->seat) {
                double sx = 0.0, sy = 0.0;
                struct wlr_scene_node *node =
                    wlr_scene_node_at(&s->scene->tree.node, s->cursor_x, s->cursor_y, &sx, &sy);
                if (node) {
                    struct wlr_scene_node *cur = node;
                    while (cur && !cur->data) {
                        cur = cur->parent ? &cur->parent->node : NULL;
                    }
                    if (cur && cur->data) {
                        focus_view(s, (struct vmoni_toplevel_view *)cur->data);
                    }
                }
            }
            if (s->seat) {
                wlr_seat_pointer_notify_button(
                    s->seat, t, cmd.u1, cmd.b1 ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
                wlr_seat_pointer_notify_frame(s->seat);
            }
            break;
        case VMONI_CMD_MOUSE_WHEEL:
            if (s->seat) {
                if (cmd.d2 != 0.0) {
                    wlr_seat_pointer_notify_axis(s->seat, t, WL_POINTER_AXIS_VERTICAL_SCROLL, cmd.d2 * -15.0,
                                                 (int32_t)(-cmd.d2 * 120.0), WL_POINTER_AXIS_SOURCE_WHEEL,
                                                 WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
                }
                if (cmd.d1 != 0.0) {
                    wlr_seat_pointer_notify_axis(s->seat, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL, cmd.d1 * 15.0,
                                                 (int32_t)(cmd.d1 * 120.0), WL_POINTER_AXIS_SOURCE_WHEEL,
                                                 WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
                }
                wlr_seat_pointer_notify_frame(s->seat);
            }
            break;
        case VMONI_CMD_KEY: {
            const uint32_t evdev_key = sdl_scancode_to_evdev(cmd.u1);
            if (evdev_key != 0 && s->seat) {
                struct wlr_keyboard_key_event kev = {
                    .time_msec = t,
                    .keycode = evdev_key,
                    .update_state = true,
                    .state = cmd.b1 ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
                };
                wlr_keyboard_notify_key(&s->keyboard, &kev);
                wlr_seat_keyboard_notify_modifiers(s->seat, &s->keyboard.modifiers);
                wlr_seat_keyboard_notify_key(s->seat, t, evdev_key,
                                             cmd.b1 ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
            }
            break;
        }
        }
    }
    return 0;
}

static void signal_init_result(struct vmoni_wlr_session *s, bool ok, const char *err) {
    pthread_mutex_lock(&s->init_mu);
    s->init_ok = ok;
    if (err && *err) {
        snprintf(s->init_error, sizeof(s->init_error), "%s", err);
    }
    s->init_done = true;
    pthread_cond_signal(&s->init_cv);
    pthread_mutex_unlock(&s->init_mu);
}

static void ensure_render_drm_device_env(const char *preferred_drm_device) {
    if (preferred_drm_device && preferred_drm_device[0] != '\0') {
        setenv("WLR_RENDER_DRM_DEVICE", preferred_drm_device, 1);
        return;
    }
    if (getenv("WLR_RENDER_DRM_DEVICE") != NULL) {
        return;
    }
    // On headless wlroots backends, explicitly point WLR_RENDER_DRM_DEVICE at a Mesa DRM render
    // node (e.g. Intel i915 / AMD) when available so GLES2 + linux-dmabuf + XWayland GLAMOR work.
    char fallback_node[64] = {0};
    for (int idx = 128; idx < 136; ++idx) {
        char dev_path[64];
        snprintf(dev_path, sizeof(dev_path), "/dev/dri/renderD%d", idx);
        if (access(dev_path, R_OK | W_OK) != 0) {
            continue;
        }
        if (fallback_node[0] == '\0') {
            snprintf(fallback_node, sizeof(fallback_node), "%s", dev_path);
        }
        char vendor_path[128];
        snprintf(vendor_path, sizeof(vendor_path), "/sys/class/drm/renderD%d/device/vendor", idx);
        FILE *vf = fopen(vendor_path, "r");
        if (vf) {
            char vbuf[32] = {0};
            if (fgets(vbuf, sizeof(vbuf), vf)) {
                // Prefer non-NVIDIA (0x10de) Mesa nodes (Intel 0x8086, AMD 0x1002) for XWayland GLAMOR
                if (strstr(vbuf, "10de") == NULL) {
                    fclose(vf);
                    setenv("WLR_RENDER_DRM_DEVICE", dev_path, 0);
                    return;
                }
            }
            fclose(vf);
        }
    }
    if (fallback_node[0] != '\0') {
        setenv("WLR_RENDER_DRM_DEVICE", fallback_node, 0);
    }
}

static void *compositor_thread_main(void *arg) {
    struct vmoni_wlr_session *s = (struct vmoni_wlr_session *)arg;
    wl_list_init(&s->views);
    wl_list_init(&s->xwayland_views);
    atomic_init(&s->mapped_view_count, 0);

    wlr_log_init(WLR_ERROR, NULL);
    ensure_render_drm_device_env(s->preferred_drm_device);

    s->display = wl_display_create();
    if (!s->display) {
        signal_init_result(s, false, "wl_display_create failed");
        return NULL;
    }
    s->event_loop = wl_display_get_event_loop(s->display);

    s->backend = wlr_headless_backend_create(s->event_loop);
    if (!s->backend) {
        signal_init_result(s, false, "wlr_headless_backend_create failed");
        goto cleanup;
    }

    s->renderer = wlr_renderer_autocreate(s->backend);
    if (!s->renderer) {
        signal_init_result(s, false, "wlr_renderer_autocreate failed");
        goto cleanup;
    }
    wlr_renderer_init_wl_display(s->renderer, s->display);

    s->allocator = wlr_allocator_autocreate(s->backend, s->renderer);
    if (!s->allocator) {
        signal_init_result(s, false, "wlr_allocator_autocreate failed");
        goto cleanup;
    }

    s->compositor = wlr_compositor_create(s->display, 5, s->renderer);
    s->subcompositor = wlr_subcompositor_create(s->display);
    s->data_device_mgr = wlr_data_device_manager_create(s->display);

    s->output_layout = wlr_output_layout_create(s->display);
    wlr_xdg_output_manager_v1_create(s->display, s->output_layout);
    wlr_viewporter_create(s->display);
    s->scene = wlr_scene_create();
    s->scene_layout = wlr_scene_attach_output_layout(s->scene, s->output_layout);

    const float bg_color[4] = {0.06f, 0.08f, 0.13f, 1.0f};
    s->bg_rect = wlr_scene_rect_create(&s->scene->tree, (int)s->width, (int)s->height, bg_color);

    s->xdg_shell = wlr_xdg_shell_create(s->display, 3);
    s->new_xdg_toplevel.notify = handle_new_xdg_toplevel;
    wl_signal_add(&s->xdg_shell->events.new_toplevel, &s->new_xdg_toplevel);

    s->seat = wlr_seat_create(s->display, "seat0");
    wlr_seat_set_capabilities(s->seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);

    s->xwayland = wlr_xwayland_create(s->display, s->compositor, true);
    if (s->xwayland) {
        wlr_xwayland_set_seat(s->xwayland, s->seat);
        s->new_xwayland_surface.notify = handle_new_xwayland_surface;
        wl_signal_add(&s->xwayland->events.new_surface, &s->new_xwayland_surface);
        if (s->xwayland->display_name && s->xwayland->display_name[0] != '\0') {
            snprintf(s->xwayland_display, sizeof(s->xwayland_display), "%s", s->xwayland->display_name);
        }
    }

    wlr_keyboard_init(&s->keyboard, NULL, "vmoni-kbd");
    struct xkb_context *xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (xkb_ctx) {
        struct xkb_keymap *keymap = xkb_keymap_new_from_names(xkb_ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (keymap) {
            wlr_keyboard_set_keymap(&s->keyboard, keymap);
            xkb_keymap_unref(keymap);
        }
        xkb_context_unref(xkb_ctx);
    }
    wlr_seat_set_keyboard(s->seat, &s->keyboard);

    s->output = wlr_headless_add_output(s->backend, s->width, s->height);
    if (!s->output) {
        signal_init_result(s, false, "wlr_headless_add_output failed");
        goto cleanup;
    }
    if (!wlr_output_init_render(s->output, s->allocator, s->renderer)) {
        signal_init_result(s, false, "wlr_output_init_render failed");
        goto cleanup;
    }

    struct wlr_output_state out_state;
    wlr_output_state_init(&out_state);
    wlr_output_state_set_enabled(&out_state, true);
    wlr_output_state_set_custom_mode(&out_state, (int32_t)s->width, (int32_t)s->height,
                                     (int32_t)(s->refresh_hz * 1000u));
    wlr_output_state_set_scale(&out_state, s->scale > 0.0f ? s->scale : 1.0f);
    wlr_output_commit_state(s->output, &out_state);
    wlr_output_state_finish(&out_state);

    struct wlr_output_layout_output *l_output = wlr_output_layout_add_auto(s->output_layout, s->output);
    s->scene_output = wlr_scene_output_create(s->scene, s->output);
    wlr_scene_output_layout_add_output(s->scene_layout, l_output, s->scene_output);

    s->output_frame.notify = handle_output_frame;
    wl_signal_add(&s->output->events.frame, &s->output_frame);

    s->output_commit.notify = handle_output_commit;
    wl_signal_add(&s->output->events.commit, &s->output_commit);

    s->output_destroy.notify = handle_output_destroy;
    wl_signal_add(&s->output->events.destroy, &s->output_destroy);

    if (s->socket_name[0] != '\0') {
        if (wl_display_add_socket(s->display, s->socket_name) != 0) {
            const char *auto_sock = wl_display_add_socket_auto(s->display);
            if (!auto_sock) {
                signal_init_result(s, false, "wl_display_add_socket failed");
                goto cleanup;
            }
            snprintf(s->socket_name, sizeof(s->socket_name), "%s", auto_sock);
        }
    } else {
        const char *auto_sock = wl_display_add_socket_auto(s->display);
        if (!auto_sock) {
            signal_init_result(s, false, "wl_display_add_socket_auto failed");
            goto cleanup;
        }
        snprintf(s->socket_name, sizeof(s->socket_name), "%s", auto_sock);
    }

    if (!wlr_backend_start(s->backend)) {
        signal_init_result(s, false, "wlr_backend_start failed");
        goto cleanup;
    }

    s->cmd_source = wl_event_loop_add_fd(s->event_loop, s->cmd_pipe[0], WL_EVENT_READABLE, handle_cmd_pipe, s);
    s->frame_timer = wl_event_loop_add_timer(s->event_loop, handle_frame_timer, s);
    if (s->frame_timer) {
        wl_event_source_timer_update(s->frame_timer, 16);
    }

    signal_init_result(s, true, NULL);

    wl_display_run(s->display);

cleanup:
    if (s->frame_timer) {
        wl_event_source_remove(s->frame_timer);
        s->frame_timer = NULL;
    }
    if (s->cmd_source) {
        wl_event_source_remove(s->cmd_source);
        s->cmd_source = NULL;
    }
    if (s->xwayland) {
        wl_list_remove(&s->new_xwayland_surface.link);
        wlr_xwayland_destroy(s->xwayland);
        s->xwayland = NULL;
    }
    if (s->xdg_shell) {
        wl_list_remove(&s->new_xdg_toplevel.link);
        s->xdg_shell = NULL;
    }
    wl_display_destroy_clients(s->display);
    wlr_keyboard_finish(&s->keyboard);
    if (s->scene) {
        wlr_scene_node_destroy(&s->scene->tree.node);
        s->scene = NULL;
    }
    if (s->allocator) {
        wlr_allocator_destroy(s->allocator);
        s->allocator = NULL;
    }
    if (s->renderer) {
        wlr_renderer_destroy(s->renderer);
        s->renderer = NULL;
    }
    if (s->backend) {
        wlr_backend_destroy(s->backend);
        s->backend = NULL;
    }
    if (s->display) {
        wl_display_destroy(s->display);
        s->display = NULL;
    }
    free(s->readback_buf);
    s->readback_buf = NULL;
    s->readback_cap = 0;
    return NULL;
}

vmoni_wlr_session *vmoni_wlr_create(const char *preferred_socket_name, const char *preferred_drm_device, uint32_t width,
                                    uint32_t height, uint32_t refresh_hz, float scale, vmoni_wlr_frame_cb on_frame,
                                    void *user_data, char *out_socket_name, size_t out_socket_len,
                                    char *out_xwayland_display, size_t out_xwayland_len, char *err_buf,
                                    size_t err_buf_len) {
    struct vmoni_wlr_session *s = calloc(1, sizeof(*s));
    if (!s) {
        if (err_buf && err_buf_len > 0) {
            snprintf(err_buf, err_buf_len, "Out of memory");
        }
        return NULL;
    }

    s->width = width > 0 ? width : 1920u;
    s->height = height > 0 ? height : 1080u;
    s->refresh_hz = refresh_hz > 0 ? refresh_hz : 60u;
    s->scale = scale > 0.0f ? scale : 1.0f;
    s->on_frame = on_frame;
    s->user_data = user_data;
    s->cmd_pipe[0] = -1;
    s->cmd_pipe[1] = -1;

    if (preferred_socket_name && *preferred_socket_name) {
        snprintf(s->socket_name, sizeof(s->socket_name), "%s", preferred_socket_name);
    }
    if (preferred_drm_device && *preferred_drm_device) {
        snprintf(s->preferred_drm_device, sizeof(s->preferred_drm_device), "%s", preferred_drm_device);
    }

    if (pipe(s->cmd_pipe) != 0) {
        if (err_buf && err_buf_len > 0) {
            snprintf(err_buf, err_buf_len, "pipe() failed: %s", strerror(errno));
        }
        free(s);
        return NULL;
    }
    fcntl(s->cmd_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(s->cmd_pipe[1], F_SETFL, O_NONBLOCK);
    fcntl(s->cmd_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(s->cmd_pipe[1], F_SETFD, FD_CLOEXEC);

    pthread_mutex_init(&s->init_mu, NULL);
    pthread_cond_init(&s->init_cv, NULL);

    if (pthread_create(&s->thread, NULL, compositor_thread_main, s) != 0) {
        if (err_buf && err_buf_len > 0) {
            snprintf(err_buf, err_buf_len, "pthread_create failed");
        }
        close(s->cmd_pipe[0]);
        close(s->cmd_pipe[1]);
        pthread_mutex_destroy(&s->init_mu);
        pthread_cond_destroy(&s->init_cv);
        free(s);
        return NULL;
    }
    s->thread_started = true;

    pthread_mutex_lock(&s->init_mu);
    while (!s->init_done) {
        pthread_cond_wait(&s->init_cv, &s->init_mu);
    }
    const bool ok = s->init_ok;
    pthread_mutex_unlock(&s->init_mu);

    if (!ok) {
        if (err_buf && err_buf_len > 0) {
            snprintf(err_buf, err_buf_len, "%s", s->init_error);
        }
        pthread_join(s->thread, NULL);
        close(s->cmd_pipe[0]);
        close(s->cmd_pipe[1]);
        pthread_mutex_destroy(&s->init_mu);
        pthread_cond_destroy(&s->init_cv);
        free(s);
        return NULL;
    }

    if (out_socket_name && out_socket_len > 0) {
        snprintf(out_socket_name, out_socket_len, "%s", s->socket_name);
    }
    if (out_xwayland_display && out_xwayland_len > 0) {
        snprintf(out_xwayland_display, out_xwayland_len, "%s", s->xwayland_display);
    }
    return s;
}

static void send_cmd(vmoni_wlr_session *s, const struct vmoni_cmd *cmd) {
    if (!s || s->cmd_pipe[1] < 0) {
        return;
    }
    ssize_t written = write(s->cmd_pipe[1], cmd, sizeof(*cmd));
    (void)written;
}

void vmoni_wlr_destroy(vmoni_wlr_session *s) {
    if (!s) {
        return;
    }
    if (s->thread_started) {
        struct vmoni_cmd cmd = {.type = VMONI_CMD_QUIT};
        send_cmd(s, &cmd);
        pthread_join(s->thread, NULL);
        s->thread_started = false;
    }
    if (s->cmd_pipe[0] >= 0) {
        close(s->cmd_pipe[0]);
        s->cmd_pipe[0] = -1;
    }
    if (s->cmd_pipe[1] >= 0) {
        close(s->cmd_pipe[1]);
        s->cmd_pipe[1] = -1;
    }
    pthread_mutex_destroy(&s->init_mu);
    pthread_cond_destroy(&s->init_cv);
    free(s);
}

bool vmoni_wlr_resize(vmoni_wlr_session *s, uint32_t width, uint32_t height, uint32_t refresh_hz, float scale) {
    if (!s) {
        return false;
    }
    struct vmoni_cmd cmd = {
        .type = VMONI_CMD_RESIZE,
        .u1 = width,
        .u2 = height,
        .u3 = refresh_hz,
        .f1 = scale,
    };
    send_cmd(s, &cmd);
    return true;
}

void vmoni_wlr_send_mouse_move(vmoni_wlr_session *s, double abs_x, double abs_y) {
    struct vmoni_cmd cmd = {
        .type = VMONI_CMD_MOUSE_MOVE,
        .d1 = abs_x,
        .d2 = abs_y,
    };
    send_cmd(s, &cmd);
}

void vmoni_wlr_send_mouse_button(vmoni_wlr_session *s, uint32_t linux_button, bool pressed) {
    struct vmoni_cmd cmd = {
        .type = VMONI_CMD_MOUSE_BUTTON,
        .u1 = linux_button,
        .b1 = pressed,
    };
    send_cmd(s, &cmd);
}

void vmoni_wlr_send_mouse_wheel(vmoni_wlr_session *s, double dx, double dy) {
    struct vmoni_cmd cmd = {
        .type = VMONI_CMD_MOUSE_WHEEL,
        .d1 = dx,
        .d2 = dy,
    };
    send_cmd(s, &cmd);
}

void vmoni_wlr_send_key(vmoni_wlr_session *s, uint32_t sdl_scancode, bool pressed) {
    struct vmoni_cmd cmd = {
        .type = VMONI_CMD_KEY,
        .u1 = sdl_scancode,
        .b1 = pressed,
    };
    send_cmd(s, &cmd);
}

uint32_t vmoni_wlr_client_count(const vmoni_wlr_session *s) {
    if (!s) {
        return 0;
    }
    return (uint32_t)atomic_load(&s->mapped_view_count);
}

#else

vmoni_wlr_session *vmoni_wlr_create(const char *preferred_socket_name, const char *preferred_drm_device, uint32_t width,
                                    uint32_t height, uint32_t refresh_hz, float scale, vmoni_wlr_frame_cb on_frame,
                                    void *user_data, char *out_socket_name, size_t out_socket_len,
                                    char *out_xwayland_display, size_t out_xwayland_len, char *err_buf,
                                    size_t err_buf_len) {
    (void)preferred_socket_name;
    (void)preferred_drm_device;
    (void)width;
    (void)height;
    (void)refresh_hz;
    (void)scale;
    (void)on_frame;
    (void)user_data;
    (void)out_socket_name;
    (void)out_socket_len;
    (void)out_xwayland_display;
    (void)out_xwayland_len;
    if (err_buf && err_buf_len > 0) {
        snprintf(err_buf, err_buf_len, "wlroots support not compiled in");
    }
    return NULL;
}

void vmoni_wlr_destroy(vmoni_wlr_session *session) { (void)session; }
bool vmoni_wlr_resize(vmoni_wlr_session *session, uint32_t w, uint32_t h, uint32_t hz, float sc) {
    (void)session;
    (void)w;
    (void)h;
    (void)hz;
    (void)sc;
    return false;
}
void vmoni_wlr_send_mouse_move(vmoni_wlr_session *s, double x, double y) {
    (void)s;
    (void)x;
    (void)y;
}
void vmoni_wlr_send_mouse_button(vmoni_wlr_session *s, uint32_t b, bool p) {
    (void)s;
    (void)b;
    (void)p;
}
void vmoni_wlr_send_mouse_wheel(vmoni_wlr_session *s, double dx, double dy) {
    (void)s;
    (void)dx;
    (void)dy;
}
void vmoni_wlr_send_key(vmoni_wlr_session *s, uint32_t sc, bool p) {
    (void)s;
    (void)sc;
    (void)p;
}
uint32_t vmoni_wlr_client_count(const vmoni_wlr_session *s) {
    (void)s;
    return 0;
}

#endif
