#define _POSIX_C_SOURCE 200809L

#include "platform/linux/gnome_mutter_virtual.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(VMONI_HAS_GNOME_PIPEWIRE)

#include <drm_fourcc.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <linux/input-event-codes.h>
#include <pipewire/pipewire.h>
#include <pthread.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <time.h>

struct vmoni_gnome_virtual {
    GDBusConnection *conn;
    GMainContext *gctx;
    GMainLoop *gloop;
    guint signal_sub_id;
    char rd_session_path[256];
    char rd_session_id[128];
    char session_path[256];
    char stream_path[256];
    char stream_mapping_id[128];

    struct pw_thread_loop *pw_loop;
    struct pw_stream *pw_stream;
    struct pw_buffer *held_pw_buf;
    struct spa_video_info_raw video_info;
    bool format_ready;
    bool negotiated_dmabuf;

    // Cursor metadata state (SPA_META_Cursor)
    bool cursor_visible;
    int32_t cursor_x;
    int32_t cursor_y;
    int32_t cursor_hotspot_x;
    int32_t cursor_hotspot_y;
    uint32_t cursor_w;
    uint32_t cursor_h;
    bool cursor_is_bgra;
    uint8_t *cursor_pixels;
    size_t cursor_pixels_cap;
    size_t cursor_pixels_size;

    uint32_t req_width;
    uint32_t req_height;
    uint32_t req_hz;
    uint32_t pw_node_id;

    uint64_t last_move_ns;
    uint64_t pw_fps_window_ns;
    uint32_t pw_fps_frames;

    uint8_t *rgba_buf;
    size_t rgba_cap;

    vmoni_gnome_frame_cb on_frame;
    vmoni_gnome_dmabuf_cb on_dmabuf;
    void *user_data;

    char init_error[256];
    bool init_done;
    bool init_ok;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thread;
    bool thread_started;
};

static void signal_ready(struct vmoni_gnome_virtual *s, bool ok, const char *err) {
    pthread_mutex_lock(&s->mu);
    if (!s->init_done) {
        s->init_ok = ok;
        if (err && *err) {
            snprintf(s->init_error, sizeof(s->init_error), "%s", err);
        }
        s->init_done = true;
        pthread_cond_signal(&s->cv);
    }
    pthread_mutex_unlock(&s->mu);
}

static void on_pw_state_changed(void *userdata, enum pw_stream_state old_state, enum pw_stream_state state,
                                const char *error) {
    (void)userdata;
    (void)old_state;
    if (error) {
        fprintf(stderr, "[vmoni-gnome] PipeWire stream state -> %s (error: %s)\n", pw_stream_state_as_string(state),
                error);
    } else {
        fprintf(stderr, "[vmoni-gnome] PipeWire stream state -> %s\n", pw_stream_state_as_string(state));
    }
}

static void on_pw_param_changed(void *userdata, uint32_t id, const struct spa_pod *param) {
    struct vmoni_gnome_virtual *s = (struct vmoni_gnome_virtual *)userdata;
    if (!param || id != SPA_PARAM_Format) {
        return;
    }
    if (spa_format_video_raw_parse(param, &s->video_info) < 0) {
        return;
    }
    s->format_ready = true;

    const uint32_t w = s->video_info.size.width > 0 ? s->video_info.size.width : s->req_width;
    const uint32_t h = s->video_info.size.height > 0 ? s->video_info.size.height : s->req_height;
    const int32_t stride = (int32_t)(w * 4u);
    const int32_t size = (int32_t)((size_t)stride * (size_t)h);

    const bool has_modifier = (spa_pod_find_prop(param, NULL, SPA_FORMAT_VIDEO_modifier) != NULL);
    s->negotiated_dmabuf = has_modifier;

    fprintf(stderr, "[vmoni-gnome] PipeWire format negotiated: %ux%u fmt=%u mod=0x%llx (%s)\n", w, h,
            (unsigned)s->video_info.format, (unsigned long long)s->video_info.modifier,
            has_modifier ? "DMA-BUF" : "MemFd");

    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[2];
    const int32_t data_types = has_modifier ? ((1 << SPA_DATA_DmaBuf) | (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))
                                            : ((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr));
    params[0] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
        SPA_POD_CHOICE_RANGE_Int(8, 2, 16), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size,
        SPA_POD_Int(size), SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride), SPA_PARAM_BUFFERS_align, SPA_POD_Int(16),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(data_types));

    // Request SPA_META_Cursor so Mutter delivers hardware cursor position & bitmap alongside DMA-BUF.
    // Mutter advertises up to 384x384x4 (589872 bytes); max MUST be >= 384x384x4 or PipeWire drops it.
    const int32_t cursor_meta_min = (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 4);
    const int32_t cursor_meta_def =
        (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 64 * 64 * 4);
    const int32_t cursor_meta_max =
        (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 384 * 384 * 4);
    params[1] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
                                           SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
                                           SPA_POD_CHOICE_RANGE_Int(cursor_meta_def, cursor_meta_min, cursor_meta_max));

    pw_stream_update_params(s->pw_stream, params, 2);
}

static uint32_t spa_format_to_drm_fourcc(enum spa_video_format fmt) {
    switch (fmt) {
    case SPA_VIDEO_FORMAT_BGRx:
        return DRM_FORMAT_XRGB8888;
    case SPA_VIDEO_FORMAT_BGRA:
        return DRM_FORMAT_ARGB8888;
    case SPA_VIDEO_FORMAT_RGBx:
        return DRM_FORMAT_XBGR8888;
    case SPA_VIDEO_FORMAT_RGBA:
        return DRM_FORMAT_ABGR8888;
    default:
        return DRM_FORMAT_XRGB8888;
    }
}

static void on_pw_process(void *userdata) {
    struct vmoni_gnome_virtual *s = (struct vmoni_gnome_virtual *)userdata;
    // Drain older queued buffers so we always process only the latest frame (zero lag buildup).
    struct pw_buffer *b = NULL;
    struct pw_buffer *next = NULL;
    while ((next = pw_stream_dequeue_buffer(s->pw_stream)) != NULL) {
        if (b) {
            pw_stream_queue_buffer(s->pw_stream, b);
        }
        b = next;
    }
    if (!b) {
        return;
    }

    const uint32_t w = s->video_info.size.width;
    const uint32_t h = s->video_info.size.height;

    struct spa_buffer *buf = b->buffer;
    bool cursor_updated = false;
    bool cursor_bitmap_updated = false;
    struct spa_meta_cursor *mc = (struct spa_meta_cursor *)spa_buffer_find_meta_data(buf, SPA_META_Cursor, sizeof(*mc));
    if (mc && spa_meta_cursor_is_valid(mc)) {
        cursor_updated = true;
        s->cursor_x = mc->position.x;
        s->cursor_y = mc->position.y;
        s->cursor_hotspot_x = mc->hotspot.x;
        s->cursor_hotspot_y = mc->hotspot.y;
        if (mc->bitmap_offset >= sizeof(*mc)) {
            struct spa_meta_bitmap *mb = SPA_PTROFF(mc, mc->bitmap_offset, struct spa_meta_bitmap);
            if (mb && mb->size.width > 0 && mb->size.height > 0 && mb->offset >= sizeof(*mb)) {
                const uint32_t cw = mb->size.width;
                const uint32_t ch = mb->size.height;
                const uint32_t cstride = mb->stride > 0 ? (uint32_t)mb->stride : (cw * 4u);
                const size_t cbytes = (size_t)cw * (size_t)ch * 4u;
                if (s->cursor_pixels_cap < cbytes) {
                    uint8_t *grown = (uint8_t *)realloc(s->cursor_pixels, cbytes);
                    if (grown) {
                        s->cursor_pixels = grown;
                        s->cursor_pixels_cap = cbytes;
                    }
                }
                if (s->cursor_pixels && s->cursor_pixels_cap >= cbytes) {
                    const uint8_t *src = SPA_PTROFF(mb, mb->offset, const uint8_t);
                    for (uint32_t row = 0; row < ch; ++row) {
                        memcpy(s->cursor_pixels + (size_t)row * cw * 4u, src + (size_t)row * cstride, (size_t)cw * 4u);
                    }
                    s->cursor_w = cw;
                    s->cursor_h = ch;
                    s->cursor_pixels_size = cbytes;
                    s->cursor_is_bgra = (mb->format == SPA_VIDEO_FORMAT_BGRA || mb->format == SPA_VIDEO_FORMAT_BGRx);
                    s->cursor_visible = true;
                    cursor_bitmap_updated = true;
                }
            } else {
                s->cursor_visible = false;
            }
        } else {
            s->cursor_visible = (s->cursor_w > 0 && s->cursor_h > 0);
        }
        // Only mark cursor visible when it is actually inside this virtual monitor's bounds
        if (s->cursor_x < 0 || s->cursor_y < 0 || (w > 0 && s->cursor_x >= (int32_t)w) ||
            (h > 0 && s->cursor_y >= (int32_t)h)) {
            s->cursor_visible = false;
        }
    }

    vmoni_gnome_cursor cur_info = {
        .visible = s->cursor_visible,
        .x = s->cursor_x,
        .y = s->cursor_y,
        .hotspot_x = s->cursor_hotspot_x,
        .hotspot_y = s->cursor_hotspot_y,
        .width = s->cursor_w,
        .height = s->cursor_h,
        .bitmap_updated = cursor_bitmap_updated || (s->cursor_visible && s->cursor_pixels && s->cursor_pixels_size > 0),
        .is_bgra = s->cursor_is_bgra,
        .pixels = (s->cursor_visible && s->cursor_pixels && s->cursor_pixels_size > 0) ? s->cursor_pixels : NULL,
        .pixels_size = (s->cursor_visible && s->cursor_pixels && s->cursor_pixels_size > 0) ? s->cursor_pixels_size : 0,
    };

    bool delivered = false;
    bool was_dmabuf = false;
    const bool has_valid_video = s->format_ready && w > 0 && h > 0 && buf->n_datas > 0 && buf->datas[0].chunk &&
                                 buf->datas[0].chunk->size > 0 &&
                                 !(buf->datas[0].chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);

    if (has_valid_video) {
        const uint32_t src_stride =
            (buf->datas[0].chunk->stride > 0) ? (uint32_t)buf->datas[0].chunk->stride : (w * 4u);

        if (buf->datas[0].type == SPA_DATA_DmaBuf && buf->datas[0].fd >= 0 && s->on_dmabuf) {
            const int dup_fd = fcntl((int)buf->datas[0].fd, F_DUPFD_CLOEXEC, 0);
            if (dup_fd >= 0) {
                const uint32_t fourcc = spa_format_to_drm_fourcc(s->video_info.format);
                s->on_dmabuf(s->user_data, dup_fd, w, h, src_stride, buf->datas[0].chunk->offset, fourcc,
                             s->video_info.modifier, &cur_info);
                delivered = true;
                was_dmabuf = true;
            }
        } else if (s->on_frame && buf->datas[0].data != NULL &&
                   buf->datas[0].chunk->size >= (uint32_t)((h - 1u) * src_stride + w * 4u)) {
            const uint8_t *src_base = (const uint8_t *)buf->datas[0].data + buf->datas[0].chunk->offset;
            const bool is_bgra =
                (s->video_info.format == SPA_VIDEO_FORMAT_BGRx || s->video_info.format == SPA_VIDEO_FORMAT_BGRA);
            s->on_frame(s->user_data, src_base, w, h, src_stride, is_bgra, &cur_info);
            delivered = true;
        }
    } else if (cursor_updated && s->format_ready && w > 0 && h > 0 && s->on_dmabuf) {
        // Mutter sends cursor-only updates with chunk->size == 0 / SPA_CHUNK_FLAG_CORRUPTED
        // when the pointer moves over a static desktop. Deliver fd = -1 so ViewerWindow updates
        // the cursor position immediately without touching or flickering the video texture.
        s->on_dmabuf(s->user_data, -1, w, h, 0, 0, 0, 0, &cur_info);
    }

    if (delivered) {
        ++s->pw_fps_frames;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        if (s->pw_fps_window_ns == 0) {
            s->pw_fps_window_ns = now_ns;
        } else if (now_ns - s->pw_fps_window_ns >= 2000000000ull) {
            const double secs = (double)(now_ns - s->pw_fps_window_ns) / 1e9;
            fprintf(stderr, "[vmoni-gnome] Mutter PipeWire rate: %.1f FPS (%ux%u %s)\n",
                    (double)s->pw_fps_frames / secs, w, h, was_dmabuf ? "DMA-BUF ZERO-COPY" : "MemFd BGRX32");
            s->pw_fps_frames = 0;
            s->pw_fps_window_ns = now_ns;
        }
    }

    if (was_dmabuf) {
        // Hold the current DMA-BUF pw_buffer for 1 frame so Mutter never overwrites
        // the GPU surface while ViewerWindow is still sampling it (prevents flicker).
        if (s->held_pw_buf) {
            pw_stream_queue_buffer(s->pw_stream, s->held_pw_buf);
        }
        s->held_pw_buf = b;
    } else {
        pw_stream_queue_buffer(s->pw_stream, b);
    }
}

static const struct pw_stream_events kPwStreamEvents = {
    .version = PW_VERSION_STREAM_EVENTS,
    .state_changed = on_pw_state_changed,
    .param_changed = on_pw_param_changed,
    .process = on_pw_process,
};

static bool start_pipewire_consumer(struct vmoni_gnome_virtual *s, uint32_t node_id) {
    pw_init(NULL, NULL);
    s->pw_loop = pw_thread_loop_new("vmoni-gnome-pw", NULL);
    if (!s->pw_loop) {
        return false;
    }

    pw_thread_loop_lock(s->pw_loop);

    struct pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                    PW_KEY_MEDIA_ROLE, "Screen", NULL);

    s->pw_stream =
        pw_stream_new_simple(pw_thread_loop_get_loop(s->pw_loop), "v-moni-virtual", props, &kPwStreamEvents, s);

    if (!s->pw_stream) {
        pw_thread_loop_unlock(s->pw_loop);
        pw_thread_loop_destroy(s->pw_loop);
        s->pw_loop = NULL;
        return false;
    }

    uint8_t pod_buf[2048];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    struct spa_rectangle size_val = SPA_RECTANGLE(s->req_width, s->req_height);
    struct spa_fraction fps_def = SPA_FRACTION(s->req_hz, 1);
    struct spa_fraction fps_min = SPA_FRACTION(0, 1);
    struct spa_fraction fps_max = SPA_FRACTION(s->req_hz, 1);

    const struct spa_pod *params[2];
    uint32_t n_params = 0;

    // Pod 0: Zero-copy DMA-BUF preferred (advertises DRM_FORMAT_MOD_LINEAR + INVALID)
    if (s->on_dmabuf) {
        struct spa_pod_frame obj_frame;
        struct spa_pod_frame choice_frame;
        spa_pod_builder_push_object(&b, &obj_frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
                            SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
                            SPA_POD_CHOICE_ENUM_Id(4, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA,
                                                   SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
                            SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size_val), SPA_FORMAT_VIDEO_framerate,
                            SPA_POD_CHOICE_RANGE_Fraction(&fps_def, &fps_min, &fps_max), SPA_FORMAT_VIDEO_maxFramerate,
                            SPA_POD_CHOICE_RANGE_Fraction(&fps_def, &fps_min, &fps_max), 0);
        spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier,
                             SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
        spa_pod_builder_push_choice(&b, &choice_frame, SPA_CHOICE_Enum, 0);
        spa_pod_builder_long(&b, (int64_t)DRM_FORMAT_MOD_LINEAR);
        spa_pod_builder_long(&b, (int64_t)DRM_FORMAT_MOD_LINEAR);
        spa_pod_builder_long(&b, (int64_t)DRM_FORMAT_MOD_INVALID);
        spa_pod_builder_pop(&b, &choice_frame);
        params[n_params++] = (const struct spa_pod *)spa_pod_builder_pop(&b, &obj_frame);
    }

    // Pod 1: MemFd fallback
    params[n_params++] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
        SPA_POD_CHOICE_ENUM_Id(4, SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_BGRx,
                               SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size_val), SPA_FORMAT_VIDEO_framerate,
        SPA_POD_CHOICE_RANGE_Fraction(&fps_def, &fps_min, &fps_max), SPA_FORMAT_VIDEO_maxFramerate,
        SPA_POD_CHOICE_RANGE_Fraction(&fps_def, &fps_min, &fps_max));

    const int rc = pw_stream_connect(s->pw_stream, PW_DIRECTION_INPUT, node_id,
                                     (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                     params, n_params);

    pw_thread_loop_unlock(s->pw_loop);

    if (rc < 0 || pw_thread_loop_start(s->pw_loop) < 0) {
        pw_thread_loop_lock(s->pw_loop);
        pw_stream_destroy(s->pw_stream);
        s->pw_stream = NULL;
        pw_thread_loop_unlock(s->pw_loop);
        pw_thread_loop_destroy(s->pw_loop);
        s->pw_loop = NULL;
        return false;
    }

    return true;
}

static void on_pipewire_stream_added(GDBusConnection *conn, const gchar *sender_name, const gchar *object_path,
                                     const gchar *interface_name, const gchar *signal_name, GVariant *parameters,
                                     gpointer user_data) {
    (void)conn;
    (void)sender_name;
    (void)object_path;
    (void)interface_name;
    (void)signal_name;
    struct vmoni_gnome_virtual *s = (struct vmoni_gnome_virtual *)user_data;

    guint32 node_id = 0;
    g_variant_get(parameters, "(u)", &node_id);
    s->pw_node_id = node_id;

    if (start_pipewire_consumer(s, node_id)) {
        signal_ready(s, true, NULL);
    } else {
        signal_ready(s, false, "Failed to connect PipeWire consumer for GNOME virtual monitor");
    }
}

static void *gnome_thread_main(void *arg) {
    struct vmoni_gnome_virtual *s = (struct vmoni_gnome_virtual *)arg;
    s->gctx = g_main_context_new();
    g_main_context_push_thread_default(s->gctx);
    s->gloop = g_main_loop_new(s->gctx, FALSE);

    GError *gerr = NULL;
    s->conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &gerr);
    if (!s->conn) {
        signal_ready(s, false, gerr ? gerr->message : "Failed to connect to session D-Bus");
        if (gerr)
            g_error_free(gerr);
        goto cleanup;
    }

    // 0. Create RemoteDesktop session linked to ScreenCast so clicks/keys/scroll in Viewer work on Monitor 3.
    GError *rd_err = NULL;
    GVariant *rd_res = g_dbus_connection_call_sync(
        s->conn, "org.gnome.Mutter.RemoteDesktop", "/org/gnome/Mutter/RemoteDesktop", "org.gnome.Mutter.RemoteDesktop",
        "CreateSession", NULL, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &rd_err);
    if (!rd_res && rd_err) {
        fprintf(stderr, "[vmoni-gnome] RemoteDesktop CreateSession failed: %s\n", rd_err->message);
        g_error_free(rd_err);
        rd_err = NULL;
    }
    if (rd_res) {
        const gchar *rd_path = NULL;
        g_variant_get(rd_res, "(&o)", &rd_path);
        snprintf(s->rd_session_path, sizeof(s->rd_session_path), "%s", rd_path);
        g_variant_unref(rd_res);

        GVariant *prop_res = g_dbus_connection_call_sync(
            s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path, "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.gnome.Mutter.RemoteDesktop.Session", "SessionId"), G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
        if (prop_res) {
            GVariant *inner = NULL;
            g_variant_get(prop_res, "(v)", &inner);
            if (inner) {
                const gchar *sid = g_variant_get_string(inner, NULL);
                if (sid) {
                    snprintf(s->rd_session_id, sizeof(s->rd_session_id), "%s", sid);
                }
                g_variant_unref(inner);
            }
            g_variant_unref(prop_res);
        }
    }

    // 1. CreateSession({ "remote-desktop-session-id": rd_session_id })
    GVariantBuilder sc_opts;
    g_variant_builder_init(&sc_opts, G_VARIANT_TYPE("a{sv}"));
    if (s->rd_session_id[0] != '\0') {
        g_variant_builder_add(&sc_opts, "{sv}", "remote-desktop-session-id", g_variant_new_string(s->rd_session_id));
    }
    GVariant *sess_res =
        g_dbus_connection_call_sync(s->conn, "org.gnome.Mutter.ScreenCast", "/org/gnome/Mutter/ScreenCast",
                                    "org.gnome.Mutter.ScreenCast", "CreateSession", g_variant_new("(a{sv})", &sc_opts),
                                    G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &gerr);
    if (!sess_res) {
        signal_ready(s, false, gerr ? gerr->message : "Mutter ScreenCast CreateSession failed");
        if (gerr)
            g_error_free(gerr);
        goto cleanup;
    }
    const gchar *sess_path = NULL;
    g_variant_get(sess_res, "(&o)", &sess_path);
    snprintf(s->session_path, sizeof(s->session_path), "%s", sess_path);
    g_variant_unref(sess_res);

    // 2. RecordVirtual({"cursor-mode": 2 (METADATA), "is-platform": true})
    // cursor-mode=2 sends SPA_META_Cursor (position + RGBA bitmap) alongside DMA-BUF frames,
    // which ViewerWindow composites directly over the GPU texture.
    GVariantBuilder rec_opts;
    g_variant_builder_init(&rec_opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&rec_opts, "{sv}", "cursor-mode", g_variant_new_uint32(2));
    g_variant_builder_add(&rec_opts, "{sv}", "is-platform", g_variant_new_boolean(TRUE));

    GVariant *stream_res = g_dbus_connection_call_sync(
        s->conn, "org.gnome.Mutter.ScreenCast", s->session_path, "org.gnome.Mutter.ScreenCast.Session", "RecordVirtual",
        g_variant_new("(a{sv})", &rec_opts), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &gerr);
    if (!stream_res) {
        signal_ready(s, false, gerr ? gerr->message : "Mutter RecordVirtual failed");
        if (gerr)
            g_error_free(gerr);
        goto cleanup;
    }
    const gchar *strm_path = NULL;
    g_variant_get(stream_res, "(&o)", &strm_path);
    snprintf(s->stream_path, sizeof(s->stream_path), "%s", strm_path);
    g_variant_unref(stream_res);

    // 2b. Read stream Parameters["mapping-id"] (may be populated before or after Start())
    {
        GVariant *strm_props = g_dbus_connection_call_sync(
            s->conn, "org.gnome.Mutter.ScreenCast", s->stream_path, "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.gnome.Mutter.ScreenCast.Stream", "Parameters"), G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
        if (strm_props) {
            GVariant *params_dict = NULL;
            g_variant_get(strm_props, "(v)", &params_dict);
            if (params_dict) {
                const gchar *mid = NULL;
                if (g_variant_lookup(params_dict, "mapping-id", "&s", &mid) && mid) {
                    snprintf(s->stream_mapping_id, sizeof(s->stream_mapping_id), "%s", mid);
                }
                g_variant_unref(params_dict);
            }
            g_variant_unref(strm_props);
        }
    }
    fprintf(stderr, "[vmoni-gnome] RD session=%s id=%s stream=%s mapping-id='%s'\n", s->rd_session_path,
            s->rd_session_id, s->stream_path, s->stream_mapping_id);

    // 3. Subscribe to PipeWireStreamAdded before calling Start()
    s->signal_sub_id = g_dbus_connection_signal_subscribe(
        s->conn, "org.gnome.Mutter.ScreenCast", "org.gnome.Mutter.ScreenCast.Stream", "PipeWireStreamAdded",
        s->stream_path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_pipewire_stream_added, s, NULL);

    // 4. Start RemoteDesktop session (if linked) or ScreenCast session
    GVariant *start_res = NULL;
    if (s->rd_session_path[0] != '\0' && s->rd_session_id[0] != '\0') {
        start_res = g_dbus_connection_call_sync(s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path,
                                                "org.gnome.Mutter.RemoteDesktop.Session", "Start", NULL, NULL,
                                                G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &gerr);
    } else {
        start_res = g_dbus_connection_call_sync(s->conn, "org.gnome.Mutter.ScreenCast", s->session_path,
                                                "org.gnome.Mutter.ScreenCast.Session", "Start", NULL, NULL,
                                                G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &gerr);
    }
    if (!start_res) {
        signal_ready(s, false, gerr ? gerr->message : "Mutter Session Start failed");
        if (gerr)
            g_error_free(gerr);
        goto cleanup;
    }
    g_variant_unref(start_res);

    // Keep GMainLoop running so PipeWireStreamAdded fires and session stays alive
    g_main_loop_run(s->gloop);

cleanup:
    if (s->pw_loop) {
        pw_thread_loop_stop(s->pw_loop);
        if (s->pw_stream) {
            if (s->held_pw_buf) {
                pw_stream_queue_buffer(s->pw_stream, s->held_pw_buf);
                s->held_pw_buf = NULL;
            }
            pw_stream_destroy(s->pw_stream);
            s->pw_stream = NULL;
        }
        pw_thread_loop_destroy(s->pw_loop);
        s->pw_loop = NULL;
    }
    if (s->conn) {
        if (s->signal_sub_id != 0) {
            g_dbus_connection_signal_unsubscribe(s->conn, s->signal_sub_id);
            s->signal_sub_id = 0;
        }
        if (s->rd_session_path[0] != '\0') {
            GVariant *rd_stop = g_dbus_connection_call_sync(
                s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path, "org.gnome.Mutter.RemoteDesktop.Session",
                "Stop", NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
            if (rd_stop)
                g_variant_unref(rd_stop);
        } else if (s->session_path[0] != '\0') {
            GVariant *stop_res = g_dbus_connection_call_sync(s->conn, "org.gnome.Mutter.ScreenCast", s->session_path,
                                                             "org.gnome.Mutter.ScreenCast.Session", "Stop", NULL, NULL,
                                                             G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
            if (stop_res)
                g_variant_unref(stop_res);
        }
        g_object_unref(s->conn);
        s->conn = NULL;
    }
    if (s->gloop) {
        g_main_loop_unref(s->gloop);
        s->gloop = NULL;
    }
    if (s->gctx) {
        g_main_context_pop_thread_default(s->gctx);
        g_main_context_unref(s->gctx);
        s->gctx = NULL;
    }
    free(s->rgba_buf);
    s->rgba_buf = NULL;
    s->rgba_cap = 0;
    free(s->cursor_pixels);
    s->cursor_pixels = NULL;
    s->cursor_pixels_cap = 0;
    s->cursor_pixels_size = 0;
    return NULL;
}

bool vmoni_gnome_virtual_available(void) {
    GError *gerr = NULL;
    GDBusConnection *conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &gerr);
    if (!conn) {
        if (gerr)
            g_error_free(gerr);
        return false;
    }
    GVariant *res =
        g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                    "NameHasOwner", g_variant_new("(s)", "org.gnome.Mutter.ScreenCast"),
                                    G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, &gerr);
    gboolean has_owner = FALSE;
    if (res) {
        g_variant_get(res, "(b)", &has_owner);
        g_variant_unref(res);
    }
    if (gerr)
        g_error_free(gerr);
    g_object_unref(conn);
    return has_owner != FALSE;
}

vmoni_gnome_virtual *vmoni_gnome_virtual_create(uint32_t width, uint32_t height, uint32_t refresh_hz,
                                                vmoni_gnome_frame_cb on_frame, vmoni_gnome_dmabuf_cb on_dmabuf,
                                                void *user_data, uint32_t *out_pw_node_id, char *err_buf,
                                                size_t err_buf_len) {
    struct vmoni_gnome_virtual *s = (struct vmoni_gnome_virtual *)calloc(1, sizeof(*s));
    if (!s) {
        if (err_buf && err_buf_len > 0)
            snprintf(err_buf, err_buf_len, "Out of memory");
        return NULL;
    }
    s->req_width = width > 0 ? width : 1920u;
    s->req_height = height > 0 ? height : 1080u;
    s->req_hz = refresh_hz > 0 ? refresh_hz : 60u;
    s->on_frame = on_frame;
    s->on_dmabuf = on_dmabuf;
    s->user_data = user_data;

    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);

    if (pthread_create(&s->thread, NULL, gnome_thread_main, s) != 0) {
        if (err_buf && err_buf_len > 0)
            snprintf(err_buf, err_buf_len, "pthread_create failed");
        pthread_mutex_destroy(&s->mu);
        pthread_cond_destroy(&s->cv);
        free(s);
        return NULL;
    }
    s->thread_started = true;

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;

    pthread_mutex_lock(&s->mu);
    while (!s->init_done) {
        if (pthread_cond_timedwait(&s->cv, &s->mu, &ts) != 0) {
            snprintf(s->init_error, sizeof(s->init_error), "Timed out waiting for GNOME Mutter PipeWireStreamAdded");
            s->init_ok = false;
            s->init_done = true;
            break;
        }
    }
    const bool ok = s->init_ok;
    pthread_mutex_unlock(&s->mu);

    if (!ok) {
        if (err_buf && err_buf_len > 0) {
            snprintf(err_buf, err_buf_len, "%s", s->init_error);
        }
        vmoni_gnome_virtual_destroy(s);
        return NULL;
    }

    if (out_pw_node_id) {
        *out_pw_node_id = s->pw_node_id;
    }
    return s;
}

void vmoni_gnome_virtual_destroy(vmoni_gnome_virtual *s) {
    if (!s) {
        return;
    }
    if (s->gloop) {
        g_main_loop_quit(s->gloop);
    }
    if (s->thread_started) {
        pthread_join(s->thread, NULL);
        s->thread_started = false;
    }
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    free(s);
}

static uint32_t gnome_sdl_scancode_to_evdev(uint32_t sc) {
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

static uint64_t monotonic_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void on_rd_call_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    const char *method = (const char *)user_data;
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (ret) {
        g_variant_unref(ret);
    } else if (err) {
        static uint64_t last_err_ns = 0;
        const uint64_t now = monotonic_now_ns();
        if (now - last_err_ns > 1000000000ull) {
            fprintf(stderr, "[vmoni-gnome] RemoteDesktop.%s failed: %s\n", method ? method : "?", err->message);
            last_err_ns = now;
        }
        g_error_free(err);
    }
}

void vmoni_gnome_send_mouse_move(vmoni_gnome_virtual *s, double abs_x, double abs_y) {
    if (!s || !s->conn || s->rd_session_path[0] == '\0' || s->stream_path[0] == '\0') {
        return;
    }
    // Throttle pointer motion D-Bus RPCs to ~125 Hz (8 ms) so high-DPI mice don't flood Mutter.
    const uint64_t now = monotonic_now_ns();
    if (now - s->last_move_ns < 8000000ull) {
        return;
    }
    s->last_move_ns = now;
    g_dbus_connection_call(s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path,
                           "org.gnome.Mutter.RemoteDesktop.Session", "NotifyPointerMotionAbsolute",
                           g_variant_new("(sdd)", s->stream_path, abs_x, abs_y), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                           on_rd_call_done, (gpointer) "NotifyPointerMotionAbsolute");
}

void vmoni_gnome_send_mouse_button(vmoni_gnome_virtual *s, uint32_t linux_button, bool pressed) {
    if (!s || !s->conn || s->rd_session_path[0] == '\0') {
        return;
    }
    g_dbus_connection_call(s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path,
                           "org.gnome.Mutter.RemoteDesktop.Session", "NotifyPointerButton",
                           g_variant_new("(ib)", (gint32)linux_button, pressed ? TRUE : FALSE), NULL,
                           G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_rd_call_done, (gpointer) "NotifyPointerButton");
}

void vmoni_gnome_send_mouse_wheel(vmoni_gnome_virtual *s, double dx, double dy) {
    if (!s || !s->conn || s->rd_session_path[0] == '\0') {
        return;
    }
    g_dbus_connection_call(s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path,
                           "org.gnome.Mutter.RemoteDesktop.Session", "NotifyPointerAxis",
                           g_variant_new("(ddu)", dx * 15.0, -dy * 15.0, (guint32)0), NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           NULL, NULL, NULL);
}

void vmoni_gnome_send_key(vmoni_gnome_virtual *s, uint32_t sdl_scancode, bool pressed) {
    if (!s || !s->conn || s->rd_session_path[0] == '\0') {
        return;
    }
    const uint32_t evdev = gnome_sdl_scancode_to_evdev(sdl_scancode);
    if (evdev == 0) {
        return;
    }
    g_dbus_connection_call(s->conn, "org.gnome.Mutter.RemoteDesktop", s->rd_session_path,
                           "org.gnome.Mutter.RemoteDesktop.Session", "NotifyKeyboardKeycode",
                           g_variant_new("(ub)", (guint32)evdev, pressed ? TRUE : FALSE), NULL, G_DBUS_CALL_FLAGS_NONE,
                           -1, NULL, NULL, NULL);
}

#else

bool vmoni_gnome_virtual_available(void) { return false; }

vmoni_gnome_virtual *vmoni_gnome_virtual_create(uint32_t width, uint32_t height, uint32_t refresh_hz,
                                                vmoni_gnome_frame_cb on_frame, vmoni_gnome_dmabuf_cb on_dmabuf,
                                                void *user_data, uint32_t *out_pw_node_id, char *err_buf,
                                                size_t err_buf_len) {
    (void)width;
    (void)height;
    (void)refresh_hz;
    (void)on_frame;
    (void)on_dmabuf;
    (void)user_data;
    (void)out_pw_node_id;
    if (err_buf && err_buf_len > 0) {
        snprintf(err_buf, err_buf_len, "GNOME Mutter PipeWire support not compiled in");
    }
    return NULL;
}

void vmoni_gnome_virtual_destroy(vmoni_gnome_virtual *session) { (void)session; }
void vmoni_gnome_send_mouse_move(vmoni_gnome_virtual *s, double x, double y) {
    (void)s;
    (void)x;
    (void)y;
}
void vmoni_gnome_send_mouse_button(vmoni_gnome_virtual *s, uint32_t b, bool p) {
    (void)s;
    (void)b;
    (void)p;
}
void vmoni_gnome_send_mouse_wheel(vmoni_gnome_virtual *s, double dx, double dy) {
    (void)s;
    (void)dx;
    (void)dy;
}
void vmoni_gnome_send_key(vmoni_gnome_virtual *s, uint32_t sc, bool p) {
    (void)s;
    (void)sc;
    (void)p;
}

#endif
