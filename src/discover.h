#ifndef WIN11_SNAP_DISCOVER_H
#define WIN11_SNAP_DISCOVER_H

/* Universal caption-button discovery.
 *
 * The daemon never presumes where a self-drawn window keeps its Minimize / Maximize / Close
 * buttons. Geometry is only ever
 *   - built by construction (theme CSS for Muffin SSD frames and GTK header bars),
 *   - declared by the app (_WIN11_MAX_BUTTON), or
 *   - measured here, per WM_CLASS and per state (maximized / normal):
 *       hover   - the highlight the app paints under the pointer gives the exact box,
 *       click   - a click followed by maximize / minimize / close proves which button it was,
 *       glyphs  - three evenly spaced glyphs in the title bar are only a hint for identity.
 * Boxes are stored relative to the top-right corner of the visible frame. */

#include "common.h"
#include "x11_state.h"

#include <stdio.h>

#define DISC_BAND_W 240
#define DISC_BAND_H 64
#define DISC_MAX_CANDS 6
#define DISC_MAX_RECORDS 48

enum { DISC_BTN_MIN = 0, DISC_BTN_MAX = 1, DISC_BTN_CLOSE = 2 };
enum { DISC_SRC_NONE = 0, DISC_SRC_POINT = 1, DISC_SRC_HOVER = 2 };

typedef struct {
    int roff; /* visible frame right edge -> box right edge (px, >= 0) */
    int top;  /* visible frame top -> box top (px, >= 0) */
    int w;
    int h;
} DiscBox;

typedef struct {
    DiscBox box;
    bool red;         /* highlight was Close-red */
    int click_id;     /* -1, or DISC_BTN_* proven by a click outcome */
    int src;          /* DISC_SRC_POINT (click only) or DISC_SRC_HOVER (measured box) */
    int shrink_votes; /* consecutive smaller re-measurements */
} DiscCand;

typedef struct {
    bool in_use;
    char wm_class[64];
    bool maximized;

    DiscCand cands[DISC_MAX_CANDS];
    int ncands;

    bool has_glyph;
    int glyph_cx[3]; /* frame right edge -> glyph centre, indexed DISC_BTN_* */
    int glyph_cy;    /* frame top -> glyph centre */
    int glyph_votes;

    /* Derived by disc_record_solve() */
    DiscBox btn[3];
    int btn_src[3];
    bool btn_clicked[3];
    bool max_known; /* btn[DISC_BTN_MAX] is identified */
    bool complete;  /* all three boxes are hover-measured and aligned */

    int max_fail;
    bool dirty;
} DiscRecord;

/* ---- Pure image / record logic (no X11; unit-tested in tests/test_discover.c) ---- */

/* Pixels are 0xAARRGGBB, row-major, W x H. px,py is the pointer inside the image. */
bool disc_measure_hover(const uint32_t *base, const uint32_t *cur, int W, int H,
                        int px, int py, Rect *out, bool *out_red);
/* Finds the three right-most evenly spaced glyphs. out_cx is indexed DISC_BTN_* (image x). */
bool disc_detect_glyphs(const uint32_t *img, int W, int H, int out_cx[3], int *out_cy);

void disc_record_solve(DiscRecord *rec);
bool disc_record_add_box(DiscRecord *rec, DiscBox box, bool red);
bool disc_record_add_click(DiscRecord *rec, int pt_roff, int pt_top, int btn_id);
bool disc_record_set_glyphs(DiscRecord *rec, const int cx[3], int cy);
void disc_record_max_miss(DiscRecord *rec);

/* ---- Store ---- */

void discover_init(Display *dpy, Window root, const X11Atoms *atoms, int dpi_scale, bool debug);
void discover_set_enabled(bool enabled);
bool discover_is_enabled(void);
const DiscRecord *discover_lookup(const char *wm_class, bool maximized);
unsigned discover_version(void);
void discover_invalidate(const char *wm_class, bool maximized);
int discover_forget(const char *wm_class); /* NULL = everything; returns records removed */
void discover_flush(void);
void discover_shutdown(void); /* writes pending measurements */
void discover_reload_if_changed(void);
void discover_dump(FILE *fp);
const char *discover_store_path(void);

/* ---- Live measurement (daemon) ---- */

/* Feed the window under the pointer (NULL when none qualifies). */
void discover_pointer(const WindowInfo *info, bool focused, int px, int py, uint64_t now);
void discover_button_press(const WindowInfo *info, bool on_overlay, int px, int py, uint64_t now);
void discover_button_release(int px, int py, uint64_t now);
void discover_tick(uint64_t now);
int discover_poll_timeout(uint64_t now); /* ms until the next timer, -1 when idle */
/* Checked right before an overlay is attached: false when the window no longer matches. */
bool discover_verify_overlay(const WindowInfo *info);

/* ---- One-shot active calibration (CLI): moves the pointer over the title bar ---- */
int discover_probe_window(const AppConfig *cfg, Window win);

#endif
