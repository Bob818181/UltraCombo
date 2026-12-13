// HD layered stages (see hdlayer.h).
//
// How the game draws the canyon (KI1, stage 5), read from its code: a
// layout (pointed to from ly_layout) gives the cliff bitmap's width and
// which of its rows go where on screen; ly_table points at the data:
//   [0]  the bridge's palette (byte offsets into 16-bit colours)
//   [1]  the cliff bitmap, 15-bit, scrolled so column (width/2 - camera)
//        is at the left edge
//   [2]  the bridge's sprites: 32 views of a log by screen position, posts
//   [12..15] the haze, 4 copies shifted by 0..3 pixels (drawn 4 at a time)
//   [16..] the sky's frames: runs of (count-1, colour) across 320x80
// Each frame it draws the sky (and stretches its top 4 rows over the 8
// above, repeats its last row 10 times below), the cliff's top rows only
// where they aren't 0 (the first one half and half with the sky: a soft
// edge), the rest of the cliff, the haze added with saturation, then the
// bridge: logs as scaled sprites, rows stored bottom up, palette indexes.
// The fighters and the score bar go over that.
//
// We redo that drawing from RAM and compare it with the shown picture:
// where they agree, the pixel is background and the HD layers drawn the
// same way show there. The picture can be from a frame or two before the
// RAM we read, so what the game drew with is noted at every vblank and the
// note that matches the picture best is used.
#include "hdlayer.h"
#include "hdbg.h"
#include "config.h"
#include "game.h"
#include "machine.h"
#include "mem.h"
#include "third_party/stb_image.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NLOGS 46
#define NHAZE 4
#define SKY_MAX 128
#define VIEWS 32
#define POST_BACK VIEWS          // the posts at the ends of the bridge, after the log views
#define POST_FRONT (VIEWS + 1)
#define IMAGES (VIEWS + 2)
#define HIST 6                  // vblanks remembered
#define SKY_CACHE 12            // decoded HD sky frames kept

static uint32_t rd32(uint32_t off)
{
    uint32_t v = 0;
    if (off <= RAM2_SIZE - 4) memcpy(&v, &ram2[off], 4);
    return v;
}

static int rd16s(uint32_t off)
{
    int16_t v = 0;
    if (off <= RAM2_SIZE - 2) memcpy(&v, &ram2[off], 2);
    return v;
}

static uint16_t rd16(uint32_t off)
{
    uint16_t v = 0;
    if (off <= RAM2_SIZE - 2) memcpy(&v, &ram2[off], 2);
    return v;
}

static uint32_t ram2_off(uint32_t va)
{
    return va - 0x88000000u < RAM2_SIZE ? va - 0x88000000u : 0;
}

static uint32_t fnv(uint32_t h, const uint8_t *p, size_t n)
{
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

// The layout's fields (16-bit, from +4), as the drawing code reads them.
typedef struct {
    int stride;                     // bitmap bytes per row
    int main_src, main_dst, main_rows;
    int top_src, top_dst, top_rows;
    int sky_dst, sky_rows, sky_frames, sky_delay, sky_extend, sky_step;
} layout_t;

// What the game drew a frame with.
typedef struct {
    bool valid;
    int cam, shake, sky, step;
    int32_t logs[NLOGS][3];
    int haze[NHAZE][4];             // left edge, top, width, height
} note_t;

static struct {
    uint32_t sample;
    int stable;
    bool ready, have_dir, broken;
    char dir[4200];
    uint32_t key;
    layout_t ly;
    uint32_t pal, bitmap, sprites, haze[4];
    int bmw, bmh;                   // cliff bitmap size in pixels
    uint16_t *sky_lr[SKY_MAX];      // the game's sky frames, decoded on use
    note_t hist[HIST];
    int hist_at;
    // HD layers: S times the game's pixels
    int S;
    uint32_t *cliff;                // bmw*S x bmh*S, alpha in the top byte
    uint32_t *haze_hd;              // 320S x 51S
    int haze_w, haze_h;
    struct { uint32_t *px; int w, h, mx, my; } view[IMAGES];   // mx, my: margin past the sprite
    bool sky_file[SKY_MAX];
    // Decoded HD sky frames. A new one is shown every other frame and takes
    // longer to decode than that, so a thread decodes the next ones ahead.
    // Slots, sky_file, sky_dir, sky_want and sky_gen are shared with it, under lock.
    struct { int n; uint32_t *px; unsigned used; bool loading; } sky_hd[SKY_CACHE];
    char sky_dir[4200];
    int sky_frames, sky_w, sky_h, sky_want;
    unsigned sky_gen;
    SDL_mutex *lock;
    SDL_cond *wake, *done;
    unsigned tick;
} st;

static void free_hd(void)
{
    free(st.cliff); st.cliff = NULL;
    free(st.haze_hd); st.haze_hd = NULL;
    for (int i = 0; i < IMAGES; i++) { free(st.view[i].px); st.view[i].px = NULL; }
    if (st.lock) SDL_LockMutex(st.lock);
    for (int i = 0; i < SKY_CACHE; i++) {
        free(st.sky_hd[i].px);
        st.sky_hd[i].px = NULL; st.sky_hd[i].n = -1; st.sky_hd[i].loading = false;
    }
    memset(st.sky_file, 0, sizeof st.sky_file);
    st.sky_want = -1;
    st.sky_gen++;
    if (st.lock) { SDL_CondBroadcast(st.done); SDL_UnlockMutex(st.lock); }
    for (int i = 0; i < SKY_MAX; i++) { free(st.sky_lr[i]); st.sky_lr[i] = NULL; }
    st.S = 0;
}

static void redo_forget(void);

static void stage_reset(void)
{
    free_hd();
    redo_forget();
    st.ready = st.have_dir = false;
    memset(st.hist, 0, sizeof st.hist);
}

static bool read_layout(layout_t *l, uint32_t lo)
{
    l->stride = rd16s(lo + 4);
    l->main_src = rd16s(lo + 6); l->main_dst = rd16s(lo + 8); l->main_rows = rd16s(lo + 10);
    l->top_src = rd16s(lo + 12); l->top_dst = rd16s(lo + 14); l->top_rows = rd16s(lo + 16);
    l->sky_dst = rd16s(lo + 18); l->sky_rows = rd16s(lo + 20); l->sky_frames = rd16s(lo + 22);
    l->sky_delay = rd16s(lo + 24); l->sky_extend = rd16s(lo + 30); l->sky_step = rd16s(lo + 32);
    // only what this code knows how to redo
    return l->stride >= 640 && l->stride <= 4096 && !(l->stride & 3)
        && l->main_src >= 0 && l->main_rows > 0 && l->main_rows <= 240
        && l->top_src >= 0 && l->top_rows >= 0 && l->top_rows <= 240
        && l->sky_rows > 0 && l->sky_rows <= 240 && l->sky_frames > 0 && l->sky_frames <= SKY_MAX
        && !rd16s(lo + 34);         // the other layers this code doesn't redo
}

// Is the canyon loaded, and which? Called at vblank.
static bool stage_check(void)
{
    if (!game.ly_layout || ram2[game.bg_stage] != game.ly_stage) { if (st.sample) { st.sample = 0; stage_reset(); } return false; }
    uint32_t lo = ram2_off(rd32(game.ly_layout)), tab = game.ly_table;
    layout_t l;
    if (!lo || !read_layout(&l, lo)) { st.sample = 0; return false; }
    uint32_t bitmap = ram2_off(rd32(tab + 4));
    int bmh = l.main_src + l.main_rows;
    if (l.top_src + l.top_rows > bmh) bmh = l.top_src + l.top_rows;
    if (!bitmap || bitmap + (uint64_t)bmh * l.stride > RAM2_SIZE) { st.sample = 0; return false; }
    uint32_t h = fnv(2166136261u, (const uint8_t *)&lo, 4);
    for (int i = 0; i < 64; i++) h = fnv(h, &ram2[bitmap + (uint32_t)(i * 1777) % (uint32_t)(bmh * l.stride)], 2);
    if (h != st.sample) { st.sample = h; st.stable = 0; stage_reset(); return false; }
    if (st.ready) return true;
    if (++st.stable < 10) return false;          // still loading

    st.ly = l;
    st.bitmap = bitmap; st.bmw = l.stride / 2; st.bmh = bmh;
    st.pal = ram2_off(rd32(tab));
    st.sprites = ram2_off(rd32(tab + 8));
    for (int i = 0; i < 4; i++) st.haze[i] = ram2_off(rd32(tab + 0x30 + 4 * i));
    for (int i = 0; i < l.sky_frames; i++)
        if (!ram2_off(rd32(tab + 0x40 + 4 * i))) return false;
    if (!st.pal || !st.sprites) return false;
    st.key = fnv(2166136261u, &ram2[bitmap], (size_t)bmh * l.stride);
    snprintf(st.dir, sizeof st.dir, "%shd-backgrounds/%08x/", data_dir(), st.key);
    char path[4300];
    snprintf(path, sizeof path, "%scliff.png", st.dir);
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    st.have_dir = f != NULL;
    st.ready = true;
    fprintf(stderr, "hd backgrounds: layered stage %08x, %s\n", st.key,
            st.have_dir ? "images found" : "no images (folder hd-backgrounds/<stage>/, cliff.png)");
    return true;
}

void hdlayer_vblank(void)
{
    if (!cfg.hd_backgrounds || !game.ly_layout || st.broken) return;
    if (!stage_check()) return;
    note_t *n = &st.hist[st.hist_at];
    st.hist_at = (st.hist_at + 1) % HIST;
    memset(n, 0, sizeof *n);
    n->cam = rd16s(game.ly_camera);
    n->shake = (int8_t)ram2[game.bg_vscroll];
    n->sky = rd16s(game.ly_sky);
    n->step = ram2[game.ly_sky_step];
    if (n->sky < 0 || n->sky >= st.ly.sky_frames) return;
    memcpy(n->logs, &ram2[game.ly_logs], sizeof n->logs);
    for (int i = 0; i < NHAZE; i++) {
        uint32_t o = game.ly_haze + 56 * i;
        int x = (int32_t)rd32(o), v = (int32_t)rd32(o + 44), w = (int32_t)rd32(o + 48);
        // the game moved it before drawing at the old place
        x -= v;
        if (x >= 440) x -= 560;
        if (x < -120) x += 560;
        n->haze[i][0] = x - (w >> 1);
        n->haze[i][1] = (int32_t)rd32(o + 4);
        n->haze[i][2] = w;
        n->haze[i][3] = (int32_t)rd32(o + 52);
    }
    n->valid = true;
}

// ---- the game's own drawing, redone at its resolution ----

static const uint16_t *sky_lr(int i)
{
    if (st.sky_lr[i]) return st.sky_lr[i];
    uint16_t *p = malloc(320 * 240 * 2);
    if (!p) return NULL;
    int rows = st.ly.sky_rows, n = 0, cnt = -1;
    uint16_t c = 0;
    uint32_t a = ram2_off(rd32(game.ly_table + 0x40 + 4 * i)) + 4;
    while (n < 320 * rows) {
        if (cnt < 0) {
            if (a + 3 > RAM2_SIZE) { free(p); return NULL; }
            cnt = ram2[a]; c = (uint16_t)(ram2[a + 1] << 8 | ram2[a + 2]); a += 3;
        }
        p[n++] = c; cnt--;
    }
    return st.sky_lr[i] = p;
}

static inline uint16_t bitmap_px(int row, int col)
{
    if (row < 0 || row >= st.bmh || col < 0 || col >= st.bmw) return 0;
    return rd16(st.bitmap + (uint32_t)row * st.ly.stride + (uint32_t)col * 2);
}

static inline int shake_rows(const note_t *n) { return n->shake >> 1; }

// first column of the bitmap on screen
static inline int bitmap_col(const note_t *n) { return st.bmw / 2 - n->cam; }

// Sky, cliff and haze as the game draws them; have[] says which pixels it drew.
static bool redo_background(const note_t *n, uint16_t rec[240][320], uint8_t have[240][320])
{
    const layout_t *l = &st.ly;
    const uint16_t *sky = sky_lr(n->sky);
    if (!sky) return false;
    memset(have, 0, 240 * 320);
    int base = shake_rows(n), t7 = base + l->sky_dst;
    // the sky, a stream of rows that starts 2 pixels left per half step
    long start = (long)t7 * 320 - (l->sky_step ? 2 * n->step : 0);
    for (int i = 0; i < 320 * l->sky_rows; i++) {
        long p = start + i;
        if (p >= 0 && p < 320 * 240) { rec[0][p] = sky[i]; have[0][p] = 1; }
    }
    if (l->sky_extend) {
        // top 4 rows, each 3 times, from 8 rows up; then the last row 10 times
        for (int k = 0; k < 12; k++) {
            int dy = t7 - 8 + k, sy = t7 + k / 3;
            if (dy < 0 || dy >= 240 || sy < 0 || sy >= 240) continue;
            memcpy(rec[dy], rec[sy], 640); memcpy(have[dy], have[sy], 320);
        }
        int last = t7 + l->sky_rows - 1;
        for (int k = 1; k <= 10; k++) {
            int dy = last + k;
            if (dy < 0 || dy >= 240 || last < 0 || last >= 240) continue;
            memcpy(rec[dy], rec[last], 640); memcpy(have[dy], have[last], 320);
        }
    }
    int c0 = bitmap_col(n);
    // cliff top: from the first pixel that isn't 0 down, that one blended
    for (int x = 0; x < 320; x++) {
        bool found = false;
        for (int y = 0; y < l->top_rows; y++) {
            uint16_t s = bitmap_px(l->top_src + y, c0 + x);
            int dy = base + l->top_dst + y;
            if (!found && !s) continue;
            if (dy < 0 || dy >= 240) { found = true; continue; }
            if (!found) {
                rec[dy][x] = (uint16_t)(((s & 0x7bde) + (rec[dy][x] & 0x7bde)) >> 1);
                found = true;
            } else
                rec[dy][x] = s;
            have[dy][x] = 1;
        }
    }
    for (int y = 0; y < l->main_rows; y++) {
        int dy = base + l->main_dst + y;
        if (dy < 0 || dy >= 240) continue;
        for (int x = 0; x < 320; x++) { rec[dy][x] = bitmap_px(l->main_src + y, c0 + x); have[dy][x] = 1; }
    }
    // haze, added channel by channel up to full
    for (int i = 0; i < NHAZE; i++) {
        int x0 = n->haze[i][0], y0 = n->haze[i][1], w = n->haze[i][2], h = n->haze[i][3];
        if (w <= 0 || w > 640 || h <= 0 || h > 240 || y0 + h <= 0 || x0 >= 320 || x0 + w <= 0 || 239 - h < y0) continue;
        uint32_t img = st.haze[(x0 + (w >> 1)) & 3];
        if (!img) continue;
        int ax = x0 & ~3;                  // the copy shifted by x0 & 3, drawn from there
        for (int y = y0 < 0 ? -y0 : 0; y < h; y++)
            for (int i2 = 0; i2 < w; i2++) {
                int x = ax + i2;
                if (x < 0 || x >= 320) continue;
                uint16_t a = rec[y0 + y][x], b = rd16(img + 8 + (uint32_t)(y * w + i2) * 2);
                uint32_t s = (uint32_t)a + b, c = (a ^ b ^ s) & 0x8420;
                s -= c; c >>= 5;
                rec[y0 + y][x] = (uint16_t)(s | (c * 31 & 0x7fff));
            }
    }
    return true;
}

// ---- the bridge ----

// a sprite's header: anchor, size; rows follow, bottom one first
typedef struct { int ax, ay, w, h; uint32_t rows; } sprite_t;

// a log view, or a post: the sprites' table holds the posts in a second
// table (front ones in a third)
static bool view_sprite(int v, sprite_t *s)
{
    uint32_t a;
    if (v < VIEWS) a = st.sprites + rd32(st.sprites + 8 + 4 * v);
    else {
        a = st.sprites + rd32(st.sprites + 4);
        if (v == POST_FRONT) a += rd32(a + 4);
        a += rd32(a + 8);
    }
    if (a + 8 > RAM2_SIZE) return false;
    s->ax = rd16s(a); s->ay = rd16s(a + 2); s->w = rd16s(a + 4); s->h = rd16s(a + 6);
    s->rows = a + 8;
    return s->w > 0 && s->w <= 512 && s->h > 0 && s->h <= 512;
}

// a log or post on screen: its image, scale (4096 = the sprite's size) and where
// its sprite's anchor goes, in 1/4096 pixels. A mirrored one is drawn
// leftwards from x12.
typedef struct { int view; int sc; int x12, y12; bool mirror; } log_t;

static bool log_at(const note_t *n, int k, log_t *o)
{
    int32_t a = n->logs[k][0], b = n->logs[k][1], c = n->logs[k][2];
    if (!a && !b && !c) return false;
    int s7 = (a >> 16) - 16;
    if (s7 < 0) s7 = 0;
    if (s7 > 287) s7 = 287;
    // 0, 1: front posts; 2, 3: back ones; the odd ones mirrored
    o->view = k < 2 ? POST_FRONT : k < 4 ? POST_BACK : (s7 / 10) ^ 31;
    o->mirror = k < 4 && (k & 1);
    o->sc = c >> 9;
    if (o->sc < 1024 || o->sc > 8191) return false;
    sprite_t s;
    if (!view_sprite(o->view, &s)) return false;
    o->x12 = (a >> 8) * 16 + 2048 + (o->mirror ? s.ax : -s.ax) * o->sc;
    o->y12 = (b >> 8) * 16 + 2048 + s.ay * o->sc;
    return true;
}

// the soft ends of a run: 1/4, 1/2 or 3/4 of the run's colour
static uint16_t edge(int how, uint16_t dst, uint16_t src)
{
    switch (how) {
    case 1: return (uint16_t)(dst - ((dst & 0x739c) >> 2) + ((src & 0x739c) >> 2));
    case 2: return (uint16_t)(((src & 0x7bde) + (dst & 0x7bde)) >> 1);
    case 3: return (uint16_t)(src - ((src & 0x739c) >> 2) + ((dst & 0x739c) >> 2));
    }
    return dst;
}

// A log as the game draws it (not mirrored, scale under 2): rows bottom
// up, each source pixel and row drawn (accumulator >> 12) times.
// Row: length byte, then runs of (edge flags, skip, count, palette offsets).
static void draw_log(const log_t *g, uint16_t rec[240][320], uint8_t have[240][320], uint8_t mark)
{
    sprite_t s;
    if (!view_sprite(g->view, &s)) return;
    int sc = g->sc, x0 = g->x12 >> 12, y = g->y12 >> 12;
    int t2 = (g->y12 & 0xfff) ^ 0xfff, rows = s.h * sc >> 12;
    int src = -1;
    uint32_t next = s.rows, cur = 0;
    for (int k = 0; k <= rows; k++, y--, t2 -= 4096) {
        if (t2 <= 4095)                 // else the same source row again
            do {
                if (++src >= s.h) return;
                cur = next;
                if (cur >= RAM2_SIZE) return;
                next = cur + (ram2[cur] ? ram2[cur] : 1);
                t2 += sc;
            } while (t2 <= 4095);
        if (y < 0 || y >= 240) continue;
        uint32_t p = cur + 1, end = cur + ram2[cur];
        int t0 = g->mirror ? (g->x12 & 0xfff) ^ 0xfff : g->x12 & 0xfff, x = x0, dx = g->mirror ? -1 : 1;
        while (p + 3 <= end && end <= RAM2_SIZE) {
            int fl = (int8_t)ram2[p], skip = ram2[p + 1], cnt = ram2[p + 2];
            p += 3;
            t0 += skip * sc; x += dx * (t0 >> 12); t0 &= 0xfff;
            bool first = true;
            uint16_t last = 0;
            for (int q = 0; q < cnt && p + q < RAM2_SIZE; q++) {
                t0 += sc;
                if (t0 <= 4095) continue;
                uint16_t c = rd16(st.pal + ram2[p + q]);
                if (first) {
                    int e = (fl & 6) >> 1;
                    int xe = x - dx;
                    if (e && xe >= 0 && xe < 320) { rec[y][xe] = edge(e, rec[y][xe], c); have[y][xe] = mark; }
                    first = false;
                }
                for (int i = t0 >> 12; i > 0; i--, x += dx)
                    if (x >= 0 && x < 320) { rec[y][x] = c; have[y][x] = mark; }
                t0 &= 0xfff; last = c;
            }
            p += (uint32_t)cnt;
            int e = (fl >> 2 & 0xc) >> 2;
            if (e && !first && x >= 0 && x < 320) { rec[y][x] = edge(e, rec[y][x], last); have[y][x] = mark; }
        }
    }
}

// the back posts, the logs, then the front posts
static inline int draw_order(int i) { return i < NLOGS - 4 ? i + 2 : i - (NLOGS - 4); }

// Everything the game draws before the fighters. A log with no HD image
// isn't counted as background: the game's pixels show there.
static bool redo_all(const note_t *n, uint16_t rec[240][320], uint8_t have[240][320])
{
    if (!redo_background(n, rec, have)) return false;
    for (int i = 0; i < NLOGS - 2; i++) {
        log_t g;
        int k = draw_order(i);
        if (log_at(n, k, &g)) draw_log(&g, rec, have, st.view[g.view].px != NULL);
    }
    return true;
}

// redo_all for a note, kept: each vblank adds one note, the others were
// redone before
static struct {
    note_t n;
    bool ok;
    unsigned used;
    uint16_t rec[240][320];
    uint8_t have[240][320];
} redone[HIST + 1];
static unsigned redo_clock;

static void redo_forget(void)
{
    memset(redone, 0, sizeof redone);
    redo_clock = 0;
}

static int redo_cached(const note_t *n)
{
    int v = 0;
    redo_clock++;
    for (int i = 0; i < HIST + 1; i++) {
        if (redone[i].used && !memcmp(&redone[i].n, n, sizeof *n)) { redone[i].used = redo_clock; return redone[i].ok ? i : -1; }
        if (redone[i].used < redone[v].used) v = i;
    }
    redone[v].n = *n;
    redone[v].used = redo_clock;
    redone[v].ok = redo_all(n, redone[v].rec, redone[v].have);
    return redone[v].ok ? v : -1;
}

// ---- HD layers ----

static uint32_t rgb(uint16_t p)
{
    uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    return (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
}

// RGBA file as 0xAARRGGBB, NULL if missing or not w x h (0: any)
static uint32_t *load_png_in(const char *dir, const char *name, int *w, int *h)
{
    char path[4400];
    snprintf(path, sizeof path, "%s%s", dir, name);
    int iw, ih, n;
    uint8_t *d = stbi_load(path, &iw, &ih, &n, 4);
    if (!d) return NULL;
    if ((*w && iw != *w) || (*h && ih != *h)) {
        fprintf(stderr, "hd backgrounds: %s is %dx%d, not %dx%d\n", path, iw, ih, *w, *h);
        stbi_image_free(d);
        return NULL;
    }
    uint32_t *p = malloc((size_t)iw * ih * 4);
    if (p)
        for (size_t i = 0; i < (size_t)iw * ih; i++)
            p[i] = (uint32_t)d[i * 4 + 3] << 24 | d[i * 4] << 16 | d[i * 4 + 1] << 8 | d[i * 4 + 2];
    stbi_image_free(d);
    *w = iw; *h = ih;
    return p;
}

static uint32_t *load_png(const char *name, int *w, int *h)
{
    return load_png_in(st.dir, name, w, h);
}

// a game layer scaled up smoothly, for a missing HD one; alpha 0 where 0 if clear0
static uint32_t *upscale(const uint16_t *src, int w, int h, bool clear0, int S)
{
    uint32_t *p = malloc((size_t)w * S * h * S * 4);
    if (!p) return NULL;
    for (int Y = 0; Y < h * S; Y++)
        for (int X = 0; X < w * S; X++) {
            // bilinear between pixel centres
            float fx = (X + 0.5f) / S - 0.5f, fy = (Y + 0.5f) / S - 0.5f;
            int x0 = (int)(fx < 0 ? -1 : fx), y0 = (int)(fy < 0 ? -1 : fy);
            float ax = fx - x0, ay = fy - y0;
            float acc[4] = { 0 };
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int xx = x0 + i, yy = y0 + j;
                    if (xx < 0) xx = 0;
                    if (xx >= w) xx = w - 1;
                    if (yy < 0) yy = 0;
                    if (yy >= h) yy = h - 1;
                    float wt = (i ? ax : 1 - ax) * (j ? ay : 1 - ay);
                    uint16_t v = src[yy * w + xx];
                    uint32_t c = rgb(v);
                    acc[0] += wt * (c >> 16 & 255); acc[1] += wt * (c >> 8 & 255); acc[2] += wt * (c & 255);
                    acc[3] += wt * (clear0 && !v ? 0 : 255);
                }
            uint32_t a = (uint32_t)(acc[3] + 0.5f);
            if (a && a < 255) for (int c = 0; c < 3; c++) acc[c] = acc[c] * 255 / a;   // no dark fringe
            p[(size_t)Y * w * S + X] = a << 24 | (uint32_t)(acc[0] + .5f) << 16 | (uint32_t)(acc[1] + .5f) << 8 | (uint32_t)(acc[2] + .5f);
        }
    return p;
}

static void start_sky_thread(void);

static bool load_layers(void)
{
    if (st.S) return true;
    int w = 0, h = 0;
    uint32_t *cl = load_png("cliff.png", &w, &h);
    if (!cl) { st.broken = true; return false; }
    int S = w / st.bmw;
    if (S < 1 || w != st.bmw * S || h != st.bmh * S) {
        fprintf(stderr, "hd backgrounds: cliff.png is %dx%d, should be %dx%d times a whole number\n", w, h, st.bmw, st.bmh);
        free(cl); st.broken = true; return false;
    }
    st.S = S; st.cliff = cl;
    // haze: phase 0 of the game's, smoothly, if there's no file
    int hw = 0, hh = 0;
    for (int i = 0; i < NHAZE; i++) {
        uint32_t o = game.ly_haze + 56 * i;
        hw = (int32_t)rd32(o + 48); hh = (int32_t)rd32(o + 52);
        if (hw > 0) break;
    }
    if (hw > 0 && hw <= 640 && hh > 0 && hh <= 240 && st.haze[0]) {
        int fw = hw * S, fh = hh * S;
        st.haze_hd = load_png("haze.png", &fw, &fh);
        if (!st.haze_hd) {
            uint16_t *lr = malloc((size_t)hw * hh * 2);
            if (lr) {
                for (int i = 0; i < hw * hh; i++) lr[i] = rd16(st.haze[0] + 8 + (uint32_t)i * 2);
                st.haze_hd = upscale(lr, hw, hh, false, S);
                free(lr);
            }
        }
        st.haze_w = hw * S; st.haze_h = hh * S;
    }
    // the sprite's size times S, or more by the same margin on each side
    // (a picture that reaches past the sprite)
    for (int v = 0; v < IMAGES; v++) {
        char name[32];
        if (v < VIEWS) snprintf(name, sizeof name, "log_%02d.png", v);
        else snprintf(name, sizeof name, "post_%s.png", v == POST_BACK ? "back" : "front");
        sprite_t s;
        int vw = 0, vh = 0;
        if (!view_sprite(v, &s)) continue;
        uint32_t *px = load_png(name, &vw, &vh);
        if (px && (vw < s.w * S || vh < s.h * S || (vw - s.w * S) & 1 || (vh - s.h * S) & 1)) {
            fprintf(stderr, "hd backgrounds: %s is %dx%d, should be %dx%d or more by an even number\n", name, vw, vh, s.w * S, s.h * S);
            free(px); px = NULL;
        }
        st.view[v].px = px;
        st.view[v].w = vw; st.view[v].h = vh;
        st.view[v].mx = (vw - s.w * S) / 2; st.view[v].my = (vh - s.h * S) / 2;
    }
    bool files[SKY_MAX] = { 0 };
    for (int i = 0; i < st.ly.sky_frames; i++) {
        char path[4400];
        snprintf(path, sizeof path, "%ssky_%03d.png", st.dir, i);
        FILE *f = fopen(path, "rb");
        files[i] = f != NULL;
        if (f) fclose(f);
    }
    start_sky_thread();
    if (st.lock) SDL_LockMutex(st.lock);
    memcpy(st.sky_file, files, sizeof files);
    memcpy(st.sky_dir, st.dir, sizeof st.sky_dir);
    st.sky_frames = st.ly.sky_frames; st.sky_w = 320 * S; st.sky_h = st.ly.sky_rows * S;
    if (st.lock) SDL_UnlockMutex(st.lock);
    return true;
}

#define SKY_AHEAD 6              // sky frames decoded in advance

// a slot to load into: not wanted soon, least recently used (under lock)
static int sky_victim(int keep_from)
{
    int v = -1;
    for (int i = 0; i < SKY_CACHE; i++) {
        int n = st.sky_hd[i].n, d = keep_from < 0 || n < 0 ? SKY_MAX : (n - keep_from + st.sky_frames) % st.sky_frames;
        if (st.sky_hd[i].loading || d <= SKY_AHEAD) continue;
        if (v < 0 || st.sky_hd[i].used < st.sky_hd[v].used) v = i;
    }
    return v;
}

static int sky_find(int n)
{
    for (int i = 0; i < SKY_CACHE; i++)
        if (st.sky_hd[i].n == n) return i;
    return -1;
}

static int sky_worker(void *arg)
{
    SDL_LockMutex(st.lock);
    for (;;) {
        int m = -1, v = -1;
        for (int d = 1; d <= SKY_AHEAD && st.sky_want >= 0 && m < 0; d++) {
            int k = (st.sky_want + d) % st.sky_frames;
            if (st.sky_file[k] && sky_find(k) < 0) m = k;
        }
        if (m >= 0) v = sky_victim(st.sky_want);
        if (m < 0 || v < 0) { SDL_CondWait(st.wake, st.lock); continue; }
        free(st.sky_hd[v].px);
        st.sky_hd[v].px = NULL; st.sky_hd[v].n = m; st.sky_hd[v].loading = true;
        unsigned gen = st.sky_gen;
        char dir[sizeof st.sky_dir], name[32];
        memcpy(dir, st.sky_dir, sizeof dir);
        int w = st.sky_w, h = st.sky_h;
        snprintf(name, sizeof name, "sky_%03d.png", m);
        SDL_UnlockMutex(st.lock);
        uint32_t *p = load_png_in(dir, name, &w, &h);
        SDL_LockMutex(st.lock);
        if (gen == st.sky_gen) {
            st.sky_hd[v].px = p; st.sky_hd[v].loading = false;
            if (!p) { st.sky_hd[v].n = -1; st.sky_file[m] = false; }   // shown from the game's then
        } else
            free(p);
        SDL_CondBroadcast(st.done);
    }
    return 0;
}

static void start_sky_thread(void)
{
    if (st.lock) return;
    st.lock = SDL_CreateMutex();
    st.wake = SDL_CreateCond();
    st.done = SDL_CreateCond();
    SDL_Thread *t = st.lock && st.wake && st.done ? SDL_CreateThread(sky_worker, "hd sky", NULL) : NULL;
    if (t) SDL_DetachThread(t);
    else st.lock = NULL;                 // no thread: everything loads when shown
}

static const uint32_t *sky_hd(int n)
{
    int S = st.S;
    if (st.lock) SDL_LockMutex(st.lock);
    st.sky_want = n;
    if (st.lock) SDL_CondSignal(st.wake);
    int i = sky_find(n);
    while (i >= 0 && st.sky_hd[i].loading && st.lock) {   // being loaded: wait for it
        SDL_CondWait(st.done, st.lock);
        i = sky_find(n);
    }
    if (i >= 0 && st.sky_hd[i].px) {
        st.sky_hd[i].used = st.tick;
        if (st.lock) SDL_UnlockMutex(st.lock);
        return st.sky_hd[i].px;
    }
    bool file = st.sky_file[n];
    if (st.lock) SDL_UnlockMutex(st.lock);
    uint32_t *p = NULL;
    if (file) {
        char name[32];
        snprintf(name, sizeof name, "sky_%03d.png", n);
        int w = 320 * S, h = st.ly.sky_rows * S;
        p = load_png(name, &w, &h);
    }
    if (!p) {
        const uint16_t *lr = sky_lr(n);
        if (!lr) return NULL;
        p = upscale(lr, 320, st.ly.sky_rows, false, S);
        if (!p) return NULL;
    }
    if (st.lock) SDL_LockMutex(st.lock);
    int v = sky_victim(n);
    if (v < 0 || sky_find(n) >= 0) {     // no room, or the thread got there first
        if (st.lock) SDL_UnlockMutex(st.lock);
        static uint32_t *spare;
        free(spare);
        return spare = p;
    }
    free(st.sky_hd[v].px);
    st.sky_hd[v].px = p; st.sky_hd[v].n = n; st.sky_hd[v].used = st.tick;
    if (st.lock) SDL_UnlockMutex(st.lock);
    return p;
}

// ---- composing ----

static struct {
    const note_t *n;
    const uint32_t *sky;
    const uint16_t *fb;
    uint8_t bg[240][320], m2[240][320];
    float sh[240][320];             // how much in shadow, smoothed over the background
    uint8_t edge[240][320];         // near a shadow's edge
    uint16_t (*rec)[320];
    uint8_t (*have)[320];
    log_t logs[NLOGS];
    bool has_log[NLOGS];
    uint32_t *out;
    int W, H, S;
    int tint[3];                    // the game's darkening, 5-bit steps off red, green, blue
    uint32_t tint8[3];              // the same in 8-bit steps
} cp;

// the game darkens the whole background at times, a step off each channel
static inline uint16_t tinted(uint16_t p, const int d[3])
{
    int r = (p & 31) - d[0], g = (p >> 5 & 31) - d[1], b = (p >> 10 & 31) - d[2];
    return (uint16_t)((r < 0 ? 0 : r) | (g < 0 ? 0 : g) << 5 | (b < 0 ? 0 : b) << 10);
}

static inline uint32_t darken(uint32_t c)
{
    int r = (int)(c >> 16 & 255) - (int)cp.tint8[0], g = (int)(c >> 8 & 255) - (int)cp.tint8[1], b = (int)(c & 255) - (int)cp.tint8[2];
    return (uint32_t)(r < 0 ? 0 : r) << 16 | (uint32_t)(g < 0 ? 0 : g) << 8 | (uint32_t)(b < 0 ? 0 : b);
}

static inline uint32_t over(uint32_t dst, uint32_t src)
{
    uint32_t a = src >> 24;
    if (a == 255) return src;
    if (!a) return dst;
    uint32_t r = ((src >> 16 & 255) * a + (dst >> 16 & 255) * (255 - a)) / 255;
    uint32_t g = ((src >> 8 & 255) * a + (dst >> 8 & 255) * (255 - a)) / 255;
    uint32_t b = ((src & 255) * a + (dst & 255) * (255 - a)) / 255;
    return r << 16 | g << 8 | b;
}

// channel by channel up to 255, two channels at a time
static inline uint32_t add_sat(uint32_t a, uint32_t b)
{
    uint32_t rb = (a & 0xff00ff) + (b & 0xff00ff), g = (a & 0xff00) + (b & 0xff00);
    uint32_t orb = rb & 0x1000100, og = g & 0x10000;
    return ((rb | (orb - (orb >> 8))) & 0xff00ff) | ((g | (og - (og >> 8))) & 0xff00);
}

// The game shades whole pixels; drawn S times larger that's a staircase. The
// shadow's share around each pixel, from the background pixels only (a
// fighter's tell nothing), then scaled up smoothly and given a sharp but
// smooth edge.
static void shade_rows(int y0, int y1)
{
    static const int k[3] = { 1, 2, 1 };
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 320; x++) {
            int num = 0, den = 0;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int yy = y + j, xx = x + i;
                    if (yy < 0 || yy >= 240 || xx < 0 || xx >= 320 || !cp.bg[yy][xx]) continue;
                    int w = k[i + 1] * k[j + 1];
                    den += 2 * w; num += cp.bg[yy][xx] == 2 ? 2 * w : cp.bg[yy][xx] == 3 ? w : 0;
                }
            cp.sh[y][x] = den ? (float)num / den : 0;
        }
}

static inline float sh_at(int x, int y)
{
    if (x < 0) x = 0;
    if (x > 319) x = 319;
    if (y < 0) y = 0;
    if (y > 239) y = 239;
    return cp.sh[y][x];
}

// near a shadow's edge: not all in or all out around it
static inline bool shadow_edge(int x, int y)
{
    float c = sh_at(x, y);
    if (c != 0.0f && c != 1.0f) return true;
    return sh_at(x - 1, y) != c || sh_at(x + 1, y) != c || sh_at(x, y - 1) != c || sh_at(x, y + 1) != c;
}

static void edge_rows(int y0, int y1)
{
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 320; x++) cp.edge[y][x] = cp.bg[y][x] && shadow_edge(x, y);
}

static void soft_shadow(uint32_t *o, const uint32_t *bgrow, int x, int Y)
{
    int S = cp.S;
    float fy = (Y + 0.5f) / S - 0.5f;
    int y0 = (int)floorf(fy);
    float ay = fy - y0;
    for (int i = 0; i < S; i++) {
        int X = x * S + i;
        float fx = (X + 0.5f) / S - 0.5f;
        int x0 = (int)floorf(fx);
        float ax = fx - x0;
        float v = (sh_at(x0, y0) * (1 - ax) + sh_at(x0 + 1, y0) * ax) * (1 - ay)
                + (sh_at(x0, y0 + 1) * (1 - ax) + sh_at(x0 + 1, y0 + 1) * ax) * ay;
        float t = (v - 0.3f) / 0.4f;
        t = t < 0 ? 0 : t > 1 ? 1 : t * t * (3 - 2 * t);
        uint32_t c = bgrow[X], m = (uint32_t)(256 - 128 * t);
        o[X] = ((c >> 16 & 255) * m >> 8) << 16 | ((c >> 8 & 255) * m >> 8) << 8 | ((c & 255) * m >> 8);
    }
}

static inline long floordiv(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// Only the columns where the background shows are drawn, and the sky only
// where the cliff doesn't cover it; the pictures are stepped through in
// 1/65536 pixels rather than divided for each pixel.
static void compose_rows(int y0, int y1)
{
    const note_t *n = cp.n;
    const layout_t *l = &st.ly;
    int S = cp.S, W = cp.W;
    int base = shake_rows(n), t7 = base + l->sky_dst;
    int skyh = l->sky_rows * S;
    int shift = l->sky_step ? 2 * n->step * S : 0;
    int cx0 = bitmap_col(n) * S, cy0 = (base + l->top_dst - l->top_src) * S;
    int cw = st.bmw * S;
    bool tint = cp.tint8[0] | cp.tint8[1] | cp.tint8[2];
    uint32_t row[320 * 16], fgrow[320 * 16];
    for (int sy = y0; sy < y1; sy++) {
        // the game's own pixels, S times over
        for (int x = 0; x < 320; x++) { uint32_t c = rgb(cp.fb[sy * 320 + x]); for (int i = 0; i < S; i++) fgrow[x * S + i] = c; }
        int first = 320, last = -1;
        for (int x = 0; x < 320; x++)
            if (cp.bg[sy][x]) { if (first > x) first = x; last = x; }
        for (int j = 0; j < S; j++) {
            int Y = sy * S + j;
            uint32_t *o = &cp.out[(size_t)Y * W];
            if (last < 0) { memcpy(o, fgrow, (size_t)W * 4); continue; }
            uint32_t *bgrow = W <= 320 * 16 ? row : o;
            int lo = first * S, hi = (last + 1) * S;          // the HD columns needed
            // cliff first: where it's opaque the sky isn't needed
            int cr = Y - cy0, clo = lo, chi = lo;
            bool in_cliff = cr >= 0 && cr < st.bmh * S, opaque = in_cliff && cr >= l->main_src * S;
            if (in_cliff) {
                clo = -cx0 > lo ? -cx0 : lo; chi = cw - cx0 < hi ? cw - cx0 : hi;
                if (chi < clo) chi = clo;
            }
            // sky: the top rows stretched as the game does, the last repeated
            if (!opaque || clo > lo || chi < hi) {
                int hr;
                if (l->sky_extend && Y < (t7 + 4) * S) hr = (Y - (t7 - 8) * S) / 3;
                else hr = Y - t7 * S;
                if (hr < 0) hr = 0;
                if (hr >= skyh) hr = skyh - 1;
                const uint32_t *sk = &cp.sky[(size_t)hr * W];
                // all of [lo, hi), or the ends the opaque cliff leaves
                for (int part = 0; part < 2; part++) {
                    int a0 = part ? (opaque ? chi : hi) : lo, a1 = part ? hi : (opaque ? clo : hi);
                    for (int X = a0; X < a1; X++) {
                        int sx = X + shift;
                        bgrow[X] = sk[sx < W ? sx : W - 1] & 0xffffff;
                    }
                }
            }
            if (in_cliff) {
                const uint32_t *c = &st.cliff[(size_t)cr * cw];
                if (opaque) for (int X = clo; X < chi; X++) bgrow[X] = c[X + cx0] & 0xffffff;
                else for (int X = clo; X < chi; X++) bgrow[X] = over(bgrow[X], c[X + cx0]);
            }
            // haze
            if (st.haze_hd)
                for (int i = 0; i < NHAZE; i++) {
                    int hx = n->haze[i][0] * S, hy = n->haze[i][1] * S;
                    int r = Y - hy;
                    if (n->haze[i][2] * S != st.haze_w || r < 0 || r >= st.haze_h) continue;
                    const uint32_t *hz = &st.haze_hd[(size_t)r * st.haze_w];
                    int a0 = hx > lo ? hx : lo, a1 = hx + st.haze_w < hi ? hx + st.haze_w : hi;
                    for (int X = a0; X < a1; X++) if (hz[X - hx] & 0xffffff) bgrow[X] = add_sat(bgrow[X], hz[X - hx]);
                }
            // logs, upright images whose bottom row is the sprite's row 0
            for (int i = 0; i < NLOGS - 2; i++) {
                int k = draw_order(i);
                if (!cp.has_log[k]) continue;
                const log_t *g = &cp.logs[k];
                const uint32_t *v = st.view[g->view].px;
                int vw = st.view[g->view].w, vh = st.view[g->view].h, mx = st.view[g->view].mx, my = st.view[g->view].my;
                // HD row below the sprite's origin row, in sprite pixels * S, from the picture's bottom
                long jj = floordiv(((long)(g->y12 >> 12) * S + S - 1 - Y) * 4096, g->sc) + my;
                if (jj < 0 || jj >= vh) continue;
                const uint32_t *vr = &v[(size_t)(vh - 1 - jj) * vw];
                // the column of the sprite's first (last, mirrored) pixel, and the picture's span
                long xs = (long)(g->x12 >> 12) * S + (g->mirror ? S - 1 : 0);
                long span = (long)vw * g->sc / 4096 + 2, reach = (long)mx * g->sc / 4096 + 1;
                long x0 = g->mirror ? xs - span + reach : xs - reach, x1 = x0 + span + 1;
                if (x0 < lo) x0 = lo;
                if (x1 > hi) x1 = hi;
                if (x0 >= x1) continue;
                // u = (X - xs) * 4096 / sc (mirrored: xs - X), in 1/65536
                int64_t step = ((int64_t)4096 << 16) / g->sc, du = g->mirror ? -step : step;
                int64_t u16 = (g->mirror ? xs - x0 : x0 - xs) * step + ((int64_t)mx << 16);
                for (long X = x0; X < x1; X++, u16 += du) {
                    int64_t u = u16 >> 16;
                    if (u >= 0 && u < vw) bgrow[X] = over(bgrow[X], vr[u]);
                }
            }
            if (tint)
                for (int X = lo; X < hi; X++) bgrow[X] = darken(bgrow[X]);
            // runs of the game's pixels or plain background are copied whole
            for (int x = 0; x < 320;) {
                uint8_t c0 = cp.bg[sy][x];
                if (cp.edge[sy][x]) { soft_shadow(o, bgrow, x, Y); x++; continue; }
                if (c0 == 2) { for (int i = 0; i < S; i++) o[x * S + i] = bgrow[x * S + i] >> 1 & 0x7f7f7f; x++; continue; }
                if (c0 == 3) { for (int i = 0; i < S; i++) { uint32_t c = bgrow[x * S + i]; o[x * S + i] = c - (c >> 2 & 0x3f3f3f); } x++; continue; }
                int e = x + 1;
                while (e < 320 && cp.bg[sy][e] == c0 && !cp.edge[sy][e]) e++;
                if (c0) { if (bgrow != o) memcpy(&o[x * S], &bgrow[x * S], (size_t)(e - x) * S * 4); }
                else memcpy(&o[x * S], &fgrow[x * S], (size_t)(e - x) * S * 4);
                x = e;
            }
        }
    }
}

// 1: background; 2: in a fighter's shadow, the background at half; 3: at
// the shadow's soft edge, at 3/4; 0: not
static void classify_rows(int y0, int y1)
{
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 320; x++) {
            uint16_t p = cp.fb[y * 320 + x] & 0x7fff, r = tinted(cp.rec[y][x] & 0x7fff, cp.tint);
            cp.bg[y][x] = !cp.have[y][x] ? 0 : p == r ? 1 : !r ? 0 : p == (r & 0x7bde) >> 1 ? 2
                        : p == r - ((r & 0x739c) >> 2) ? 3 : 0;
        }
}

// a lone miss inside the background is the background's, a lone hit
// inside a fighter isn't
static void tidy_rows(int y0, int y1)
{
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 320; x++) {
            int c = 0, t = 0;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int yy = y + j, xx = x + i;
                    if ((i || j) && yy >= 0 && yy < 240 && xx >= 0 && xx < 320) { t++; c += cp.bg[yy][xx] != 0; }
                }
            cp.m2[y][x] = cp.bg[y][x] ? (c > 0 ? cp.bg[y][x] : 0) : c == t;
        }
}

const uint32_t *hdlayer_render(int *out_w, int *out_h)
{
    if (!cfg.hd_backgrounds || !game.ly_layout || st.broken || !st.ready || !st.have_dir) return NULL;
    if (ram2[game.bg_stage] != game.ly_stage) return NULL;
    if (!load_layers()) return NULL;
    st.tick++;
    uint64_t t_start = SDL_GetPerformanceCounter();
    const uint16_t *fb = video_base();
    // the note the picture was drawn with: most pixels agree
    int best = -1, best_hits = -1, best_slot = -1;
    for (int i = 0; i < HIST; i++) {
        const note_t *n = &st.hist[i];
        if (!n->valid) continue;
        int k = redo_cached(n);
        if (k < 0) continue;
        int hits = 0;
        for (int y = 12; y < 240; y += 2)
            for (int x = 0; x < 320; x += 2)
                hits += redone[k].have[y][x] && (fb[y * 320 + x] & 0x7fff) == (redone[k].rec[y][x] & 0x7fff);
        if (hits > best_hits) { best_hits = hits; best = i; best_slot = k; }
    }
    int tint[3] = { 0, 0, 0 };
    if (best_hits < 114 * 160 / 8)        // darkened? then by how much, the commonest step
        for (int i = 0; i < HIST; i++) {
            const note_t *n = &st.hist[i];
            if (!n->valid) continue;
            int k = redo_cached(n);
            if (k < 0) continue;
            int hist[3][32] = { { 0 } }, d[3];
            for (int y = 12; y < 240; y += 2)
                for (int x = 0; x < 320; x += 2) {
                    if (!redone[k].have[y][x]) continue;
                    uint16_t p = fb[y * 320 + x], r = redone[k].rec[y][x];
                    int dr = (r & 31) - (p & 31), dg = (r >> 5 & 31) - (p >> 5 & 31), db = (r >> 10 & 31) - (p >> 10 & 31);
                    if (dr < 0 || dg < 0 || db < 0) continue;
                    hist[0][dr]++; hist[1][dg]++; hist[2][db]++;
                }
            for (int c = 0; c < 3; c++) {
                d[c] = 0;
                for (int v = 1; v < 32; v++) if (hist[c][v] > hist[c][d[c]]) d[c] = v;
            }
            if (!(d[0] | d[1] | d[2])) continue;
            int hits = 0;
            for (int y = 12; y < 240; y += 2)
                for (int x = 0; x < 320; x += 2)
                    hits += redone[k].have[y][x] && (fb[y * 320 + x] & 0x7fff) == tinted(redone[k].rec[y][x] & 0x7fff, d);
            if (hits > best_hits) { best_hits = hits; best = i; best_slot = k; memcpy(tint, d, sizeof tint); }
        }
    if (best < 0 || best_hits < 114 * 160 / 8) return NULL;   // hardly any background showing
    for (int c = 0; c < 3; c++) { cp.tint[c] = tint[c]; cp.tint8[c] = (uint32_t)(tint[c] * 255 + 15) / 31; }
    const note_t *n = &st.hist[best];
    uint16_t (*rec)[320] = redone[best_slot].rec;
    uint8_t (*have)[320] = redone[best_slot].have;
    uint64_t t_sel = SDL_GetPerformanceCounter();
    cp.fb = fb; cp.rec = rec; cp.have = have;
    hd_par_rows(classify_rows, 240);
    hd_par_rows(tidy_rows, 240);
    memcpy(cp.bg, cp.m2, sizeof cp.m2);
    hd_par_rows(shade_rows, 240);
    hd_par_rows(edge_rows, 240);

    int S = st.S, W = 320 * S, H = 240 * S;
    static uint32_t *out;
    static size_t out_size;
    if (out_size < (size_t)W * H) {
        free(out);
        out = malloc((size_t)W * H * 4);
        out_size = out ? (size_t)W * H : 0;
        if (!out) return NULL;
    }
    uint64_t t_mask = SDL_GetPerformanceCounter();
    cp.sky = sky_hd(n->sky);
    uint64_t t_sky = SDL_GetPerformanceCounter();
    if (!cp.sky) return NULL;
    for (int k = 0; k < NLOGS; k++)
        cp.has_log[k] = k < NLOGS - 2 && log_at(n, k, &cp.logs[k]) && st.view[cp.logs[k].view].px;
    cp.n = n; cp.fb = fb; cp.out = out; cp.W = W; cp.H = H; cp.S = S;
    hd_par_rows(compose_rows, 240);
    if (getenv("KI2_LOG_HD")) {         // what was matched, and the time taken
        double f = 1000.0 / SDL_GetPerformanceFrequency();
        int nb = 0;
        for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) nb += cp.bg[y][x] != 0;
        fprintf(stderr, "hdlayer: note %d (camera %d, sky %d), %d background pixels; %.2f ms (match %.2f, mask %.2f, sky %.2f)\n",
                best, n->cam, n->sky, nb, (double)(SDL_GetPerformanceCounter() - t_start) * f,
                (double)(t_sel - t_start) * f, (double)(t_mask - t_sel) * f, (double)(t_sky - t_mask) * f);
    }
    *out_w = W; *out_h = H;
    return out;
}
