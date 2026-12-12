// HD layered stages (UltraCombo only): stages the game draws from layers
// rather than from whole pre-rendered frames, so hdbg.c can't replace them.
// KI1's canyon (Thunder's stage) is the one handled: an animated sky, a wide
// cliff bitmap that scrolls with the camera, drifting haze added over it and
// a bridge of 3D logs drawn as scaled sprites.
//
// The player's images go in <data folder>/hd-backgrounds/<stage key>/ (the
// key is logged when the stage loads), all at one scale S of the game's
// pixels (4 for 1280x960):
//   sky_000.png ... one per frame of the sky's animation, 320S x 80S
//   cliff.png       the cliff bitmap, 500S x 180S, alpha where the sky shows
//   haze.png        320S x 51S, added to what is under it (black adds nothing)
//   log_00.png ...  the 32 views of a log, upright, alpha around it
// A missing layer is shown as the game draws it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Called at every vblank (from video_vblank): notes what the game drew with.
// Only reads RAM.
void hdlayer_vblank(void);

// The shown picture with the layers in HD, or NULL (use the normal picture).
const uint32_t *hdlayer_render(int *w, int *h);
