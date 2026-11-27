/*
 * cs-capture-pw: capture the screen through the xdg-desktop-portal ScreenCast
 * interface and PipeWire into the shared frame buffer described in csfb.h.
 *
 * This is the path GNOME, KDE and others support; cs-capture (ext-image-copy-capture)
 * is preferred where available because the compositor writes frames in place.
 * The portal shows its source picker on first use; the permission is remembered via
 * a restore token so later runs start without asking.
 *
 * Usage: cs-capture-pw [-f PATH] [-T TOKEN_FILE] [-C (no cursor)]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/buffers.h>

#include "csfb-writer.h"

#define PORTAL_NAME   "org.freedesktop.portal.Desktop"
#define PORTAL_PATH   "/org/freedesktop/portal/desktop"
#define SCREENCAST_IF "org.freedesktop.portal.ScreenCast"
#define REQUEST_IF    "org.freedesktop.portal.Request"

enum { SOURCE_MONITOR = 1 };
enum { CURSOR_HIDDEN = 1, CURSOR_EMBEDDED = 2 };
enum { PERSIST_UNTIL_REVOKED = 2 };

static struct csfb_writer csfb = { .path = CSFB_DEFAULT_PATH, .fd = -1 };
static char *token_file;
static uint32_t cursor_mode = CURSOR_EMBEDDED;

static struct pw_main_loop *pw_loop;
static struct pw_stream *stream;
static struct spa_video_info_raw format;
static bool force_alpha;

static void die(const char *msg)
{
    fprintf(stderr, "cs-capture-pw: %s\n", msg);
    exit(1);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* ---- portal ---- */

struct response
{
    GMainLoop *loop;
    uint32_t code;
    GVariant *results;
};

static void on_response(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                        const char *signal, GVariant *params, gpointer data)
{
    struct response *r = data;
    g_variant_get(params, "(u@a{sv})", &r->code, &r->results);
    g_main_loop_quit(r->loop);
}

/* Call a portal method that answers through a Request object, and wait for the Response. */
static GVariant *portal_request(GDBusConnection *conn, const char *method, GVariant *args,
                                const char *token)
{
    char *sender = g_strdup(g_dbus_connection_get_unique_name(conn) + 1), *p;
    struct response r = { .loop = g_main_loop_new(NULL, FALSE) };
    GError *err = NULL;
    GVariant *reply;
    char *request_path;
    guint sub;

    for (p = sender; *p; p++) if (*p == '.') *p = '_';
    request_path = g_strdup_printf("%s/request/%s/%s", PORTAL_PATH, sender, token);

    /* Subscribe before calling so the Response can't be missed. */
    sub = g_dbus_connection_signal_subscribe(conn, PORTAL_NAME, REQUEST_IF, "Response", request_path, NULL,
                                             G_DBUS_SIGNAL_FLAGS_NO_MATCH_RULE, on_response, &r, NULL);
    reply = g_dbus_connection_call_sync(conn, PORTAL_NAME, PORTAL_PATH, SCREENCAST_IF, method, args,
                                        G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, &err);
    if (!reply)
    {
        fprintf(stderr, "cs-capture-pw: %s failed: %s\n", method, err->message);
        exit(1);
    }
    g_variant_unref(reply);
    g_main_loop_run(r.loop);

    g_dbus_connection_signal_unsubscribe(conn, sub);
    g_main_loop_unref(r.loop);
    g_free(request_path);
    g_free(sender);

    if (r.code == 1) die("screen sharing was cancelled");
    if (r.code) die("portal request failed");
    return r.results;
}

static char *read_token(void)
{
    char *token = NULL;
    if (token_file && g_file_get_contents(token_file, &token, NULL, NULL))
        g_strstrip(token);
    return token && *token ? token : (g_free(token), NULL);
}

static void save_token(const char *token)
{
    char *dir;
    if (!token_file || !token) return;
    dir = g_path_get_dirname(token_file);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    g_file_set_contents_full(token_file, token, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
}

/* Run the ScreenCast handshake; returns the PipeWire remote fd and the stream's node id. */
static int portal_start(GDBusConnection *conn, uint32_t *node_id)
{
    GVariantBuilder opts;
    GVariant *results, *streams, *reply, *props;
    GUnixFDList *fds = NULL;
    GError *err = NULL;
    char *session, *token, *new_token = NULL;
    uint32_t version = 1;
    gint32 handle;
    int fd;

    reply = g_dbus_connection_call_sync(conn, PORTAL_NAME, PORTAL_PATH, "org.freedesktop.DBus.Properties", "Get",
                                        g_variant_new("(ss)", SCREENCAST_IF, "version"), G_VARIANT_TYPE("(v)"),
                                        G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL);
    if (!reply) die("no ScreenCast portal (is xdg-desktop-portal with a backend running?)");
    g_variant_get(reply, "(v)", &props);
    version = g_variant_get_uint32(props);
    g_variant_unref(props);
    g_variant_unref(reply);

    g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string("cs_create"));
    g_variant_builder_add(&opts, "{sv}", "session_handle_token", g_variant_new_string("cs_session"));
    results = portal_request(conn, "CreateSession", g_variant_new("(a{sv})", &opts), "cs_create");
    if (!g_variant_lookup(results, "session_handle", "s", &session)) die("portal returned no session");
    g_variant_unref(results);

    g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string("cs_select"));
    g_variant_builder_add(&opts, "{sv}", "types", g_variant_new_uint32(SOURCE_MONITOR));
    g_variant_builder_add(&opts, "{sv}", "multiple", g_variant_new_boolean(FALSE));
    if (version >= 2)
        g_variant_builder_add(&opts, "{sv}", "cursor_mode", g_variant_new_uint32(cursor_mode));
    if (version >= 4)
    {
        g_variant_builder_add(&opts, "{sv}", "persist_mode", g_variant_new_uint32(PERSIST_UNTIL_REVOKED));
        if ((token = read_token()))
            g_variant_builder_add(&opts, "{sv}", "restore_token", g_variant_new_take_string(token));
    }
    results = portal_request(conn, "SelectSources", g_variant_new("(oa{sv})", session, &opts), "cs_select");
    g_variant_unref(results);

    g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string("cs_start"));
    results = portal_request(conn, "Start", g_variant_new("(osa{sv})", session, "", &opts), "cs_start");
    if (!(streams = g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})")))
            || g_variant_n_children(streams) < 1)
        die("portal returned no stream");
    g_variant_get_child(streams, 0, "(u@a{sv})", node_id, NULL);
    if (g_variant_lookup(results, "restore_token", "s", &new_token))
        save_token(new_token);
    g_free(new_token);
    g_variant_unref(streams);
    g_variant_unref(results);

    g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
    reply = g_dbus_connection_call_with_unix_fd_list_sync(conn, PORTAL_NAME, PORTAL_PATH, SCREENCAST_IF,
            "OpenPipeWireRemote", g_variant_new("(oa{sv})", session, &opts), G_VARIANT_TYPE("(h)"),
            G_DBUS_CALL_FLAGS_NONE, -1, NULL, &fds, NULL, &err);
    if (!reply) die(err->message);
    g_variant_get(reply, "(h)", &handle);
    fd = g_unix_fd_list_get(fds, handle, &err);
    if (fd < 0) die(err->message);
    g_variant_unref(reply);
    g_object_unref(fds);
    g_free(session);
    return fd;
}

/* ---- PipeWire stream ---- */

static void on_param_changed(void *data, uint32_t id, const struct spa_pod *param)
{
    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[1];
    uint32_t media_type, media_subtype;

    if (!param || id != SPA_PARAM_Format) return;
    if (spa_format_parse(param, &media_type, &media_subtype) < 0
            || media_type != SPA_MEDIA_TYPE_video || media_subtype != SPA_MEDIA_SUBTYPE_raw)
        return;
    spa_format_video_raw_parse(param, &format);
    /* BGRx leaves the 4th byte undefined; make it opaque for consumers that look at alpha. */
    force_alpha = format.format == SPA_VIDEO_FORMAT_BGRx;

    if (csfb_writer_setup(&csfb, format.size.width, format.size.height) < 0)
        die("cannot set up frame file");

    params[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
    pw_stream_update_params(stream, params, 1);
}

static void on_process(void *data)
{
    struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
    struct spa_data *d;
    uint32_t width = format.size.width, height = format.size.height, y, x, idx;
    int32_t src_stride;
    uint8_t *src, *dst;

    if (!b) return;
    d = &b->buffer->datas[0];
    /* Cursor-only updates arrive as empty chunks; corrupted ones are skipped too. */
    if (csfb.hdr && d->data && d->chunk->size && !(d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)
            && csfb.hdr->width == width && csfb.hdr->height == height)
    {
        src_stride = d->chunk->stride ? d->chunk->stride : (int32_t)width * 4;
        src = (uint8_t *)d->data + d->chunk->offset;
        idx = csfb_writer_begin(&csfb);
        dst = csfb_writer_frame(&csfb, idx);
        for (y = 0; y < height; y++)
        {
            memcpy(dst + y * width * 4, src + y * src_stride, width * 4);
            if (force_alpha)
                for (x = 0; x < width; x++) ((uint32_t *)(dst + y * width * 4))[x] |= 0xff000000u;
        }
        csfb_writer_end(&csfb, idx, 1, now_ns());
    }
    pw_stream_queue_buffer(stream, b);
}

static void on_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
    {
        fprintf(stderr, "cs-capture-pw: stream %s%s%s\n", pw_stream_state_as_string(state),
                error ? ": " : "", error ? error : "");
        pw_main_loop_quit(pw_loop);
    }
}

static const struct pw_stream_events stream_events =
{
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .param_changed = on_param_changed,
    .process = on_process,
};

static void on_signal(int sig)
{
    csfb_writer_close(&csfb);
    _exit(0);
}

int main(int argc, char **argv)
{
    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[1];
    struct pw_context *context;
    struct pw_core *core;
    GDBusConnection *conn;
    uint32_t node_id;
    int opt, fd;

    token_file = g_build_filename(g_get_user_state_dir(), "clickshare", "portal-restore-token", NULL);
    while ((opt = getopt(argc, argv, "f:T:Ch")) != -1)
    {
        switch (opt)
        {
        case 'f': csfb.path = optarg; break;
        case 'T': token_file = *optarg ? optarg : NULL; break;
        case 'C': cursor_mode = CURSOR_HIDDEN; break;
        default:
            fprintf(stderr, "usage: %s [-f PATH] [-T TOKEN_FILE (\"\" = don't remember)] [-C (no cursor)]\n", argv[0]);
            return opt == 'h' ? 0 : 1;
        }
    }

    if (!(conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL))) die("no D-Bus session bus");
    fd = portal_start(conn, &node_id);
    fprintf(stderr, "cs-capture-pw: portal stream node %u\n", node_id);

    pw_init(&argc, &argv);
    pw_loop = pw_main_loop_new(NULL);
    context = pw_context_new(pw_main_loop_get_loop(pw_loop), NULL, 0);
    if (!(core = pw_context_connect_fd(context, fd, NULL, 0))) die("cannot connect to PipeWire");

    stream = pw_stream_new(core, "clickshare-capture",
                           pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                             PW_KEY_MEDIA_ROLE, "Screen", NULL));
    struct spa_hook listener;
    pw_stream_add_listener(stream, &listener, &stream_events, NULL);

    params[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx,
                                                            SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080),
                                                                  &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(60, 1),
                                                                      &SPA_FRACTION(0, 1), &SPA_FRACTION(240, 1)));
    if (pw_stream_connect(stream, PW_DIRECTION_INPUT, node_id,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1) < 0)
        die("cannot connect PipeWire stream");

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    pw_main_loop_run(pw_loop);

    csfb_writer_close(&csfb);
    die("stream ended");
}
