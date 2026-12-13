#pragma once
#include <math.h>

// Baked tiles use 10px corners at 44px. The backing, shadow and any
// concentric stroke share one integer box, including during the install pop.
enum { ICON_TILE = 44, ICON_CORNER = 10 };
typedef struct { int x, y, side, radius; } IconBox;

static inline IconBox icon_box(float x, float y, float side) {
    int n = (int)floorf(side + .5f);
    int r = (n * ICON_CORNER + ICON_TILE/2) / ICON_TILE;
    return (IconBox){(int)floorf(x + .5f), (int)floorf(y + .5f), n, r};
}
static inline IconBox icon_expand(IconBox b, int pad) {
    return (IconBox){b.x - pad, b.y - pad, b.side + 2*pad, b.radius + pad};
}
