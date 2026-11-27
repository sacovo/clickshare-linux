/*
 * ClickShare frame buffer: shared-memory layout between cs-capture (Linux,
 * Wayland screen capture) and the patched Wine dxgi.dll (desktop duplication).
 *
 * The file is CSFB_HEADER_SIZE bytes of header followed by nbuf frames of
 * stride * height bytes each. The compositor writes captures straight into a
 * frame that is not `latest`; once complete the writer bumps that frame's seq
 * to an even value, then publishes it via `latest` and `frame_count`.
 *
 * A reader copies frame[latest] and accepts the copy only if buf_seq[latest]
 * was even and unchanged before and after the copy.
 *
 * Shared by 64-bit Linux and 32-bit mingw code: keep every field naturally
 * aligned so both ABIs agree on the layout.
 */
#ifndef CSFB_H
#define CSFB_H

#include <stdint.h>

#define CSFB_MAGIC        0x42465343u /* "CSFB" */
#define CSFB_VERSION      1u
#define CSFB_NBUF         3u
#define CSFB_HEADER_SIZE  4096u
#define CSFB_DEFAULT_PATH "/dev/shm/clickshare-frame"

/* Pixel formats, in memory byte order. */
#define CSFB_FMT_BGRX 0u /* wl_shm XRGB8888 == DXGI_FORMAT_B8G8R8A8_UNORM (alpha undefined) */

struct csfb_header
{
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint32_t nbuf;
    volatile uint32_t latest;            /* index of newest complete frame */
    volatile uint64_t frame_count;       /* number of frames published, 0 = none yet */
    volatile uint64_t timestamp_ns;      /* CLOCK_MONOTONIC of frame[latest] */
    volatile uint64_t buf_seq[CSFB_NBUF];/* odd while the frame is being written */
    uint32_t writer_pid;
    uint32_t reserved;
};

_Static_assert(sizeof(struct csfb_header) == 80, "csfb_header layout");
_Static_assert(__builtin_offsetof(struct csfb_header, frame_count) == 32, "csfb_header layout");

static inline uint64_t csfb_frame_offset(const struct csfb_header *h, uint32_t i)
{
    return CSFB_HEADER_SIZE + (uint64_t)i * h->stride * h->height;
}

static inline uint64_t csfb_file_size(uint32_t stride, uint32_t height)
{
    return CSFB_HEADER_SIZE + (uint64_t)CSFB_NBUF * stride * height;
}

#endif
