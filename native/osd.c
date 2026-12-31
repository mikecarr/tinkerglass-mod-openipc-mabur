/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "osd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>

#include "tg_popup.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "dpf.h"
#pragma GCC diagnostic pop

enum { WIDTH = 1920, HEIGHT = 1080, MOST_CELLS = 60 * 22, COLUMNS = 16 };

typedef struct { int w, h, codes; uint32_t *pixels; } sheet; /* premultiplied, 16 cells a row */

static struct {
    int lock;
    char path[256], lock_path[256], new_path[264];
    sheet sheets[2]; /* cells of 44x66 and of 36x54 */
    int rows, cols, w, h; /* of the card: its cells and their size */
    const sheet *font;
    uint16_t drawn[MOST_CELLS];
    tg_popup_hdr *card;
    size_t bytes;
} o = {.lock = -1};

static int fail(const char *what)
{
    fprintf(stderr, "osd: %s: %s\n", what, strerror(errno));
    return -1;
}

static int load(sheet *to, dpack *text, dpack *icons, const char *name)
{
    dsheet *s, *ts;
    unsigned char *i = sheet_pixels(icons, name, &s, 0), *t = sheet_pixels(text, name, &ts, 0);
    unsigned char *all = i && t && text_fits(ts, s) ? malloc((size_t)s->frame_w * s->frame_h * 4) : NULL;
    if (all) {
        compose(all, t, ts, i, s);
        *to = (sheet){s->cell_w, s->cell_h, s->cols * s->rows, (uint32_t *)all};
        for (size_t p = 0; p < (size_t)s->frame_w * s->frame_h; p++) {
            const unsigned char *c = all + 4 * p;
            uint32_t a = c[3];
            to->pixels[p] = a << 24 | (c[0] * a + 127) / 255 << 16 | (c[1] * a + 127) / 255 << 8 | (c[2] * a + 127) / 255;
        }
    }
    free(i), free(t);
    return all ? 0 : -1;
}

static int take_lock(void)
{
    const char *root = getenv("TG_RUN_ROOT");
    root = root && *root ? root : "/data/tinkerglass/run";
    snprintf(o.path, sizeof o.path, "%s/%s", root, "display/overlay");
    snprintf(o.new_path, sizeof o.new_path, "%s.new", o.path);
    snprintf(o.lock_path, sizeof o.lock_path, "%s.lock", o.path);
    int fd = open(o.lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB); i++) { /* tinkerglass looks at it for a moment every 20 ms */
        if (i == 50)
            return close(fd), errno = EBUSY, -1;
        usleep(5000);
    }
    return fd;
}

int osd_open(const char *fonts)
{
    char path[2][512];
    snprintf(path[0], sizeof path[0], "%s/osd-text.dpf", fonts);
    snprintf(path[1], sizeof path[1], "%s/osd-icons.dpf", fonts);
    dpack *text = pack_load(path[0], NULL), *icons = pack_load(path[1], NULL);
    if (!text || !icons || load(&o.sheets[0], text, icons, "MxDisplayPortBFAutoFont") || load(&o.sheets[1], text, icons, "MxDisplayPortBFHDFont"))
        return fprintf(stderr, "osd: no usable font in %s\n", fonts), -1;
    if ((o.lock = take_lock()) < 0)
        return fail("another mod draws above the video");
    unlink(o.path);
    return 0;
}

/* A card for a new number of cells: as large as fits, and in the middle */
static int new_card(int rows, int cols)
{
    if (rows < 1 || cols < 1 || rows * cols > MOST_CELLS)
        return errno = EINVAL, fail("the size of the screen");
    const sheet *f = &o.sheets[0];
    if (f->w * cols > WIDTH || f->h * rows > HEIGHT)
        f = &o.sheets[1];
    int w = f->w, h = f->h;
    if (w * cols > WIDTH)
        h = h * (WIDTH / cols) / w, w = WIDTH / cols;
    if (h * rows > HEIGHT)
        w = w * (HEIGHT / rows) / h, h = HEIGHT / rows;
    size_t bytes = sizeof(tg_popup_hdr) + (size_t)4 * w * cols * h * rows;
    unlink(o.new_path);
    int fd = open(o.new_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0)
        return fail(o.new_path);
    void *m = ftruncate(fd, bytes) ? MAP_FAILED : mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED)
        return unlink(o.new_path), fail(o.new_path);
    tg_popup_hdr *card = m;
    *card = (tg_popup_hdr){.magic = TG_POPUP_MAGIC, .x = (WIDTH - w * cols) / 2, .y = (HEIGHT - h * rows) / 2, .w = w * cols, .h = h * rows};
    if (rename(o.new_path, o.path))
        return munmap(m, bytes), unlink(o.new_path), fail(o.path);
    if (o.card)
        munmap(o.card, o.bytes);
    o.card = card, o.bytes = bytes, o.font = f;
    o.rows = rows, o.cols = cols, o.w = w, o.h = h;
    memset(o.drawn, 0, sizeof o.drawn);
    return 0;
}

static void draw(int row, int col, int code)
{
    const sheet *f = o.font;
    int line = f->w * COLUMNS;
    const uint32_t *from = code ? f->pixels + code / COLUMNS * f->h * line + code % COLUMNS * f->w : NULL;
    for (int y = 0; y < o.h; y++) {
        uint32_t *to = tg_popup_pixels(o.card) + (size_t)(row * o.h + y) * o.card->w + col * o.w;
        if (!from)
            memset(to, 0, 4 * o.w);
        else if (o.w == f->w && o.h == f->h)
            memcpy(to, from + y * line, 4 * o.w);
        else
            for (int x = 0; x < o.w; x++) { /* smaller: the mean of the pixels it covers */
                int x0 = x * f->w / o.w, x1 = ((x + 1) * f->w - 1) / o.w, y0 = y * f->h / o.h, y1 = ((y + 1) * f->h - 1) / o.h;
                uint32_t sum[4] = {0}, n = (x1 - x0 + 1) * (y1 - y0 + 1), p = 0;
                for (int v = y0; v <= y1; v++)
                    for (int u = x0; u <= x1; u++)
                        for (int k = 0; k < 4; k++)
                            sum[k] += from[v * line + u] >> 8 * k & 255;
                for (int k = 0; k < 4; k++)
                    p |= sum[k] / n << 8 * k;
                to[x] = p;
            }
    }
}

int osd_show(int rows, int cols, const uint16_t *cells)
{
    if ((!o.card || rows != o.rows || cols != o.cols) && new_card(rows, cols))
        return -1;
    int x0 = cols, y0 = rows, x1 = 0, y1 = 0;
    uint32_t seq = o.card->seq;
    for (int i = 0; i < rows * cols; i++) {
        int code = cells[i] & 255, r = i / cols, c = i % cols; /* the rest is the font page: Betaflight has colours there */
        if (code == ' ' || code >= o.font->codes)
            code = 0;
        if (code == o.drawn[i])
            continue;
        if (!x1) {
            __atomic_store_n(&o.card->seq, seq + 1, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
        draw(r, c, code);
        o.drawn[i] = code;
        x0 = c < x0 ? c : x0, x1 = c >= x1 ? c + 1 : x1;
        y0 = r < y0 ? r : y0, y1 = r + 1;
    }
    if (x1) {
        o.card->dx0 = x0 * o.w, o.card->dx1 = x1 * o.w, o.card->dy0 = y0 * o.h, o.card->dy1 = y1 * o.h;
        __atomic_store_n(&o.card->seq, seq + 2 ? seq + 2 : 2, __ATOMIC_RELEASE);
    }
    return 0;
}

static int is_free(const uint16_t *cells)
{
    for (int i = 0; i < 5; i++) /* " REC " */
        if ((cells[i] & 255) != 0 && (cells[i] & 255) != ' ')
            return 0;
    return 1;
}

void osd_rec(int rows, int cols, uint16_t *cells)
{
    static int row, col, of_rows, of_cols; /* it stays where it was, if it can */
    if (rows != of_rows || cols != of_cols || !is_free(cells + row * cols + col)) {
        of_rows = of_cols = 0;
        for (int r = 0; r < rows && !of_rows; r++)
            for (int c = cols - 5; c >= 0 && !of_rows; c--)
                if (is_free(cells + r * cols + c))
                    row = r, col = c, of_rows = rows, of_cols = cols;
    }
    for (int i = 0; i < 3 && of_rows; i++)
        cells[row * cols + col + 1 + i] = "REC"[i];
}

void osd_clean(void)
{
    if (o.lock < 0 && (o.lock = take_lock()) < 0)
        return;
    unlink(o.path), unlink(o.new_path);
    close(o.lock);
    o.lock = -1;
}
