// HD backgrounds (UltraCombo only): shows the player's own higher-resolution
// images in place of a stage's pre-rendered background.
//
// The images go in <data folder>/hd-backgrounds/<stage key>/f000.png ...
// one per camera position of the stage (f000 = far left). The key is logged
// when a fight starts. Every image must have the same size, a multiple of
// 320x240 (1280x960 is 4x).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The shown picture with the background replaced, or NULL when there is no
// HD background for what is on screen (use the normal picture then).
// *w, *h: its size.
const uint32_t *hdbg_render(int *w, int *h);

// Runs fn(y0, y1) over rows 0..n split between this thread and a few
// helpers (shared with hdlayer.c).
void hd_par_rows(void (*fn)(int, int), int n);
