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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME_PX (320 * 240)
#define MAX_FRAMES 256
#define HD_CACHE 8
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
    struct { int n; uint32_t *px; unsigned used; } hd[HD_CACHE];
    unsigned tick;
} st;

static void stage_reset(void)
{
    for (int i = 0; i < MAX_FRAMES; i++) { free(st.dec[i]); st.dec[i] = NULL; }
    for (int i = 0; i < HD_CACHE; i++) { free(st.hd[i].px); st.hd[i].px = NULL; }
    memset(st.missing, 0, sizeof st.missing);
    st.ready = st.have_dir = false;
    st.hd_w = st.hd_h = 0;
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

static const uint32_t *hd_frame(int n)
{
    if (n < 0 || n >= st.frames || st.missing[n]) return NULL;
    st.tick++;
    int slot = 0;
    for (int i = 0; i < HD_CACHE; i++) {
        if (st.hd[i].px && st.hd[i].n == n) { st.hd[i].used = st.tick; return st.hd[i].px; }
        if (!st.hd[i].px || st.hd[i].used < st.hd[slot].used) slot = i;
    }
    char path[4300];
    snprintf(path, sizeof path, "%sf%03d.png", st.dir, n);
    int w, h, c;
    uint8_t *img = stbi_load(path, &w, &h, &c, 3);
    if (!img || w % 320 || w * 3 != h * 4 || (st.hd_w && (w != st.hd_w || h != st.hd_h))) {
        if (img) fprintf(stderr, "hd backgrounds: %s: %dx%d, need a multiple of 320x240 like the others\n", path, w, h);
        stbi_image_free(img);
        st.missing[n] = 1;
        return NULL;
    }
    st.hd_w = w; st.hd_h = h;
    uint32_t *px = malloc((size_t)w * h * 4);
    if (px) for (size_t i = 0; i < (size_t)w * h; i++)
        px[i] = (uint32_t)img[i * 3] << 16 | img[i * 3 + 1] << 8 | img[i * 3 + 2];
    stbi_image_free(img);
    if (!px) return NULL;
    free(st.hd[slot].px);
    st.hd[slot].px = px; st.hd[slot].n = n; st.hd[slot].used = st.tick;
    return px;
}

static uint32_t rgb(uint16_t p)
{
    uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    return (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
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
    int vy = game.bg_vscroll ? (int8_t)ram2[game.bg_vscroll] : 0;

    // the camera position of each row of tiles: the one that matches the most pixels
    int row_k[30], row_ok = 0;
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
                        hits += (fb[sy * 320 + x] & 0x7fff) == bg_pixel(f, x, y, s);
                }
            }
            if (hits > best_hits) { best_hits = hits; best = k; }
        }
        row_k[ty] = best;
        if (best >= 0 && hd_frame(best >> 3)) row_ok++;
    }
    if (!row_ok || !st.hd_w) return NULL;

    int W = st.hd_w, H = st.hd_h, S = W / 320;
    static uint32_t *out;
    static size_t out_size;
    if (out_size < (size_t)W * H) {
        free(out);
        out = malloc((size_t)W * H * 4);
        out_size = out ? (size_t)W * H : 0;
        if (!out) return NULL;
    }
    for (int sy = 0; sy < 240; sy++) {
        int y = sy - vy, ty = y >> 3;
        int k = y >= 0 && y < 240 ? row_k[ty] : -1;
        const uint16_t *f = k >= 0 ? frame(k >> 3) : NULL;
        const uint32_t *hd = k >= 0 ? hd_frame(k >> 3) : NULL;
        for (int x = 0; x < 320; x++) {
            uint16_t p = fb[sy * 320 + x] & 0x7fff;
            int s = f && hd ? tile_shift(k, x >> 3, ty) : 0;
            uint32_t *o = &out[(size_t)sy * S * W + x * S];
            if (f && hd && p == bg_pixel(f, x, y, s)) {
                int hx = x * S + floor_div(s * S, 2);
                for (int j = 0; j < S; j++) {
                    const uint32_t *row = &hd[(size_t)(y * S + j) * W];
                    for (int i = 0; i < S; i++) {
                        int cx = hx + i;
                        o[(size_t)j * W + i] = row[cx < 0 ? 0 : cx >= W ? W - 1 : cx];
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
