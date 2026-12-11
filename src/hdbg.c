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
#define WINDOW 7               // positions loaded in advance around the camera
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
    if (st.lock) { SDL_CondBroadcast(st.done); SDL_UnlockMutex(st.lock); }
    st.ready = st.have_dir = false;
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
    st.keys = keys; st.scroll = scroll; st.frames = frames;
    st.key = fnv(2166136261u, &ram2[keys], FRAME_PX * 2);
    snprintf(st.dir, sizeof st.dir, "%shd-backgrounds/%08x/", data_dir(), st.key);
    char path[4300];
    snprintf(path, sizeof path, "%sf000.png", st.dir);
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    st.have_dir = f != NULL;
    st.ready = true;
    fprintf(stderr, "hd backgrounds: stage %08x, %d camera positions, %s\n", st.key, frames,
            st.have_dir ? "images found" : "no images (folder hd-backgrounds/<stage>/)");
    return true;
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

// Shift of tile (tx, ty) at camera position k, in half pixels.
static int tile_shift(int k, int tx, int ty)
{
    int n = k >> 3, sub = k & 7;
    if (!sub) return 0;
    uint32_t tab = st.scroll + rd32be(st.scroll + 12 + 4 * n);
    if (tab > RAM2_SIZE - 1200) return 0;
    return floor_div((int8_t)ram2[tab + ty * 40 + tx] * sub, 8);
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
    static const int ahead[WINDOW] = { 0, 1, 2, -1, 3, 4, -2 };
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
static const uint32_t *hd_frame(int n)
{
    if (n < 0 || n >= st.frames) return NULL;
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

// Start the loading thread once, and tell it where the camera is.
static void hd_prefetch(int n)
{
    if (!st.lock) {
        st.lock = SDL_CreateMutex();
        st.wake = SDL_CreateCond();
        st.done = SDL_CreateCond();
        for (int i = 0; i < HD_CACHE; i++) st.hd[i].n = -1;
        st.want = -1;
        if (!st.lock || !st.wake || !st.done) { fprintf(stderr, "hd backgrounds: %s\n", SDL_GetError()); exit(1); }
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
}

static uint32_t rgb(uint16_t p)
{
    uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    return (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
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

// The camera position of each row of tiles: the one that matches the most
// pixels. Returns how many rows have an HD image.
static int search_rows(const uint16_t *fb, int cam, int last, int vy, uint8_t lut[3][32], int row_k[30])
{
    int row_ok = 0;
    for (int ty = 0; ty < 30; ty++) {
        int best = -1, best_hits = 320 * 8 / 4;  // a quarter at least: fighters cover the rest
        for (int d = 0; d <= 2 * SEARCH; d++) {
            int k = cam + (d & 1 ? (d + 1) / 2 : -d / 2);
            const uint16_t *f = k >= 0 && k <= last ? frame(k >> 3) : NULL;
            if (!f) continue;
            int hits = 0;
            for (int tx = 0; tx < 40; tx++) {
                int s = tile_shift(k, tx, ty);
                for (int y = ty * 8; y < ty * 8 + 8; y++) {
                    int sy = y + vy;
                    if (sy < 0 || sy >= 240) continue;
                    for (int x = tx * 8; x < tx * 8 + 8; x++)
                        hits += matches(fb[sy * 320 + x] & 0x7fff, bg_pixel(f, x, y, s), lut);
                }
            }
            if (hits > best_hits) { best_hits = hits; best = k; }
        }
        row_k[ty] = best;
        if (best >= 0 && hd_frame(best >> 3)) row_ok++;
    }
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
    hd_prefetch((cam + 4) >> 3);
    int vy = game.bg_vscroll ? (int8_t)ram2[game.bg_vscroll] : 0;

    // The screen shakes on a heavy hit: the whole picture moves up or down a
    // few pixels, which the scroll variable doesn't say. Find the offset that
    // matches best, around the camera position.
    // First by exact matches; when few pixels match (the picture is
    // recoloured: darkened, a red flash) by correlation of brightness.
    {
        int best_dy = 0, best_h = -1, total = 0;
        for (int dy = -12; dy <= 12; dy++) {
            int h = 0;
            for (int d = -4; d <= 4; d += 4) {
                int k = cam + d;
                const uint16_t *f = k >= 0 && k <= last ? frame(k >> 3) : NULL;
                if (!f) continue;
                for (int y = 16; y < 224; y += 4) {
                    int sy = y + vy + dy;
                    if (sy < 0 || sy >= 240) continue;
                    for (int x = 8; x < 312; x += 3) {
                        uint16_t b = bg_pixel(f, x, y, tile_shift(k, x >> 3, y >> 3));
                        if ((b & 31) + (b >> 5 & 31) + (b >> 10 & 31) < 6) continue;  // black stays black when recoloured
                        total += dy == 0;
                        h += (fb[sy * 320 + x] & 0x7fff) == b;
                    }
                }
            }
            if (h > best_h || (h == best_h && abs(dy) < abs(best_dy))) { best_h = h; best_dy = dy; }
        }
        if (best_h * 10 >= total) { vy += best_dy; goto shake_done; }   // a third of one position
    }
    {
        static float pa[64 * 104], pb[64 * 104];
        int best_dy = 0;
        double best_c = -2;
        for (int dy = -12; dy <= 12; dy++) {
            double c = 0;
            for (int d = -4; d <= 4; d += 4) {
                int k = cam + d, n = 0;
                const uint16_t *f = k >= 0 && k <= last ? frame(k >> 3) : NULL;
                if (!f) continue;
                for (int y = 16; y < 224; y += 4) {
                    int sy = y + vy + dy;
                    if (sy < 0 || sy >= 240) continue;
                    for (int x = 8; x < 312; x += 3) {
                        uint16_t p = fb[sy * 320 + x] & 0x7fff, q = bg_pixel(f, x, y, tile_shift(k, x >> 3, y >> 3));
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
        vy += best_dy;
    }
shake_done:;

    // The game sometimes recolours the whole background (darkened during a
    // finishing move, a red flash when a fighter is out of energy): then no
    // pixel matches exactly. A per-channel table from the drawn colour to the
    // shown one is learnt from the picture (the background is most of it),
    // and the HD image goes through the same table.
    uint8_t lut[3][32];
    for (int c = 0; c < 3; c++)
        for (int v = 0; v < 32; v++) lut[c][v] = (uint8_t)v;
    int row_k[30], row_ok = search_rows(fb, cam, last, vy, NULL, row_k);
    bool tinted = false, redraw = false;
    if (row_ok < 20) {
        int k0[30];
        for (int ty = 0; ty < 30; ty++) k0[ty] = row_ok && row_k[ty] >= 0 ? row_k[ty] : cam;
        if (!learn_lut(fb, k0, vy, lut)) return NULL;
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
    static uint8_t map[3][256];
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
    static int tile_k[30][40], tile_k2[30][40];
    for (int ty = 0; ty < 30; ty++)
        for (int tx = 0; tx < 40; tx++) {
            int bestk = row_k[ty], besth = -1, k2 = -1, h2 = -1;
            for (int d = -1; d <= 2 * SEARCH; d++) {
                int k = d < 0 ? row_k[ty] : cam + (d & 1 ? (d + 1) / 2 : -d / 2);
                if (k < 0 || k > last || (d >= 0 && k == row_k[ty])) continue;
                const uint16_t *f = frame(k >> 3);
                if (!f || !hd_frame(k >> 3)) continue;
                int s = tile_shift(k, tx, ty), h = 0;
                for (int y = ty * 8; y < ty * 8 + 8; y++) {
                    int sy = y + vy;
                    if (sy < 0 || sy >= 240) continue;
                    for (int x = tx * 8; x < tx * 8 + 8; x++)
                        h += matches(fb[sy * 320 + x] & 0x7fff, bg_pixel(f, x, y, s), tinted ? lut : NULL);
                }
                if (d < 0) h += 4;                   // the row's position wins ties
                if (h > besth) { k2 = bestk; h2 = besth; besth = h; bestk = k; }
                else if (h > h2) { h2 = h; k2 = k; }
            }
            tile_k[ty][tx] = besth >= 8 ? bestk : row_k[ty];
            // a second position, for tiles the game was half way through redrawing
            tile_k2[ty][tx] = h2 >= 8 && k2 != tile_k[ty][tx] ? k2 : -1;
        }

    // Which pixels are background: the drawn colour (through the table),
    // nearly. Then lone pixels follow their neighbours: a stray miss inside
    // the background (the game drew it a little off) shows the HD image, a
    // stray hit inside a fighter doesn't.
    static uint8_t near[240][320], bgm[240][320];
    static uint16_t pred[240][320];
    for (int sy = 0; sy < 240; sy++) {
        int y = sy - vy, ty = y >> 3;
        for (int x = 0; x < 320; x++) {
            near[sy][x] = 0; pred[sy][x] = 0xffff;
            for (int alt = 0; alt < 2; alt++) {
            int k = y >= 0 && y < 240 ? (alt ? tile_k2 : tile_k)[ty][x >> 3] : -1;
            const uint16_t *f = k >= 0 ? frame(k >> 3) : NULL;
            const uint32_t *hd = k >= 0 ? hd_frame(k >> 3) : NULL;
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
            if (q > near[sy][x] || pred[sy][x] == 0xffff) {
                uint16_t b = bg_pixel(f, x, y, s);
                near[sy][x] = (uint8_t)q;
                pred[sy][x] = (uint16_t)(lut[0][b & 31] | lut[1][b >> 5 & 31] << 5 | lut[2][b >> 10 & 31] << 10);
            }
            }
        }
    }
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
    static int tile_bg[30][40];
    memset(tile_bg, 0, sizeof tile_bg);
    for (int sy = 0; sy < 240; sy++) {
        int y = sy - vy;
        if (y < 0 || y >= 240) continue;
        for (int x = 0; x < 320; x++) tile_bg[y >> 3][x >> 3] += bgm[sy][x];
    }
    for (int sy = 0; sy < 240; sy++) {
        int y = sy - vy, ty = y >> 3;
        for (int x = 0; x < 320; x++) {
            // the HD image of the row's position: one clean picture even where the
            // game's own picture still mixes two positions
            int k = y >= 0 && y < 240 && (row_k[ty] >= 0 || tile_k[ty][x >> 3] >= 0) ? kd : -1;
            const uint16_t *f = k >= 0 ? frame(k >> 3) : NULL;
            const uint32_t *hd = k >= 0 ? hd_frame(k >> 3) : NULL;
            uint16_t p = fb[sy * 320 + x] & 0x7fff;
            int s = f && hd ? tile_shift(k, x >> 3, ty) : 0;
            uint32_t *o = &out[(size_t)sy * S * W + x * S];
            // the board leaves the last 7 columns black: the HD picture covers them
            if (f && hd && (bgm[sy][x] || (x >= 313 && p == 0))) {
                int hx = x * S + floor_div(s * S, 2);
                for (int j = 0; j < S; j++) {
                    const uint32_t *row = &hd[(size_t)(y * S + j) * W];
                    for (int i = 0; i < S; i++) {
                        int cx = hx + i;
                        uint32_t c = row[cx < 0 ? 0 : cx >= W ? W - 1 : cx];
                        if (tinted)
                            c = (uint32_t)map[0][c >> 16 & 255] << 16 | (uint32_t)map[1][c >> 8 & 255] << 8 | map[2][c & 255];
                        o[(size_t)j * W + i] = c;
                    }
                }
            } else {
                uint32_t c = rgb(p);
                for (int j = 0; j < S; j++)
                    for (int i = 0; i < S; i++) o[(size_t)j * W + i] = c;
            }
        }
    }
    *out_w = W; *out_h = H;
    return out;
}
