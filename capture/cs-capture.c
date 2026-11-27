/*
 * cs-capture: capture a Wayland output into the shared-memory frame buffer
 * described in csfb.h, using ext-image-copy-capture-v1.
 *
 * The wl_shm pool is backed by the shared file itself, so the compositor
 * writes frames directly where the Wine side reads them; no copies here.
 *
 * Usage: cs-capture [-o OUTPUT] [-f PATH] [-r MAX_FPS] [-C]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "csfb-writer.h"

struct output
{
    struct wl_output *wl;
    char *name;
    struct output *next;
};

static struct wl_shm *shm;
static struct ext_output_image_capture_source_manager_v1 *source_manager;
static struct ext_image_copy_capture_manager_v1 *copy_manager;
static struct output *outputs;

static struct ext_image_copy_capture_session_v1 *session;
static uint32_t pending_width, pending_height;
static bool have_xrgb, have_argb;

static struct csfb_writer csfb = { .path = CSFB_DEFAULT_PATH, .fd = -1 };
static struct wl_shm_pool *pool;
static struct wl_buffer *buffers[CSFB_NBUF];
static uint32_t width, height, shm_format;

static struct ext_image_copy_capture_frame_v1 *frame;
static uint32_t frame_buf;
static long min_frame_ns;
static struct timespec last_capture;

static void die(const char *msg)
{
    fprintf(stderr, "cs-capture: %s\n", msg);
    exit(1);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* ---- wl_output (for names) ---- */

static void output_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                            int32_t subpixel, const char *make, const char *model, int32_t transform) {}
static void output_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {}
static void output_done(void *data, struct wl_output *o) {}
static void output_scale(void *data, struct wl_output *o, int32_t factor) {}
static void output_name(void *data, struct wl_output *o, const char *name)
{
    struct output *out = data;
    free(out->name);
    out->name = strdup(name);
}
static void output_description(void *data, struct wl_output *o, const char *desc) {}

static const struct wl_output_listener output_listener =
{
    output_geometry, output_mode, output_done, output_scale, output_name, output_description,
};

/* ---- registry ---- */

static void registry_global(void *data, struct wl_registry *reg, uint32_t id, const char *iface, uint32_t version)
{
    if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(reg, id, &wl_shm_interface, 1);
    else if (!strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name))
        source_manager = wl_registry_bind(reg, id, &ext_output_image_capture_source_manager_v1_interface, 1);
    else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name))
        copy_manager = wl_registry_bind(reg, id, &ext_image_copy_capture_manager_v1_interface, 1);
    else if (!strcmp(iface, wl_output_interface.name) && version >= 4)
    {
        struct output *out = calloc(1, sizeof(*out));
        out->wl = wl_registry_bind(reg, id, &wl_output_interface, 4);
        wl_output_add_listener(out->wl, &output_listener, out);
        out->next = outputs;
        outputs = out;
    }
}

static void registry_global_remove(void *data, struct wl_registry *reg, uint32_t id) {}

static const struct wl_registry_listener registry_listener = { registry_global, registry_global_remove };

/* ---- shared frame buffer ---- */

static void destroy_buffers(void)
{
    for (unsigned i = 0; i < CSFB_NBUF; i++)
        if (buffers[i]) wl_buffer_destroy(buffers[i]), buffers[i] = NULL;
    if (pool) wl_shm_pool_destroy(pool), pool = NULL;
}

static void setup_buffers(uint32_t w, uint32_t h)
{
    destroy_buffers();
    width = w;
    height = h;
    if (csfb_writer_setup(&csfb, w, h) < 0)
        die("cannot set up frame file");

    /* The compositor writes captures straight into the shared frames. */
    pool = wl_shm_create_pool(shm, csfb.fd, csfb.size);
    for (unsigned i = 0; i < CSFB_NBUF; i++)
        buffers[i] = wl_shm_pool_create_buffer(pool, csfb_frame_offset(csfb.hdr, i), w, h, csfb.hdr->stride, shm_format);
}

/* ---- capture frames ---- */

static const struct ext_image_copy_capture_frame_v1_listener frame_listener;

static void start_capture(void)
{
    if (frame || !csfb.hdr) return;

    if (min_frame_ns)
    {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (now.tv_sec - last_capture.tv_sec) * 1000000000l + (now.tv_nsec - last_capture.tv_nsec);
        if (elapsed < min_frame_ns)
        {
            struct timespec wait = { 0, min_frame_ns - elapsed };
            nanosleep(&wait, NULL);
        }
        clock_gettime(CLOCK_MONOTONIC, &last_capture);
    }

    frame_buf = csfb_writer_begin(&csfb);

    frame = ext_image_copy_capture_session_v1_create_frame(session);
    ext_image_copy_capture_frame_v1_add_listener(frame, &frame_listener, NULL);
    ext_image_copy_capture_frame_v1_attach_buffer(frame, buffers[frame_buf]);
    ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, width, height);
    ext_image_copy_capture_frame_v1_capture(frame);
}

static void end_frame(int publish)
{
    csfb_writer_end(&csfb, frame_buf, publish, now_ns());
    ext_image_copy_capture_frame_v1_destroy(frame);
    frame = NULL;
}

static void frame_transform(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t transform) {}
static void frame_damage(void *data, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h) {}
static void frame_presentation_time(void *data, struct ext_image_copy_capture_frame_v1 *f,
                                    uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec) {}

static void frame_ready(void *data, struct ext_image_copy_capture_frame_v1 *f)
{
    end_frame(1);
    start_capture();
}

static void frame_failed(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t reason)
{
    end_frame(0);
    if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED)
        die("capture stopped");
    /* buffer_constraints: the session will send new constraints and done; retry then. */
    if (reason != EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS)
        start_capture();
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener =
{
    frame_transform, frame_damage, frame_presentation_time, frame_ready, frame_failed,
};

/* ---- session ---- */

static void session_buffer_size(void *data, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h)
{
    pending_width = w;
    pending_height = h;
}

static void session_shm_format(void *data, struct ext_image_copy_capture_session_v1 *s, uint32_t format)
{
    if (format == WL_SHM_FORMAT_XRGB8888) have_xrgb = true;
    if (format == WL_SHM_FORMAT_ARGB8888) have_argb = true;
}

static void session_dmabuf_device(void *data, struct ext_image_copy_capture_session_v1 *s, struct wl_array *dev) {}
static void session_dmabuf_format(void *data, struct ext_image_copy_capture_session_v1 *s,
                                  uint32_t format, struct wl_array *modifiers) {}

static void session_done(void *data, struct ext_image_copy_capture_session_v1 *s)
{
    uint32_t format = have_xrgb ? WL_SHM_FORMAT_XRGB8888 : have_argb ? WL_SHM_FORMAT_ARGB8888 : 0;

    if (!have_xrgb && !have_argb) die("compositor offers no 32-bit BGRX/BGRA shm format");
    if (pending_width != width || pending_height != height || format != shm_format || !csfb.hdr)
    {
        if (frame) return; /* the in-flight frame will fail with buffer_constraints first */
        shm_format = format;
        setup_buffers(pending_width, pending_height);
    }
    have_xrgb = have_argb = false;
    start_capture();
}

static void session_stopped(void *data, struct ext_image_copy_capture_session_v1 *s)
{
    die("capture session stopped (output gone?)");
}

static const struct ext_image_copy_capture_session_v1_listener session_listener =
{
    session_buffer_size, session_shm_format, session_dmabuf_device, session_dmabuf_format,
    session_done, session_stopped,
};

/* libwayland retries poll() on EINTR, so clean up right here (unlink and a store are signal-safe). */
static void on_signal(int sig)
{
    csfb_writer_close(&csfb);
    _exit(0);
}

int main(int argc, char **argv)
{
    const char *output_name = NULL;
    uint32_t options = EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS;
    struct wl_display *display;
    struct output *out;
    int opt;

    while ((opt = getopt(argc, argv, "o:f:r:Ch")) != -1)
    {
        switch (opt)
        {
        case 'o': output_name = optarg; break;
        case 'f': csfb.path = optarg; break;
        case 'r': min_frame_ns = atoi(optarg) > 0 ? 1000000000l / atoi(optarg) : 0; break;
        case 'C': options = 0; break;
        default:
            fprintf(stderr, "usage: %s [-o OUTPUT] [-f PATH] [-r MAX_FPS] [-C (no cursor)]\n", argv[0]);
            return opt == 'h' ? 0 : 1;
        }
    }

    if (!(display = wl_display_connect(NULL))) die("cannot connect to Wayland display");
    wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, NULL);
    wl_display_roundtrip(display); /* globals */
    wl_display_roundtrip(display); /* output names */

    if (!shm || !source_manager || !copy_manager)
        die("compositor lacks wl_shm or ext-image-copy-capture-v1");

    for (out = outputs; out; out = out->next)
        if (!output_name || (out->name && !strcmp(out->name, output_name))) break;
    if (!out) die("output not found");

    struct ext_image_capture_source_v1 *source =
        ext_output_image_capture_source_manager_v1_create_source(source_manager, out->wl);
    session = ext_image_copy_capture_manager_v1_create_session(copy_manager, source, options);
    ext_image_copy_capture_session_v1_add_listener(session, &session_listener, NULL);
    fprintf(stderr, "cs-capture: output %s\n", out->name ? out->name : "?");

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    while (wl_display_dispatch(display) != -1)
        ;

    csfb_writer_close(&csfb);
    die("lost connection to the compositor");
}
