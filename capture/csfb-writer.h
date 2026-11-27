/*
 * Writer side of the shared frame buffer (csfb.h), shared by the capture helpers.
 * POSIX only; the Wine side includes just csfb.h.
 */
#ifndef CSFB_WRITER_H
#define CSFB_WRITER_H

#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include "csfb.h"

struct csfb_writer
{
    const char *path;
    int fd;
    struct csfb_header *hdr;
    size_t size;
};

/* (Re)size the file for w x h BGRX frames and reset the header. Returns 0 on success. */
static inline int csfb_writer_setup(struct csfb_writer *w, uint32_t width, uint32_t height)
{
    uint32_t stride = width * 4;

    if (w->hdr) munmap(w->hdr, w->size), w->hdr = NULL;
    w->size = csfb_file_size(stride, height);
    if (w->fd < 0 && (w->fd = open(w->path, O_RDWR | O_CREAT, 0600)) < 0) return -1;
    if (ftruncate(w->fd, w->size) < 0) return -1;
    if ((w->hdr = (struct csfb_header *)mmap(NULL, w->size, PROT_READ | PROT_WRITE, MAP_SHARED, w->fd, 0))
            == (struct csfb_header *)MAP_FAILED)
        return w->hdr = NULL, -1;

    /* Invalidate while (re)initialising so readers don't trust the geometry. */
    __atomic_store_n(&w->hdr->magic, 0, __ATOMIC_RELEASE);
    w->hdr->version = CSFB_VERSION;
    w->hdr->width = width;
    w->hdr->height = height;
    w->hdr->stride = stride;
    w->hdr->format = CSFB_FMT_BGRX;
    w->hdr->nbuf = CSFB_NBUF;
    w->hdr->latest = 0;
    w->hdr->frame_count = 0;
    w->hdr->timestamp_ns = 0;
    for (unsigned i = 0; i < CSFB_NBUF; i++) w->hdr->buf_seq[i] = 0;
    w->hdr->writer_pid = getpid();
    __atomic_store_n(&w->hdr->magic, CSFB_MAGIC, __ATOMIC_RELEASE);

    fprintf(stderr, "capturing %ux%u into %s\n", width, height, w->path);
    return 0;
}

/* Pick the frame to write next (never the one readers are pointed at) and mark it busy. */
static inline uint32_t csfb_writer_begin(struct csfb_writer *w)
{
    uint32_t idx = (__atomic_load_n(&w->hdr->latest, __ATOMIC_ACQUIRE) + 1) % CSFB_NBUF;
    __atomic_add_fetch(&w->hdr->buf_seq[idx], 1, __ATOMIC_ACQ_REL); /* odd: being written */
    return idx;
}

/* Finish writing frame idx; publish it if complete. */
static inline void csfb_writer_end(struct csfb_writer *w, uint32_t idx, int publish, uint64_t timestamp_ns)
{
    __atomic_add_fetch(&w->hdr->buf_seq[idx], 1, __ATOMIC_ACQ_REL); /* even: stable */
    if (!publish) return;
    w->hdr->timestamp_ns = timestamp_ns;
    __atomic_store_n(&w->hdr->latest, idx, __ATOMIC_RELEASE);
    __atomic_add_fetch(&w->hdr->frame_count, 1, __ATOMIC_ACQ_REL);
}

static inline uint8_t *csfb_writer_frame(struct csfb_writer *w, uint32_t idx)
{
    return (uint8_t *)w->hdr + csfb_frame_offset(w->hdr, idx);
}

/* Mark the buffer invalid and remove the file; async-signal-safe. */
static inline void csfb_writer_close(struct csfb_writer *w)
{
    if (w->hdr) __atomic_store_n(&w->hdr->magic, 0, __ATOMIC_RELEASE);
    unlink(w->path);
}

#endif
