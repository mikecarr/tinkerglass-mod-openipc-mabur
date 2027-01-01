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
    char text[256], text_drawn[256];
    int at, wide, high; /* the two lines: first row, size in pixels; 0: not there */
} o = {.lock = -1};

enum { PAD = 4, MOST_PARTS = 10, GAP = 2 /* letters between two parts */ };
static struct { int w, h, advance, count; const unsigned char *codes, *masks; } letters; /* PAD on each side is for the shadow */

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

/* mabur's display font, see stats_font.py */
static void load_letters(const char *path)
{
    static unsigned char *all;
    uint32_t v[17];
    long size = 0;
    FILE *f = fopen(path, "rb");
    if (f && !fseek(f, 0, SEEK_END) && (size = ftell(f)) > (long)sizeof v && !all && (all = malloc(size))) {
        rewind(f);
        if (fread(all, 1, size, f) == (size_t)size) {
            memcpy(v, all, sizeof v);
            const uint32_t *d = v + 8; /* px, w, h, advance, baseline, count, 0, where (64 bits) */
            if (v[0] == 0x544E4647 && v[1] == 1 && d[1] <= 100 && d[2] <= 200 && d[3] > 0 && d[3] + 2 * PAD <= d[1] && d[2] > 2 * PAD && d[5] <= 1000 && !d[8] &&
                d[7] <= size && d[5] * (4 + 2l * d[1] * d[2]) <= size - (long)d[7])
                letters.w = d[1], letters.h = d[2], letters.advance = d[3], letters.count = d[5], letters.codes = all + d[7], letters.masks = letters.codes + 4 * d[5];
        }
    }
    if (f)
        fclose(f);
    if (!letters.count)
        fprintf(stderr, "osd: no usable %s, so nothing about the link\n", path);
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
    snprintf(path[0], sizeof path[0], "%s/stats.gfont", fonts);
    load_letters(path[0]);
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
    o.high = 0;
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

static int is_free(const uint16_t *cells, int count)
{
    for (int i = 0; i < count; i++)
        if ((cells[i] & 255) != 0 && (cells[i] & 255) != ' ')
            return 0;
    return 1;
}

void osd_bar(const char *text)
{
    snprintf(o.text, sizeof o.text, "%s", text);
}

static uint32_t next_code(const char **text)
{
    const unsigned char *p = (const unsigned char *)*text;
    int more = *p >= 0xf0 ? 3 : *p >= 0xe0 ? 2 : *p >= 0xc0 ? 1 : 0;
    uint32_t c = more ? *p & (0x3f >> more) : *p;
    for (p++; more && (*p & 0xc0) == 0x80; more--)
        c = c << 6 | (*p++ & 0x3f);
    *text = (const char *)p;
    return c;
}

static void draw_letter(uint32_t code, int x, int y) /* white, with a dark shadow; the next one's shadow may lie over it */
{
    int i = 0;
    uint32_t c = 0;
    while (i < letters.count && (memcpy(&c, letters.codes + 4 * i, 4), c != code))
        i++;
    if (i == letters.count)
        return;
    const unsigned char *from = letters.masks + 2l * i * letters.w * letters.h;
    for (int v = 0; v < letters.h; v++)
        for (int u = 0; u < letters.w; u++, from += 2) {
            uint32_t *to = tg_popup_pixels(o.card) + (size_t)(y + v) * o.card->w + x + u;
            uint32_t light = from[0], a = light + (255 - light) * from[1] / 255, was = *to >> 24, lit = *to & 255;
            a += was * (255 - a) / 255, light += lit * (255 - light) / 255;
            a = a < light ? light : a;
            *to = a << 24 | light * 0x10101;
        }
}

/* Goes through the two lines; with `top` it draws them there. Returns their width. */
static int bar(const char *text, int top)
{
    static int widest[MOST_PARTS]; /* in letters, so far: else all of it would move with every new digit */
    int width = 0;
    for (int again = 0; again < 2; again++) { /* first only the widths */
        const char *p = text;
        for (int line = 0; line < 2 && *p; line++) {
            int x = 0, n = 0;
            for (int part = 0; *p && *p != '\n'; part += *p == '\t', p += *p == '\t', n = 0) {
                while (*p && *p != '\t' && *p != '\n') {
                    uint32_t c = next_code(&p);
                    int left = (x + n++) * letters.advance;
                    if (again && top >= 0 && left + letters.w <= o.card->w)
                        draw_letter(c, left, top + line * (letters.h - 2 * PAD));
                }
                if (part < MOST_PARTS) {
                    widest[part] = n > widest[part] ? n : widest[part];
                    width = x + n > width ? x + n : width;
                    x += widest[part] + GAP;
                }
            }
            p += *p == '\n';
        }
    }
    width = width * letters.advance + 2 * PAD;
    return width > o.card->w ? o.card->w : width;
}

/* The lowest rows in the lower half where nothing else is, or -1. It stays where it is, if it can. */
static int place(int rows, int cols, const uint16_t *cells, int wide, int high)
{
    int need = (high + o.h - 1) / o.h, across = (wide + o.w - 1) / o.w, ok = 0;
    for (int r = o.high ? o.at : rows - need, first = 1; r >= rows / 2; r = first && o.high ? rows - need : r - 1, first = 0) {
        ok = r + need <= rows;
        for (int i = r; ok && i < r + need; i++)
            ok = is_free(cells + i * cols, across < cols ? across : cols);
        if (ok)
            return r;
    }
    return -1;
}

static struct { int x0, y0, x1, y1; } dirty;
static void changed(int x0, int y0, int x1, int y1)
{
    if (!dirty.x1) {
        __atomic_store_n(&o.card->seq, o.card->seq + 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        dirty.x0 = x0, dirty.y0 = y0;
    }
    dirty.x0 = x0 < dirty.x0 ? x0 : dirty.x0, dirty.x1 = x1 > dirty.x1 ? x1 : dirty.x1;
    dirty.y0 = y0 < dirty.y0 ? y0 : dirty.y0, dirty.y1 = y1 > dirty.y1 ? y1 : dirty.y1;
}

int osd_show(int rows, int cols, const uint16_t *cells)
{
    if ((!o.card || rows != o.rows || cols != o.cols) && new_card(rows, cols))
        return -1;
    memset(&dirty, 0, sizeof dirty);
    const char *text = letters.count ? o.text : "";
    int high = *text ? 2 * letters.h - 2 * PAD : 0, wide = high ? bar(text, -1) : 0, at = high ? place(rows, cols, cells, wide, high) : -1;
    high = at < 0 ? 0 : high;
    int renew = high != o.high || (high && (at != o.at || wide != o.wide || strcmp(text, o.text_drawn)));
    if (renew && o.high) {
        changed(0, o.at * o.h, o.wide, o.at * o.h + o.high);
        for (int y = 0; y < o.high; y++)
            memset(tg_popup_pixels(o.card) + (size_t)(o.at * o.h + y) * o.card->w, 0, 4l * o.wide);
    }
    for (int i = 0; i < rows * cols; i++) {
        int code = cells[i] & 255, r = i / cols, c = i % cols; /* the rest is the font page: Betaflight has colours there */
        if (code == ' ' || code >= o.font->codes)
            code = 0;
        if (code == o.drawn[i])
            continue;
        changed(c * o.w, r * o.h, (c + 1) * o.w, (r + 1) * o.h);
        draw(r, c, code);
        o.drawn[i] = code;
    }
    if (renew && high) {
        changed(0, at * o.h, wide, at * o.h + high);
        bar(text, at * o.h);
        strcpy(o.text_drawn, text);
    }
    o.at = at, o.wide = wide, o.high = high;
    if (dirty.x1) {
        uint32_t seq = o.card->seq + 1;
        o.card->dx0 = dirty.x0, o.card->dx1 = dirty.x1, o.card->dy0 = dirty.y0, o.card->dy1 = dirty.y1;
        __atomic_store_n(&o.card->seq, seq ? seq : 2, __ATOMIC_RELEASE);
    }
    return 0;
}

void osd_rec(int rows, int cols, uint16_t *cells)
{
    static int row, col, of_rows, of_cols; /* it stays where it was, if it can */
    if (rows != of_rows || cols != of_cols || !is_free(cells + row * cols + col, 5 /* " REC " */)) {
        of_rows = of_cols = 0;
        for (int r = 0; r < rows && !of_rows; r++)
            for (int c = cols - 5; c >= 0 && !of_rows; c--)
                if (is_free(cells + r * cols + c, 5))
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
