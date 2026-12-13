// HD backgrounds (see hdbg.h).
//
// How the game draws a stage (KI1): the stage file holds a few whole 320x240
// key frames and, for every camera position, a frame built from 4x4 blocks
// copied from anywhere in the key frames (an 18-bit pixel offset each,
// packed most significant bit first in 32-bit words). The camera moves in
// eighths of a frame: between two frames the game shifts each 8x8 tile
// sideways by a per-tile amount from the scroll table, times the eighth, in
// half pixels (a half pixel is the average of two). The fighters are drawn
// over it.
//
// We redo that drawing from the game's RAM and compare it with the shown
// picture: where they agree, the pixel is background, and the HD image of
// the same camera position is shown there. The camera variable doesn't
// always say which position a row was drawn at (the game draws over more
// than one frame), so each row of tiles is matched against the positions
// around it.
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

#define FRAME_PX (320 * 240)
#define MAX_FRAMES 256
#define HD_CACHE 12            // decoded HD images kept (a 2880x2160 one is 25 MB)
#define WINDOW 10              // positions loaded in advance around the camera
#define WORKERS 3              // threads decoding them, at most
#define SEARCH 24              // eighths of a frame either side of the camera

static uint32_t rd32(uint32_t off)
{
    uint32_t v = 0;
    if (off <= RAM2_SIZE - 4) memcpy(&v, &ram2[off], 4);
    return v;
}

static uint32_t rd32be(uint32_t off)
{
    if (off > RAM2_SIZE - 4) return 0;
    const uint8_t *p = &ram2[off];
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

// a pointer into ram2 (cached kseg0) as an offset, 0 if it isn't one
static uint32_t ram2_off(uint32_t va)
{
    return va - 0x88000000u < RAM2_SIZE ? va - 0x88000000u : 0;
}

static struct {
    uint32_t sample;            // quick hash of what is loaded
    int stable;                 // frames it has stayed the same
    uint32_t key;               // hash of the first key frame: names the folder
    bool ready, have_dir;
    bool broken;                // no lock for the loading threads: HD off
    char dir[4200];
    uint32_t keys, scroll;      // ram2 offsets
    int frames;
    uint16_t *dec[MAX_FRAMES];  // camera positions as the game builds them, decoded on use
    int hd_w, hd_h;
    uint8_t missing[MAX_FRAMES];
    // Decoded HD images. A PNG takes long to decode (~25 ms at 1280x960,
    // ~100 ms at 2880x2160, longer than a frame), so a thread decodes the
    // positions around the camera before they are shown. Slots, missing[],
    // hd_w/hd_h, want and gen are shared with it, under lock.
    struct { int n; uint32_t *px; unsigned used; bool loading; } hd[HD_CACHE];
    unsigned tick;              // hdbg_render calls; a slot used in this one is never freed
    SDL_mutex *lock;
    SDL_cond *wake, *done;
    int want, move;             // camera position (frame) to load around (-1: none), and which way it last moved
    unsigned gen;               // changes with the stage: a load from before is thrown away
} st;

static void stage_reset(void)
{
    for (int i = 0; i < MAX_FRAMES; i++) { free(st.dec[i]); st.dec[i] = NULL; }
    if (st.lock) SDL_LockMutex(st.lock);
    for (int i = 0; i < HD_CACHE; i++) {
        free(st.hd[i].px);
        st.hd[i].px = NULL; st.hd[i].n = -1; st.hd[i].loading = false;
    }
    memset(st.missing, 0, sizeof st.missing);
    st.hd_w = st.hd_h = 0;
    st.want = -1; st.move = 0;
    st.gen++;
    st.ready = st.have_dir = false;
    if (st.lock) { SDL_CondBroadcast(st.done); SDL_UnlockMutex(st.lock); }
}

static uint32_t fnv(uint32_t h, const uint8_t *p, size_t n)
{
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

// Is a stage loaded, and which? False while there is none or it is still loading.
static bool stage_check(void)
{
    uint32_t t = game.bg_table;
    uint32_t keys = ram2_off(rd32(t)), scroll = ram2_off(rd32(t + 4));
    if (!keys || !scroll || keys > RAM2_SIZE - FRAME_PX * 2) { st.sample = 0; stage_reset(); return false; }
    uint32_t h = fnv(2166136261u, (const uint8_t *)&keys, 4);
    for (int i = 0; i < 64; i++) h = fnv(h, &ram2[keys + i * 2399 * 2], 2);
    if (h != st.sample) { st.sample = h; st.stable = 0; stage_reset(); return false; }
    if (st.ready) return true;
    if (++st.stable < 10) return false;          // still loading

    int frames = (int)rd32be(scroll + 8) + 1;
    if (frames < 1 || frames > MAX_FRAMES) return false;
    uint32_t key = fnv(2166136261u, &ram2[keys], FRAME_PX * 2);
    char dir[sizeof st.dir], path[4300];
    snprintf(dir, sizeof dir, "%shd-backgrounds/%08x/", data_dir(), key);
    snprintf(path, sizeof path, "%sf000.png", dir);
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    // the loading threads read frames, dir and have_dir: change them under lock
    if (st.lock) SDL_LockMutex(st.lock);
    st.keys = keys; st.scroll = scroll; st.frames = frames; st.key = key;
    memcpy(st.dir, dir, sizeof st.dir);
    st.have_dir = f != NULL;
    if (st.lock) SDL_UnlockMutex(st.lock);
    st.ready = true;
    fprintf(stderr, "hd backgrounds: stage %08x, %d camera positions, %s\n", st.key, frames,
            st.have_dir ? "images found" : "no images (folder hd-backgrounds/<stage>/)");
    return true;
}

// Camera position n as decoded so far (never decodes: safe on the helper threads).
static const uint16_t *frame_ready(int n)
{
    return n >= 0 && n < st.frames ? st.dec[n] : NULL;
}

// Camera position n as the game builds it.
static const uint16_t *frame(int n)
{
    if (n < 0 || n >= st.frames) return NULL;
    if (st.dec[n]) return st.dec[n];
    uint32_t e = ram2_off(rd32(game.bg_table + 8 + 4 * n));
    if (!e || e > RAM2_SIZE - 4 - 10800) return NULL;
    int16_t flag, key;
    memcpy(&flag, &ram2[e], 2);
    memcpy(&key, &ram2[e + 2], 2);
    uint32_t base = st.keys + (uint32_t)key * FRAME_PX * 2;
    uint32_t limit = base + ((1u << 18) + 3 * 320 + 4) * 2;
    if (key < 0 || limit > RAM2_SIZE) return NULL;
    uint16_t *d = malloc(FRAME_PX * 2);
    if (!d) return NULL;
    const uint16_t *k = (const uint16_t *)&ram2[base];
    if (flag < 0) memcpy(d, k, FRAME_PX * 2);
    else {
        uint32_t w1 = rd32(e + 4), pos = e + 8;
        int bits = 0;                            // bits used of w1
        for (int b = 0; b < 80 * 60; b++) {
            uint32_t v = 0;
            for (int i = 0; i < 18; i++) {      // 18 bits, most significant first
                if (bits == 32) { w1 = rd32(pos); pos += 4; bits = 0; }
                v = v << 1 | ((w1 >> (31 - bits)) & 1);
                bits++;
            }
            int by = b / 80, bx = b % 80;
            for (int r = 0; r < 4; r++)
                memcpy(&d[(by * 4 + r) * 320 + bx * 4], &k[v + r * 320], 8);
        }
    }
    return st.dec[n] = d;
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// The scroll table of camera position n (40x30 tiles, per eighth of a
// position, in half pixels); NULL if it isn't one. Looked up once a render.
static const int8_t *shift_tab(int n)
{
    static const int8_t *tab[MAX_FRAMES];
    static unsigned when[MAX_FRAMES];
    if (n < 0 || n >= MAX_FRAMES) return NULL;
    if (when[n] != st.tick + 1) {
        uint32_t t = st.scroll + rd32be(st.scroll + 12 + 4 * n);
        tab[n] = t > RAM2_SIZE - 1200 ? NULL : (const int8_t *)&ram2[t];
        when[n] = st.tick + 1;
    }
    return tab[n];
}

// Shift of tile (tx, ty) at camera position k, in half pixels.
static int tile_shift(int k, int tx, int ty)
{
    int sub = k & 7;
    if (!sub) return 0;
    const int8_t *t = shift_tab(k >> 3);
    return t ? (t[ty * 40 + tx] * sub) >> 3 : 0;     // floor of /8
}

// The background pixel the game draws at (x, y) for frame f shifted by s half pixels.
static uint16_t bg_pixel(const uint16_t *f, int x, int y, int s)
{
    int i = y * 320 + x + floor_div(s, 2);
    if (i < 0) i = 0;
    if (i > FRAME_PX - 2) i = FRAME_PX - 2;
    uint32_t a = f[i];
    if (s & 1) a = (((a + 0x421) & 0x7bde) + (f[i + 1] & 0x7bde)) >> 1;
    return (uint16_t)a;
}

// Whether shown pixel p is background pixel b (through the colour table when
// there is one: each channel within one step of it).
static bool matches(uint16_t p, uint16_t b, uint8_t lut[3][32])
{
    if (!lut) return p == b;
    for (int c = 0; c < 3; c++) {
        int d = (p >> (5 * c) & 31) - lut[c][b >> (5 * c) & 31];
        if (d < -1 || d > 1) return false;
    }
    return true;
}

// For matching through a colour table four pixels' worth at a time: a
// 15-bit colour as one byte per channel, and the background colour through
// the table the same way (lut_prepare: once per table).
static uint32_t spread[32768], through[32768];

static void lut_prepare(uint8_t lut[3][32])
{
    if (!spread[0x7fff])
        for (int v = 0; v < 32768; v++) spread[v] = (uint32_t)(v & 31) | (uint32_t)(v >> 5 & 31) << 8 | (uint32_t)(v >> 10 & 31) << 16;
    for (int v = 0; v < 32768; v++)
        through[v] = lut[0][v & 31] | (uint32_t)lut[1][v >> 5 & 31] << 8 | (uint32_t)lut[2][v >> 10 & 31] << 16;
}

// matches() through the table lut_prepare was given. Per byte x = 64 + p - t
// is 33..95 (no borrow); p is within one step of t when x is 63..65:
// x + 1 >= 64 (bit 6 set) and x + 62 <= 127 (bit 7 clear).
static inline int match_through(uint16_t p, uint16_t b)
{
    uint32_t x = (spread[p & 0x7fff] | 0x404040) - through[b];
    return ((x + 0x010101) & 0x404040) == 0x404040 && !((x + 0x3e3e3e) & 0x808080);
}

// How many of the 8 shown pixels p[] are background pixels x0.. of row y of
// frame f shifted by s half pixels (through the colour table when there is one).
// The table, if any, must have been given to lut_prepare.
static int tile_row_hits(const uint16_t *p, const uint16_t *f, int x0, int y, int s, uint8_t lut[3][32])
{
    int i0 = y * 320 + x0 + floor_div(s, 2), hits = 0;
    if (i0 < 0 || i0 + 8 > FRAME_PX - 1) {
        for (int x = 0; x < 8; x++) hits += matches(p[x] & 0x7fff, bg_pixel(f, x0 + x, y, s), lut);
        return hits;
    }
    const uint16_t *b = f + i0;
    if (lut) {
        if (s & 1)
            for (int x = 0; x < 8; x++)
                hits += match_through(p[x], (uint16_t)((((b[x] + 0x421) & 0x7bde) + (b[x + 1] & 0x7bde)) >> 1));
        else
            for (int x = 0; x < 8; x++) hits += match_through(p[x], b[x]);
        return hits;
    }
    if (s & 1)
        for (int x = 0; x < 8; x++)
            hits += (p[x] & 0x7fff) == (uint16_t)((((b[x] + 0x421) & 0x7bde) + (b[x + 1] & 0x7bde)) >> 1);
    else
        for (int x = 0; x < 8; x++) hits += (p[x] & 0x7fff) == b[x];
    return hits;
}

// Decode f<n>.png of dir; NULL if it is missing or its size doesn't fit
// (*w, *h: its size, 0 when missing).
static uint32_t *hd_decode(const char *dir, int n, int *w, int *h)
{
    char path[4300];
    snprintf(path, sizeof path, "%sf%03d.png", dir, n);
    int c;
    *w = *h = 0;
    uint8_t *img = stbi_load(path, w, h, &c, 3);
    if (!img) { *w = *h = 0; return NULL; }
    uint32_t *px = NULL;
    if (*w % 320 == 0 && *w * 3 == *h * 4 && (px = malloc((size_t)*w * *h * 4)))
        for (size_t i = 0; i < (size_t)*w * *h; i++)
            px[i] = (uint32_t)img[i * 3] << 16 | img[i * 3 + 1] << 8 | img[i * 3 + 2];
    stbi_image_free(img);
    return px;
}

// The positions to have ready, most urgent first: the camera's, then
// mostly those it is moving towards.
static int hd_window(int k[WINDOW])
{
    // matching looks up to 4 either side (cam +-SEARCH eighths, from the
    // rounded position); one more ahead in the direction of travel
    static const int ahead[WINDOW] = { 0, 1, -1, 2, -2, 3, -3, 4, -4, 5 };
    int d = st.move ? st.move : 1, m = 0;
    for (int i = 0; i < WINDOW && st.want >= 0; i++) {
        int n = st.want + ahead[i] * d;
        if (!st.move && i) n = st.want + (i & 1 ? (i + 1) / 2 : -i / 2);   // not moving: both sides alike
        if (n >= 0 && n < st.frames) k[m++] = n;
    }
    return m;
}

static bool hd_in_window(int n)
{
    int k[WINDOW], m = hd_window(k);
    for (int i = 0; i < m; i++)
        if (k[i] == n) return true;
    return false;
}

static int hd_find(int n)
{
    for (int i = 0; i < HD_CACHE; i++)
        if (st.hd[i].n == n && (st.hd[i].px || st.hd[i].loading)) return i;
    return -1;
}

// A slot to put a new image in: an empty one, else the least recently used
// one, preferring those outside the camera's window. Never one being loaded
// or used in this render. -1 if none can go. Under lock.
static int hd_victim(void)
{
    int best = -1;
    for (int i = 0; i < HD_CACHE; i++) {
        if (st.hd[i].loading) continue;
        if (!st.hd[i].px) return i;
        if (st.hd[i].used == st.tick) continue;
        bool near = hd_in_window(st.hd[i].n);
        bool bnear = best >= 0 && hd_in_window(st.hd[best].n);
        if (best < 0 || (bnear && !near) || (near == bnear && st.hd[i].used < st.hd[best].used)) best = i;
    }
    return best;
}

// Put a decoded image in slot i (marked loading for n), or record that n is
// missing. Under lock. Frees what doesn't fit.
static void hd_store(int i, int n, uint32_t *px, int w, int h)
{
    st.hd[i].loading = false;
    if (px && st.hd_w && (w != st.hd_w || h != st.hd_h)) { free(px); px = NULL; }
    if (!px) {
        if (w) fprintf(stderr, "hd backgrounds: f%03d.png: %dx%d, need a multiple of 320x240 like the others\n", n, w, h);
        st.missing[n] = 1;
        st.hd[i].n = -1;
        return;
    }
    st.hd_w = w; st.hd_h = h;
    st.hd[i].px = px; st.hd[i].n = n; st.hd[i].used = 0;
}

static int hd_worker(void *arg)
{
    (void)arg;
    SDL_LockMutex(st.lock);
    for (;;) {
        int n = -1, k[WINDOW], m = st.have_dir ? hd_window(k) : 0;
        for (int j = 0; j < m && n < 0; j++)
            if (!st.missing[k[j]] && hd_find(k[j]) < 0) n = k[j];
        int i = n >= 0 ? hd_victim() : -1;
        // a slot outside the window can go; one in it only for a more urgent position
        if (i >= 0 && st.hd[i].px && hd_in_window(st.hd[i].n)) {
            int pi = -1, pn = -1;
            for (int j = 0; j < m; j++) { if (k[j] == st.hd[i].n) pi = j; if (k[j] == n) pn = j; }
            if (pn > pi) i = -1;
        }
        if (i < 0) { SDL_CondWait(st.wake, st.lock); continue; }
        uint32_t *old = st.hd[i].px;
        st.hd[i].px = NULL; st.hd[i].n = n; st.hd[i].loading = true;
        unsigned gen = st.gen;
        char dir[sizeof st.dir];
        memcpy(dir, st.dir, sizeof dir);
        SDL_UnlockMutex(st.lock);
        free(old);
        int w, h;
        uint32_t *px = hd_decode(dir, n, &w, &h);
        SDL_LockMutex(st.lock);
        if (gen != st.gen) free(px);                 // the stage changed meanwhile
        else hd_store(i, n, px, w, h);
        SDL_CondBroadcast(st.done);
        SDL_CondBroadcast(st.wake);          // a slot may have freed up for another thread
    }
    return 0;
}

// The HD image of camera position n, decoding it now if the thread hasn't.
static const uint32_t *hd_frame_load(int n);

// hd_frame, asked once a render per position (the image stays while it is in use)
static const uint32_t *hd_got[MAX_FRAMES];
static unsigned hd_when[MAX_FRAMES];

static const uint32_t *hd_frame(int n)
{
    if (n < 0 || n >= st.frames) return NULL;
    if (hd_when[n] != st.tick + 1) { hd_got[n] = hd_frame_load(n); hd_when[n] = st.tick + 1; }
    return hd_got[n];
}

// hd_frame if already asked in this render, else NULL (safe on the helper threads).
static const uint32_t *hd_frame_ready(int n)
{
    return n >= 0 && n < st.frames && hd_when[n] == st.tick + 1 ? hd_got[n] : NULL;
}

static const uint32_t *hd_frame_load(int n)
{
    SDL_LockMutex(st.lock);
    const uint32_t *r = NULL;
    for (;;) {
        if (st.missing[n]) break;
        int i = hd_find(n);
        if (i >= 0 && st.hd[i].loading) { SDL_CondWait(st.done, st.lock); continue; }   // nearly ready
        if (i >= 0) { st.hd[i].used = st.tick; r = st.hd[i].px; break; }
        i = hd_victim();
        if (i < 0) break;
        uint32_t *old = st.hd[i].px;
        st.hd[i].px = NULL; st.hd[i].n = n; st.hd[i].loading = true;
        SDL_UnlockMutex(st.lock);
        free(old);
        int w, h;
        uint32_t *px = hd_decode(st.dir, n, &w, &h);
        SDL_LockMutex(st.lock);
        hd_store(i, n, px, w, h);
        SDL_CondBroadcast(st.done);
    }
    SDL_UnlockMutex(st.lock);
    return r;
}

// Start the loading threads once, and tell them where the camera is.
// False if they can't be (HD backgrounds stay off).
static bool hd_prefetch(int n)
{
    if (st.broken) return false;
    if (!st.lock) {
        st.lock = SDL_CreateMutex();
        st.wake = SDL_CreateCond();
        st.done = SDL_CreateCond();
        for (int i = 0; i < HD_CACHE; i++) st.hd[i].n = -1;
        st.want = -1;
        if (!st.lock || !st.wake || !st.done) {
            fprintf(stderr, "hd backgrounds: off (%s)\n", SDL_GetError());
            if (st.lock) SDL_DestroyMutex(st.lock);
            if (st.wake) SDL_DestroyCond(st.wake);
            if (st.done) SDL_DestroyCond(st.done);
            st.lock = NULL; st.wake = st.done = NULL;
            st.broken = true;
            return false;
        }
        int n = SDL_GetCPUCount() - 1;
        if (n > WORKERS) n = WORKERS;
        if (n < 1) n = 1;
        for (int i = 0; i < n; i++) {
            SDL_Thread *t = SDL_CreateThread(hd_worker, "hd backgrounds", NULL);
            if (t) SDL_DetachThread(t);
            else if (!i) fprintf(stderr, "hd backgrounds: no loading thread (%s), loading as shown\n", SDL_GetError());
        }
    }
    SDL_LockMutex(st.lock);
    st.tick++;
    if (st.want != n) {
        if (st.want >= 0) st.move = n > st.want ? 1 : -1;
        st.want = n;
        SDL_CondBroadcast(st.wake);
    }
    SDL_UnlockMutex(st.lock);
    return true;
}

static uint32_t rgb(uint16_t p)
{
    uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    return (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
}

// What the matching passes split between threads work from (set by
// hdbg_render). Everything they look up (frames, HD images, scroll tables)
// is looked up beforehand in search_rows, so the threads only read
// (frame_ready, hd_frame_ready).
static struct {
    const uint16_t *fb;
    int cam, last, vy;
    uint8_t (*lut)[32];         // colour table (lut_prepare'd), or NULL
    bool tinted;
    int *row_k;
    int row_h[30];              // pixels matched at row_k
    int tile_k[30][40], tile_k2[30][40];
    uint8_t near[240][320];
} wk;

static void search_part(int ty0, int ty1)
{
    for (int ty = ty0; ty < ty1; ty++) {
        int best = -1, best_hits = 320 * 8 / 4;  // a quarter at least: fighters cover the rest
        for (int d = 0; d <= 2 * SEARCH; d++) {
            int k = wk.cam + (d & 1 ? (d + 1) / 2 : -d / 2);
            const uint16_t *f = k >= 0 && k <= wk.last ? frame_ready(k >> 3) : NULL;
            if (!f) continue;
            int hits = 0;
            for (int tx = 0; tx < 40; tx++) {
                int s = tile_shift(k, tx, ty);
                for (int y = ty * 8; y < ty * 8 + 8; y++) {
                    int sy = y + wk.vy;
                    if (sy < 0 || sy >= 240) continue;
                    hits += tile_row_hits(&wk.fb[sy * 320 + tx * 8], f, tx * 8, y, s, wk.lut);
                }
            }
            if (hits > best_hits) { best_hits = hits; best = k; }
        }
        wk.row_k[ty] = best;
        wk.row_h[ty] = best >= 0 ? best_hits : 0;
    }
}


// The camera position of each row of tiles: the one that matches the most
// pixels. Returns how many rows have an HD image.
static int search_rows(const uint16_t *fb, int cam, int last, int vy, uint8_t lut[3][32], int row_k[30])
{
    wk.fb = fb; wk.cam = cam; wk.last = last; wk.vy = vy; wk.lut = lut; wk.row_k = row_k;
    // look up everything the passes may need, so the threads only read
    for (int k = cam - SEARCH < 0 ? 0 : cam - SEARCH; k <= cam + SEARCH && k <= last; k++) {
        frame(k >> 3);
        hd_frame(k >> 3);
        shift_tab(k >> 3);
    }
    hd_par_rows(search_part, 30);
    int row_ok = 0;
    for (int ty = 0; ty < 30; ty++)
        if (row_k[ty] >= 0 && hd_frame(row_k[ty] >> 3)) row_ok++;
    return row_ok;
}

// Learns the colour table from the rows' positions k[]: for each channel and
// drawn value, the shown value seen most often. False if the picture doesn't
// follow one table (not the background, or recoloured some other way).
static bool learn_lut(const uint16_t *fb, const int k[30], int vy, uint8_t lut[3][32])
{
    static uint32_t hist[3][32][32];
    memset(hist, 0, sizeof hist);
    for (int ty = 0; ty < 30; ty++) {
        if (k[ty] < 0) continue;
        const uint16_t *f = frame(k[ty] >> 3);
        if (!f) continue;
        for (int y = ty * 8; y < ty * 8 + 8; y += 2) {
            int sy = y + vy;
            if (sy < 0 || sy >= 240) continue;
            for (int x = 0; x < 320; x += 2) {
                uint16_t p = fb[sy * 320 + x] & 0x7fff, b = bg_pixel(f, x, y, tile_shift(k[ty], x >> 3, ty));
                for (int c = 0; c < 3; c++) hist[c][b >> (5 * c) & 31][p >> (5 * c) & 31]++;
            }
        }
    }
    uint32_t total = 0, agree = 0;
    for (int c = 0; c < 3; c++) {
        int have[32], n = 0;
        for (int v = 0; v < 32; v++) {
            uint32_t best = 0, sum = 0;
            int bi = v;
            for (int w = 0; w < 32; w++) {
                sum += hist[c][v][w];
                if (hist[c][v][w] > best) { best = hist[c][v][w]; bi = w; }
            }
            total += sum;
            for (int w = bi - 1; w <= bi + 1; w++) if (w >= 0 && w < 32) agree += hist[c][v][w];
            if (sum >= 8) { lut[c][v] = (uint8_t)bi; have[n++] = v; }
        }
        if (n < 2) return false;
        // values not seen: straight line between the nearest seen ones
        bool seen[32] = {0};
        for (int i = 0; i < n; i++) seen[have[i]] = true;
        for (int v = 0; v < 32; v++) {
            if (seen[v]) continue;
            int lo = v, hi = v;
            while (lo >= 0 && !seen[lo]) lo--;
            while (hi < 32 && !seen[hi]) hi++;
            if (lo < 0) lut[c][v] = lut[c][hi];
            else if (hi > 31) lut[c][v] = lut[c][lo];
            else lut[c][v] = (uint8_t)(lut[c][lo] + (lut[c][hi] - lut[c][lo]) * (v - lo) / (hi - lo));
        }
        // the table only ever brightens or darkens: keep it in order
        for (int v = 1; v < 32; v++) if (lut[c][v] < lut[c][v - 1]) lut[c][v] = lut[c][v - 1];
    }
    return total && agree * 2 > total;   // half the picture at least
}

// What compose_rows works from: set by hdbg_render for each picture.
static struct {
    const uint16_t *fb, *fd;      // shown picture; the game's frame of position kd
    const uint32_t *hd;           // HD image of position kd
    uint32_t *out;
    int vy, kd, S, W;
    bool tinted;
    int row_k[30], tile_k[30][40];
    uint8_t map[3][256];          // through the colour table, when tinted
    uint8_t bgm[240][320];        // background pixels
} cmp;

static bool use_any(const uint8_t use[320])
{
    for (int x = 0; x < 320; x++) if (use[x]) return true;
    return false;
}

// Rows y0..y1 of the shown picture, scaled S times: the HD image where the
// background shows, the game's pixel elsewhere.
static void compose_rows(int y0, int y1)
{
    const uint16_t *fb = cmp.fb;
    int S = cmp.S, W = cmp.W;
    int hx[320];
    uint8_t use[320];
    for (int sy = y0; sy < y1; sy++) {
        int y = sy - cmp.vy, ty = y >> 3;
        bool row = y >= 0 && y < 240 && cmp.fd && cmp.hd;
        for (int x = 0; x < 320; x++) {
            uint16_t p = fb[sy * 320 + x] & 0x7fff;
            // the board leaves the last 7 columns black: the HD picture covers them
            use[x] = row && (cmp.row_k[ty] >= 0 || cmp.tile_k[ty][x >> 3] >= 0) && (cmp.bgm[sy][x] || (x >= 313 && p == 0));
            if (use[x]) hx[x] = x * S + floor_div(tile_shift(cmp.kd, x >> 3, ty) * S, 2);
        }
        bool any = use_any(use);
        for (int j = 0; j < S; j++) {
            uint32_t *o = &cmp.out[(size_t)(sy * S + j) * W];
            const uint32_t *src = any ? &cmp.hd[(size_t)(y * S + j) * W] : NULL;
            for (int x = 0; x < 320;) {
                if (!use[x]) {
                    uint32_t c = rgb(fb[sy * 320 + x]);
                    for (int i = 0; i < S; i++) o[x * S + i] = c;
                    x++;
                    continue;
                }
                // a run of HD pixels that are side by side in the HD image too
                int x1 = x + 1;
                while (x1 < 320 && use[x1] && hx[x1] == hx[x1 - 1] + S) x1++;
                int a = hx[x], n = (x1 - x) * S;
                if (a >= 0 && a + n <= W && !cmp.tinted)
                    memcpy(&o[x * S], &src[a], (size_t)n * 4);
                else
                    for (int i = 0; i < n; i++) {
                        int cx = a + i;
                        uint32_t c = src[cx < 0 ? 0 : cx >= W ? W - 1 : cx];
                        if (cmp.tinted)
                            c = (uint32_t)cmp.map[0][c >> 16 & 255] << 16 | (uint32_t)cmp.map[1][c >> 8 & 255] << 8 | cmp.map[2][c & 255];
                        o[x * S + i] = c;
                    }
                x = x1;
            }
        }
    }
}

// Runs fn over rows 0..n split between this thread and a few helpers. Rows
// cost very different amounts (sky against fighters), so each takes the
// next few rows until none are left.
#define HELPERS 3
static struct {
    SDL_sem *go[HELPERS], *done;
    int helpers, n, chunk;
    SDL_atomic_t next;
    void (*fn)(int, int);
} pool;

static void pool_part(int i, int parts)
{
    (void)i; (void)parts;
    for (;;) {
        int a = SDL_AtomicAdd(&pool.next, pool.chunk);
        if (a >= pool.n) break;
        pool.fn(a, a + pool.chunk < pool.n ? a + pool.chunk : pool.n);
    }
}

static int pool_thread(void *arg)
{
    int i = (int)(intptr_t)arg;
    for (;;) {
        SDL_SemWait(pool.go[i]);
        pool_part(i + 1, pool.helpers + 1);
        SDL_SemPost(pool.done);
    }
    return 0;
}

void hd_par_rows(void (*fn)(int, int), int n)
{
    static bool started;
    if (!started) {
        started = true;
        int want = SDL_GetCPUCount() - 1;
        if (want > HELPERS) want = HELPERS;
        pool.done = SDL_CreateSemaphore(0);
        for (int i = 0; i < want && pool.done; i++) {
            pool.go[i] = SDL_CreateSemaphore(0);
            SDL_Thread *t = pool.go[i] ? SDL_CreateThread(pool_thread, "hd compose", (void *)(intptr_t)i) : NULL;
            if (!t) break;
            SDL_DetachThread(t);
            pool.helpers++;
        }
    }
    pool.fn = fn; pool.n = n;
    pool.chunk = n >= 120 ? 4 : 1;
    SDL_AtomicSet(&pool.next, 0);
    for (int i = 0; i < pool.helpers; i++) SDL_SemPost(pool.go[i]);
    pool_part(0, pool.helpers + 1);
    for (int i = 0; i < pool.helpers; i++) SDL_SemWait(pool.done);
}

// Each tile's own position: while the camera moves fast the game draws
// parts of a row from different positions. The row's position unless
// another one near the camera matches the tile clearly better.
static void tiles_part(int ty0, int ty1)
{
    for (int ty = ty0; ty < ty1; ty++)
        for (int tx = 0; tx < 40; tx++) {
            int rk = wk.row_k[ty], bestk = rk, besth = -1, k2 = -1, h2 = -1;
            for (int d = -1; d <= 2 * SEARCH; d++) {
                int k = d < 0 ? rk : wk.cam + (d & 1 ? (d + 1) / 2 : -d / 2);
                if (k < 0 || k > wk.last || (d >= 0 && k == rk)) continue;
                const uint16_t *f = frame_ready(k >> 3);
                if (!f || !hd_frame_ready(k >> 3)) continue;
                int s = tile_shift(k, tx, ty), h = 0;
                for (int y = ty * 8; y < ty * 8 + 8; y++) {
                    int sy = y + wk.vy;
                    if (sy < 0 || sy >= 240) continue;
                    h += tile_row_hits(&wk.fb[sy * 320 + tx * 8], f, tx * 8, y, s, wk.lut);
                }
                if (d < 0) h += 4;                   // the row's position wins ties
                if (h > besth) { k2 = bestk; h2 = besth; besth = h; bestk = k; }
                else if (h > h2) { h2 = h; k2 = k; }
            }
            wk.tile_k[ty][tx] = besth >= 8 ? bestk : rk;
            // a second position, for tiles the game was half way through redrawing
            wk.tile_k2[ty][tx] = h2 >= 8 && k2 != wk.tile_k[ty][tx] ? k2 : -1;
        }
}

// Which pixels are nearly background (3: surely .. 0: not), rows sy0..sy1:
// the drawn colour through the table, or a pixel off.
static void near_part(int sy0, int sy1)
{
    const uint16_t *fb = wk.fb;
    uint8_t (*lut)[32] = wk.lut;
    bool tinted = wk.tinted;
    for (int sy = sy0; sy < sy1; sy++) {
        int y = sy - wk.vy, ty = y >> 3;
        for (int x = 0; x < 320; x++) {
            uint8_t nr = 0;
            bool set = false;
            for (int alt = 0; alt < 2; alt++) {
                int k = y >= 0 && y < 240 ? (alt ? wk.tile_k2 : wk.tile_k)[ty][x >> 3] : -1;
                const uint16_t *f = k >= 0 ? frame_ready(k >> 3) : NULL;
                const uint32_t *hd = k >= 0 ? hd_frame_ready(k >> 3) : NULL;
                if (!f || !hd) continue;
                uint16_t p = fb[sy * 320 + x] & 0x7fff;
                int s = tile_shift(k, x >> 3, ty), best = 99;
                for (int d = -1; d <= 1 && best; d++) {
                    uint16_t b = bg_pixel(f, x, y, s + 2 * d);
                    int m = 0;
                    for (int c = 0; c < 3; c++) {
                        int e = (p >> (5 * c) & 31) - lut[c][b >> (5 * c) & 31];
                        e = e < 0 ? -e : e;
                        if (e > m) m = e;
                    }
                    if (d == 0 && !tinted && p == b) m = 0;
                    else if (d == 0 && !tinted && m == 0) m = 1;   // only through the table
                    if (d && m < 2) m = 2;                         // a pixel off: nearly
                    if (m < best) best = m;
                }
                int q = best == 0 ? 3 : best <= (tinted ? 2 : 0) ? 3 : best <= (tinted ? 3 : 2) ? 2 : best <= (tinted ? 5 : 4) ? 1 : 0;
                if (q > nr || !set) { nr = (uint8_t)q; set = true; }
            }
            wk.near[sy][x] = nr;
        }
    }
}

// The screen shakes on a heavy hit: the whole picture moves up or down a
// few pixels, which the scroll variable doesn't say. The offset to add to
// vy that matches best, around camera position cam.
static int find_shake(const uint16_t *fb, int cam, int last, int vy)
{
    // First by exact matches; when few pixels match (the picture is
    // recoloured: darkened, a red flash) by correlation of brightness.
    // The background pixels sampled, which don't depend on the offset
    // (smp_ok[di]: false where the camera position has no frame).
    enum { SY0 = 16, SY1 = 224, SX0 = 8, SX1 = 312, NSY = (SY1 - SY0 + 3) / 4, NSX = (SX1 - SX0 + 2) / 3 };
    static uint16_t smp[3][NSY][NSX];
    bool smp_ok[3];
    for (int di = 0; di < 3; di++) {
        int k = cam + (di - 1) * 4;
        const uint16_t *f = k >= 0 && k <= last ? frame(k >> 3) : NULL;
        smp_ok[di] = f != NULL;
        if (!f) continue;
        for (int yi = 0; yi < NSY; yi++) {
            int y = SY0 + yi * 4;
            for (int xi = 0; xi < NSX; xi++) {
                int x = SX0 + xi * 3;
                smp[di][yi][xi] = bg_pixel(f, x, y, tile_shift(k, x >> 3, y >> 3));
            }
        }
    }
    {
        int best_dy = 0, best_h = -1, total = 0;
        for (int dy = -12; dy <= 12; dy++) {
            int h = 0;
            for (int di = 0; di < 3; di++) {
                if (!smp_ok[di]) continue;
                for (int yi = 0; yi < NSY; yi++) {
                    int sy = SY0 + yi * 4 + vy + dy;
                    if (sy < 0 || sy >= 240) continue;
                    const uint16_t *row = &fb[sy * 320 + SX0];
                    for (int xi = 0; xi < NSX; xi++) {
                        uint16_t b = smp[di][yi][xi];
                        if ((b & 31) + (b >> 5 & 31) + (b >> 10 & 31) < 6) continue;  // black stays black when recoloured
                        total += dy == 0;
                        h += (row[xi * 3] & 0x7fff) == b;
                    }
                }
            }
            if (h > best_h || (h == best_h && abs(dy) < abs(best_dy))) { best_h = h; best_dy = dy; }
        }
        if (best_h * 10 >= total) return best_dy;   // a third of one position
    }
    {
        static float pa[NSY * NSX], pb[NSY * NSX];
        int best_dy = 0;
        double best_c = -2;
        for (int dy = -12; dy <= 12; dy++) {
            double c = 0;
            for (int di = 0; di < 3; di++) {
                int n = 0;
                if (!smp_ok[di]) continue;
                for (int yi = 0; yi < NSY; yi++) {
                    int sy = SY0 + yi * 4 + vy + dy;
                    if (sy < 0 || sy >= 240) continue;
                    const uint16_t *row = &fb[sy * 320 + SX0];
                    for (int xi = 0; xi < NSX; xi++) {
                        uint16_t p = row[xi * 3] & 0x7fff, q = smp[di][yi][xi];
                        pa[n] = (float)((p & 31) + (p >> 5 & 31) + (p >> 10 & 31));
                        pb[n] = (float)((q & 31) + (q >> 5 & 31) + (q >> 10 & 31));
                        n++;
                    }
                }
                if (n < 100) continue;
                double ma = 0, mb = 0;
                for (int i = 0; i < n; i++) { ma += pa[i]; mb += pb[i]; }
                ma /= n; mb /= n;
                double sab = 0, saa = 0, sbb = 0;
                for (int i = 0; i < n; i++) {
                    double u = pa[i] - ma, v = pb[i] - mb;
                    sab += u * v; saa += u * u; sbb += v * v;
                }
                double r = saa > 0 && sbb > 0 ? sab / sqrt(saa * sbb) : 0;
                if (r > c) c = r;
            }
            if (c > best_c + 1e-9 || (c > best_c - 1e-9 && abs(dy) < abs(best_dy))) { best_c = c; best_dy = dy; }
        }
        return best_dy;
    }
}

const uint32_t *hdbg_render(int *out_w, int *out_h)
{
    if (!cfg.hd_backgrounds || !game.bg_table || !game.bg_camera || !game.bg_camera_div) return NULL;
    if (!stage_check() || !st.have_dir) return NULL;

    const uint16_t *fb = video_base();
    int stage = ram2[game.bg_stage];
    uint16_t div;
    memcpy(&div, &ram2[game.bg_camera_div + stage * 2], 2);
    int cam = div ? (int)(rd32(game.bg_camera) / div) : 0, last = (st.frames - 1) * 8;
    if (cam > last) cam = last;
    if (!hd_prefetch((cam + 4) >> 3)) return NULL;
    int vy = game.bg_vscroll ? (int8_t)ram2[game.bg_vscroll] : 0;

    int vy0 = vy;
    vy += find_shake(fb, cam, last, vy0);


    // The game sometimes recolours the whole background (darkened during a
    // finishing move, a red flash when a fighter is out of energy): then no
    // pixel matches exactly. A per-channel table from the drawn colour to the
    // shown one is learnt from the picture (the background is most of it),
    // and the HD image goes through the same table.
    uint8_t lut[3][32];
    for (int c = 0; c < 3; c++)
        for (int v = 0; v < 32; v++) lut[c][v] = (uint8_t)v;
    int row_k[30], row_ok = search_rows(fb, cam, last, vy, NULL, row_k);
    // While the camera moves fast the game can still be showing a position
    // more than half a step behind it, too far for find_shake's samples
    // around the camera: then the offset is looked for again around the
    // position most rows show.
    {
        int mode = -1, best = 0;
        for (int ty = 0; ty < 30; ty++) {
            int n = 0;
            if (row_k[ty] < 0) continue;
            for (int t = 0; t < 30; t++) n += row_k[t] == row_k[ty];
            if (n > best) { best = n; mode = row_k[ty]; }
        }
        // kept only if most rows then match exactly (not recoloured) and
        // more pixels match than before
        if (mode >= 0 && abs(mode - cam) > 4) {
            int vy2 = vy0 + find_shake(fb, mode, last, vy0);
            if (vy2 != vy) {
                int h1 = 0, h2 = 0, rk2[30];
                for (int ty = 0; ty < 30; ty++) h1 += wk.row_h[ty];
                int ok2 = search_rows(fb, cam, last, vy2, NULL, rk2);
                for (int ty = 0; ty < 30; ty++) h2 += wk.row_h[ty];
                if (ok2 >= 20 && h2 > h1) { vy = vy2; row_ok = ok2; memcpy(row_k, rk2, sizeof row_k); }
                else search_rows(fb, cam, last, vy, NULL, row_k);   // as it was
            }
        }
    }
    bool tinted = false, redraw = false;
    if (row_ok < 20) {
        int k0[30];
        for (int ty = 0; ty < 30; ty++) k0[ty] = row_ok && row_k[ty] >= 0 ? row_k[ty] : cam;
        if (!learn_lut(fb, k0, vy, lut)) return NULL;
        lut_prepare(lut);
        row_ok = search_rows(fb, cam, last, vy, lut, row_k);
        if (row_ok < 15) return NULL;
        if (!learn_lut(fb, row_k, vy, lut)) return NULL;
        // a table that hardly changes anything: the picture wasn't recoloured,
        // the game was half way through redrawing it (two camera positions)
        int dev = 0;
        for (int c = 0; c < 3; c++)
            for (int v = 4; v < 28; v++) {
                int e = lut[c][v] - v;
                if (e < 0) e = -e;
                if (e > dev) dev = e;
            }
        if (dev < 3) {
            redraw = true;
            for (int c = 0; c < 3; c++)
                for (int v = 0; v < 32; v++) lut[c][v] = (uint8_t)v;
        } else
            tinted = true;
    }
    if (!row_ok || !st.hd_w) return NULL;

    // 8-bit HD channel -> shown 8-bit channel, through the table
    uint8_t (*map)[256] = cmp.map;
    if (tinted)
        for (int c = 0; c < 3; c++)
            for (int v = 0; v < 256; v++) {
                int a = v * 31, i = a / 255, f = a % 255, j = i < 31 ? i + 1 : 31;
                int o = (lut[c][i] * (255 - f) + lut[c][j] * f) * 255 / (31 * 255);
                map[c][v] = (uint8_t)(o > 255 ? 255 : o);
            }

    int W, H, S;
    // One camera position for the whole HD picture. Half way through a
    // redraw the game shows rows (or parts of rows) from the old position
    // and the new one; the HD picture doesn't copy that tear: it shows the
    // position nearest the camera among those drawn on a few rows.
    int kd = -1;
    for (int ty = 0; ty < 30; ty++) {
        int k = row_k[ty], n = 0;
        if (k < 0 || !hd_frame(k >> 3)) continue;
        for (int t = 0; t < 30; t++) n += row_k[t] == k;
        if (n < 3) continue;
        if (kd < 0 || abs(k - cam) < abs(kd - cam)) kd = k;
    }
    if (kd < 0) return NULL;
    W = st.hd_w; H = st.hd_h; S = W / 320;
    static uint32_t *out;
    static size_t out_size;
    if (out_size < (size_t)W * H) {
        free(out);
        out = malloc((size_t)W * H * 4);
        out_size = out ? (size_t)W * H : 0;
        if (!out) return NULL;
    }
    // Each tile's own position: while the camera moves fast the game draws
    // parts of a row from different positions. The row's position unless
    // another one near the camera matches the tile clearly better.
    if (tinted) lut_prepare(lut);
    wk.fb = fb; wk.cam = cam; wk.last = last; wk.vy = vy; wk.lut = tinted ? lut : NULL; wk.tinted = tinted; wk.row_k = row_k;
    hd_par_rows(tiles_part, 30);
    // Which pixels are background: the drawn colour (through the table),
    // nearly. Then lone pixels follow their neighbours: a stray miss inside
    // the background (the game drew it a little off) shows the HD image, a
    // stray hit inside a fighter doesn't.
    uint8_t (*near)[320] = wk.near;
    uint8_t (*bgm)[320] = cmp.bgm;
    wk.lut = lut;                            // the table (identity when not tinted)
    hd_par_rows(near_part, 240);
    for (int sy = 0; sy < 240; sy++)
        for (int x = 0; x < 320; x++) {
            int n = 0;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int yy = sy + j, xx = x + i;
                    if ((i || j) && yy >= 0 && yy < 240 && xx >= 0 && xx < 320) n += near[yy][xx] == 3;
                }
            int q = near[sy][x];
            bgm[sy][x] = q == 3 ? n >= 2 : (q == 2 && n >= 5) || (q == 1 && n >= 7);
        }
    // half way through a redraw the old position's blocks match nothing:
    // inside the background they follow their wider neighbourhood
    if (redraw) {
        static uint8_t m2[240][320];
        for (int sy = 0; sy < 240; sy++)
            for (int x = 0; x < 320; x++) {
                m2[sy][x] = bgm[sy][x];
                if (bgm[sy][x]) continue;
                int n = 0, t = 0;
                for (int j = -2; j <= 2; j++)
                    for (int i = -2; i <= 2; i++) {
                        int yy = sy + j, xx = x + i;
                        if ((i || j) && yy >= 0 && yy < 240 && xx >= 0 && xx < 320) { t++; n += bgm[yy][xx]; }
                    }
                m2[sy][x] = n * 5 >= t * 4;
            }
        memcpy(bgm, m2, sizeof m2);
    }
    // the HD image of the chosen position: one clean picture even where the
    // game's own picture still mixes two positions
    cmp.fb = fb; cmp.vy = vy; cmp.kd = kd; cmp.S = S; cmp.W = W; cmp.tinted = tinted;
    cmp.fd = frame(kd >> 3); cmp.hd = hd_frame(kd >> 3); cmp.out = out;
    memcpy(cmp.row_k, row_k, sizeof row_k);
    memcpy(cmp.tile_k, wk.tile_k, sizeof cmp.tile_k);
    shift_tab(kd >> 3);                      // looked up here, not by the helpers at once
    hd_par_rows(compose_rows, 240);
    *out_w = W; *out_h = H;
    return out;
}
