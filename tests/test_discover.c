/* Unit tests for the pure half of discover.c (no X server needed): make test */
#include "../src/discover.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W DISC_BAND_W
#define H DISC_BAND_H
#define BG 0xff18181bU
#define FG 0xffe8e8e8U

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void fill(uint32_t *img, uint32_t c) { for (int i = 0; i < W * H; i++) img[i] = c; }
static void rect(uint32_t *img, int x, int y, int w, int h, uint32_t c) {
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            if (xx >= 0 && yy >= 0 && xx < W && yy < H) img[yy * W + xx] = c;
}
static void disc(uint32_t *img, int cx2, int cy2, int d, uint32_t c) {
    /* circle of diameter d whose bounding box starts at (cx2, cy2) */
    double r = d / 2.0;
    for (int yy = 0; yy < d; yy++)
        for (int xx = 0; xx < d; xx++) {
            double dx = xx + 0.5 - r, dy = yy + 0.5 - r;
            if (dx * dx + dy * dy <= r * r) img[(cy2 + yy) * W + cx2 + xx] = c;
        }
}
/* Three 10px glyphs: min (line), max (square outline), close (X) centred at cx[], cy */
static void glyphs(uint32_t *img, const int cx[3], int cy) {
    rect(img, cx[0] - 5, cy, 10, 1, FG);
    rect(img, cx[1] - 5, cy - 5, 10, 1, FG);
    rect(img, cx[1] - 5, cy + 4, 10, 1, FG);
    rect(img, cx[1] - 5, cy - 5, 1, 10, FG);
    rect(img, cx[1] + 4, cy - 5, 1, 10, FG);
    for (int i = 0; i < 10; i++) {
        img[(cy - 5 + i) * W + cx[2] - 5 + i] = FG;
        img[(cy - 5 + i) * W + cx[2] + 4 - i] = FG;
    }
}

static void test_measure(void) {
    static uint32_t base[W * H], cur[W * H];
    Rect r;
    bool red = false;

    /* Electron-style 24x24 circle, 47 px from the right, 10 px from the top */
    int cx[3] = {W - 96, W - 59, W - 22};
    fill(base, BG);
    glyphs(base, cx, 22);
    memcpy(cur, base, sizeof(base));
    disc(cur, W - 47 - 24, 10, 24, 0xff2c2c30U);
    glyphs(cur, cx, 22);
    CHECK(disc_measure_hover(base, cur, W, H, W - 59, 22, &r, &red));
    CHECK(r.x == W - 71 && r.y == 10 && r.w == 24 && r.h == 24);
    CHECK(!red);
    /* pointer near the rim of the circle still finds the whole box */
    CHECK(disc_measure_hover(base, cur, W, H, W - 66, 16, &r, &red) && r.w == 24 && r.h == 24);
    /* pointer on a neighbour that did not react */
    CHECK(!disc_measure_hover(base, cur, W, H, W - 22, 22, &r, &red));

    /* Tall 46x48 red Close box, 7 px from the right and the top */
    memcpy(cur, base, sizeof(base));
    rect(cur, W - 7 - 46, 7, 46, 48, 0xffc42b1cU);
    CHECK(disc_measure_hover(base, cur, W, H, W - 30, 30, &r, &red));
    CHECK(r.x == W - 53 && r.y == 7 && r.w == 46 && r.h == 48);
    CHECK(red);

    /* A box flush with the top-right corner is legitimate */
    memcpy(cur, base, sizeof(base));
    rect(cur, W - 46, 0, 46, 32, 0xff2c2c30U);
    CHECK(disc_measure_hover(base, cur, W, H, W - 20, 12, &r, &red) && r.x == W - 46 && r.y == 0 && r.h == 32);

    /* The whole title bar changed (focus change): not a button */
    fill(cur, 0xff303034U);
    CHECK(!disc_measure_hover(base, cur, W, H, W - 59, 22, &r, &red));
    /* A wide tab-like highlight is not a button either */
    memcpy(cur, base, sizeof(base));
    rect(cur, 20, 4, 150, 30, 0xff2c2c30U);
    CHECK(!disc_measure_hover(base, cur, W, H, 100, 20, &r, &red));
    /* An element cut by the bottom of the band */
    memcpy(cur, base, sizeof(base));
    rect(cur, W - 60, 40, 30, 24, 0xff2c2c30U);
    CHECK(!disc_measure_hover(base, cur, W, H, W - 45, 50, &r, &red));
}

static void test_glyphs(void) {
    static uint32_t img[W * H];
    int out[3], cy = 0;

    int a[3] = {W - 96, W - 59, W - 22}; /* pitch 37, 32 px title bar */
    fill(img, BG);
    glyphs(img, a, 16);
    rect(img, 0, 31, W, 1, 0xff3a3a3eU);      /* separator line */
    rect(img, 30, 40, 180, 16, 0xff505058U);  /* toolbar content below */
    CHECK(disc_detect_glyphs(img, W, H, out, &cy));
    CHECK(abs(out[DISC_BTN_MIN] - a[0]) <= 1 && abs(out[DISC_BTN_MAX] - a[1]) <= 1 &&
          abs(out[DISC_BTN_CLOSE] - a[2]) <= 1);
    CHECK(abs(cy - 16) <= 1);

    int b[3] = {W - 122, W - 76, W - 30}; /* pitch 46, glyphs low in a tall title bar */
    fill(img, BG);
    glyphs(img, b, 31);
    CHECK(disc_detect_glyphs(img, W, H, out, &cy));
    CHECK(abs(out[DISC_BTN_MAX] - b[1]) <= 1 && abs(cy - 31) <= 1);

    fill(img, BG); /* empty title bar */
    CHECK(!disc_detect_glyphs(img, W, H, out, &cy));
    int c[3] = {W - 150, W - 100, W - 22}; /* uneven spacing: not a caption row */
    glyphs(img, c, 16);
    CHECK(!disc_detect_glyphs(img, W, H, out, &cy));
}

static DiscRecord fresh(void) {
    DiscRecord r;
    memset(&r, 0, sizeof(r));
    r.in_use = true;
    return r;
}

static void test_records(void) {
    DiscBox mn = {84, 10, 24, 24}, mx = {47, 10, 24, 24}, cl = {10, 10, 24, 24};
    int gl[3] = {96, 59, 22};

    /* One hover on Maximize plus the glyph hint identifies it at once */
    DiscRecord r = fresh();
    disc_record_set_glyphs(&r, gl, 22);
    CHECK(!r.max_known);
    CHECK(disc_record_add_box(&r, mx, false));
    CHECK(r.max_known && !r.complete && r.btn[DISC_BTN_MAX].roff == 47);
    CHECK(!disc_record_add_box(&r, mx, false)); /* same measurement again: nothing new */
    disc_record_add_box(&r, cl, true);
    CHECK(!r.complete);
    disc_record_add_box(&r, mn, false);
    CHECK(r.complete && r.btn[DISC_BTN_MIN].roff == 84 && r.btn[DISC_BTN_CLOSE].roff == 10);

    /* A fourth title-bar button further left does not disturb the three */
    disc_record_add_box(&r, (DiscBox){130, 10, 24, 24}, false);
    CHECK(r.complete && r.btn[DISC_BTN_MIN].roff == 84);

    /* Fade-in: a larger re-measurement replaces the partial one; a single smaller one does not */
    DiscRecord f = fresh();
    disc_record_set_glyphs(&f, gl, 22);
    disc_record_add_box(&f, (DiscBox){49, 12, 20, 20}, false);
    disc_record_add_box(&f, mx, false);
    CHECK(f.btn[DISC_BTN_MAX].w == 24);
    disc_record_add_box(&f, (DiscBox){49, 12, 20, 20}, false);
    CHECK(f.btn[DISC_BTN_MAX].w == 24);

    /* No glyph hint: red Close in the corner, then the neighbours at an even pitch */
    DiscRecord s = fresh();
    disc_record_add_box(&s, (DiscBox){53, 7, 46, 48}, false);
    CHECK(!s.max_known); /* a lone box proves nothing */
    disc_record_add_box(&s, (DiscBox){7, 7, 46, 48}, true);
    CHECK(s.max_known && s.btn[DISC_BTN_MAX].roff == 53);
    disc_record_add_box(&s, (DiscBox){99, 7, 46, 48}, false);
    CHECK(s.complete);

    /* Click only (app without hover highlight): the glyph under the click becomes the hit area */
    DiscRecord c = fresh();
    disc_record_set_glyphs(&c, gl, 16);
    CHECK(disc_record_add_click(&c, 60, 15, DISC_BTN_MAX));
    CHECK(c.max_known && !c.complete && c.btn_clicked[DISC_BTN_MAX]);
    CHECK(c.btn[DISC_BTN_MAX].roff < 59 && c.btn[DISC_BTN_MAX].roff + c.btn[DISC_BTN_MAX].w > 59);
    /* a later hover measurement turns the click point into an exact box */
    disc_record_add_box(&c, (DiscBox){47, 4, 24, 24}, false);
    CHECK(c.btn_src[DISC_BTN_MAX] == DISC_SRC_HOVER && c.btn[DISC_BTN_MAX].roff == 47 &&
          c.btn_clicked[DISC_BTN_MAX]);

    /* A click outcome overrides a positional guess */
    DiscRecord o = fresh();
    disc_record_set_glyphs(&o, gl, 22);
    disc_record_add_box(&o, mx, false);
    disc_record_add_box(&o, mn, false);
    CHECK(o.btn[DISC_BTN_MAX].roff == 47);
    disc_record_add_click(&o, 90, 20, DISC_BTN_MAX); /* the "min" box actually maximized */
    CHECK(o.btn[DISC_BTN_MAX].roff == 84 && o.btn_clicked[DISC_BTN_MAX]);

    /* Two clicks on the learned Maximize box that do nothing: forget it */
    DiscRecord m = fresh();
    disc_record_set_glyphs(&m, gl, 22);
    disc_record_add_box(&m, mx, false);
    disc_record_max_miss(&m);
    CHECK(m.max_known);
    disc_record_max_miss(&m);
    CHECK(!m.max_known);
}

int main(void) {
    test_measure();
    test_glyphs();
    test_records();
    if (failures == 0) printf("discover: all tests passed\n");
    return failures == 0 ? 0 : 1;
}
