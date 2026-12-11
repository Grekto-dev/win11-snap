#define _DEFAULT_SOURCE
#include "discover.h"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define DIFF_T 8            /* summed RGB difference that counts as "changed" */
#define DWELL_MS 160        /* pointer rest before the first hover sample */
#define DWELL_REPEAT_MS 170 /* second sample, after hover fade-in transitions */
#define POST_BASE_MS 240    /* wait after leaving the band before a no-hover baseline */
#define BASE_REFRESH_MS 4000
#define BASE_MAX_AGE_MS 30000
#define CAPTURE_THROTTLE_MS 1500
#define CLICK_WATCH_MS 900
#define MAX_PENDING 3

/* ======================================================================================
 * Pure logic
 * ====================================================================================== */

static inline int pix_diff(uint32_t a, uint32_t b) {
    int dr = (int)((a >> 16) & 0xff) - (int)((b >> 16) & 0xff);
    int dg = (int)((a >> 8) & 0xff) - (int)((b >> 8) & 0xff);
    int db = (int)(a & 0xff) - (int)(b & 0xff);
    return abs(dr) + abs(dg) + abs(db);
}

static int col_changed(const uint32_t *a, const uint32_t *b, int W, int x, int y0, int y1) {
    int n = 0;
    for (int y = y0; y <= y1; y++) {
        if (pix_diff(a[y * W + x], b[y * W + x]) > DIFF_T) n++;
    }
    return n;
}

static int row_changed(const uint32_t *a, const uint32_t *b, int W, int y, int x0, int x1) {
    int n = 0;
    for (int x = x0; x <= x1; x++) {
        if (pix_diff(a[y * W + x], b[y * W + x]) > DIFF_T) n++;
    }
    return n;
}

bool disc_measure_hover(const uint32_t *base, const uint32_t *cur, int W, int H,
                        int px, int py, Rect *out, bool *out_red) {
    if (!base || !cur || px < 0 || py < 0 || px >= W || py >= H) return false;

    /* Seed: the pixels right under the pointer must have changed */
    int x0 = px - 3 < 0 ? 0 : px - 3;
    int x1 = px + 3 >= W ? W - 1 : px + 3;
    int y0 = py - 3 < 0 ? 0 : py - 3;
    int y1 = py + 3 >= H ? H - 1 : py + 3;
    int n = 0, tot = 0;
    for (int y = y0; y <= y1; y++) {
        tot += x1 - x0 + 1;
        n += row_changed(base, cur, W, y, x0, x1);
    }
    if (n * 2 < tot) return false;

    /* Grow the rectangle while a nearby line still carries part of the highlight. Looking up to
     * 3 lines ahead steps over the button's own glyph strokes, which often keep their colour. */
    for (int iter = 0; iter < 400; iter++) {
        bool grew = false;
        int hh = y1 - y0 + 1;
        int ww = x1 - x0 + 1;
        int need_col = hh / 8 < 3 ? 3 : hh / 8;
        int need_row = ww / 8 < 3 ? 3 : ww / 8;
        for (int k = 1; k <= 3 && x0 - k >= 0; k++) {
            if (col_changed(base, cur, W, x0 - k, y0, y1) >= need_col) { x0 -= k; grew = true; break; }
        }
        for (int k = 1; k <= 3 && x1 + k < W; k++) {
            if (col_changed(base, cur, W, x1 + k, y0, y1) >= need_col) { x1 += k; grew = true; break; }
        }
        for (int k = 1; k <= 3 && y0 - k >= 0; k++) {
            if (row_changed(base, cur, W, y0 - k, x0, x1) >= need_row) { y0 -= k; grew = true; break; }
        }
        for (int k = 1; k <= 3 && y1 + k < H; k++) {
            if (row_changed(base, cur, W, y1 + k, x0, x1) >= need_row) { y1 += k; grew = true; break; }
        }
        if (x1 - x0 + 1 > 84 || y1 - y0 + 1 > 62) return false; /* bigger than any caption button */
        if (!grew) break;
    }

    int w = x1 - x0 + 1;
    int h = y1 - y0 + 1;
    if (w < 14 || h < 14) return false;
    /* Touching the left or bottom border of the band: the element may continue outside it */
    if (x0 == 0 || y1 == H - 1) return false;

    long cnt = 0, sr = 0, sg = 0, sb = 0;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            uint32_t c = cur[y * W + x];
            if (pix_diff(base[y * W + x], c) > DIFF_T) {
                cnt++;
                sr += (c >> 16) & 0xff;
                sg += (c >> 8) & 0xff;
                sb += c & 0xff;
            }
        }
    }
    if (cnt * 2 < (long)w * h) return false;

    if (out) *out = (Rect){x0, y0, w, h};
    if (out_red) {
        int r = (int)(sr / cnt), g = (int)(sg / cnt), b = (int)(sb / cnt);
        *out_red = (r >= 150 && g <= 110 && b <= 110 && r - (g > b ? g : b) >= 70);
    }
    return true;
}

bool disc_detect_glyphs(const uint32_t *img, int W, int H, int out_cx[3], int *out_cy) {
    static const int wins[4][2] = {{5, 30}, {10, 40}, {18, 52}, {26, 62}};
    if (!img || W < 96 || H < 22) return false;

    for (int wi = 0; wi < 4; wi++) {
        int y0 = wins[wi][0];
        int y1 = wins[wi][1];
        if (y1 > H - 2) y1 = H - 2;
        if (y1 - y0 < 14) continue;

        int ref_x = W - 3;
        uint32_t mid_bg = img[((y0 + y1) / 2) * W + ref_x];
        struct { int x0; int x1; } spans[8];
        int ns = 0;
        bool in_span = false;
        int cur_x1 = 0;

        for (int x = W - 4; x >= 4 && ns < 8; x--) {
            bool active = false;
            for (int y = y0; y <= y1; y++) {
                uint32_t row_bg = img[y * W + ref_x];
                if (pix_diff(row_bg, mid_bg) > 12) row_bg = mid_bg;
                if (pix_diff(img[y * W + x], row_bg) > 9) {
                    active = true;
                    break;
                }
            }
            if (active) {
                if (!in_span) {
                    in_span = true;
                    cur_x1 = x;
                }
            } else if (in_span) {
                in_span = false;
                int sw = cur_x1 - x;
                if (sw > 42) break; /* a title or other wide element: the button row ended */
                if (sw >= 5) {
                    spans[ns].x0 = x + 1;
                    spans[ns].x1 = cur_x1;
                    ns++;
                }
            }
        }
        if (ns < 3) continue;

        double c0 = 0.5 * (spans[0].x0 + spans[0].x1);
        double c1 = 0.5 * (spans[1].x0 + spans[1].x1);
        double c2 = 0.5 * (spans[2].x0 + spans[2].x1);
        double p1 = c0 - c1;
        double p2 = c1 - c2;
        if (p1 < 20.0 || p1 > 64.0 || p2 < 20.0 || p2 > 64.0 || fabs(p1 - p2) > 5.0) continue;
        if (W - spans[0].x1 > 70) continue; /* the right-most glyph must sit near the corner */

        int ry0 = -1, ry1 = -1;
        for (int y = y0; y <= y1; y++) {
            uint32_t row_bg = img[y * W + ref_x];
            if (pix_diff(row_bg, mid_bg) > 12) row_bg = mid_bg;
            bool row_active = false;
            for (int s = 0; s < 3 && !row_active; s++) {
                for (int x = spans[s].x0; x <= spans[s].x1; x++) {
                    if (pix_diff(img[y * W + x], row_bg) > 9) {
                        row_active = true;
                        break;
                    }
                }
            }
            if (row_active) {
                if (ry0 < 0) ry0 = y;
                ry1 = y;
            }
        }
        if (ry0 < 0) continue;

        out_cx[DISC_BTN_CLOSE] = (int)lround(c0);
        out_cx[DISC_BTN_MAX] = (int)lround(c1);
        out_cx[DISC_BTN_MIN] = (int)lround(c2);
        if (out_cy) *out_cy = (ry0 + ry1) / 2;
        return true;
    }
    return false;
}

static int box_center_roff(const DiscBox *b) { return b->roff + b->w / 2; }
static int box_center_top(const DiscBox *b) { return b->top + b->h / 2; }

static bool box_equal(const DiscBox *a, const DiscBox *b) {
    return a->roff == b->roff && a->top == b->top && a->w == b->w && a->h == b->h;
}

static bool box_aligned(const DiscBox *a, const DiscBox *b) {
    return abs(a->top - b->top) <= 3 && abs(a->h - b->h) <= 4;
}

static int glyph_slot_for(const DiscRecord *rec, const DiscBox *b) {
    if (!rec->has_glyph) return -1;
    if (rec->glyph_cy < b->top - 4 || rec->glyph_cy > b->top + b->h + 4) return -1;
    int tol = b->w / 4 < 5 ? 5 : b->w / 4;
    for (int k = 0; k < 3; k++) {
        if (abs(box_center_roff(b) - rec->glyph_cx[k]) <= tol) return k;
    }
    return -1;
}

void disc_record_solve(DiscRecord *rec) {
    int slot[3] = {-1, -1, -1};
    bool used[DISC_MAX_CANDS] = {false};

    /* 1. A click outcome is proof */
    for (int i = 0; i < rec->ncands; i++) {
        int id = rec->cands[i].click_id;
        if (id >= 0 && id < 3 && slot[id] < 0) {
            slot[id] = i;
            used[i] = true;
        }
    }
    /* 2. Position among the three glyphs seen in the title bar */
    for (int i = 0; i < rec->ncands; i++) {
        if (used[i] || rec->cands[i].src != DISC_SRC_HOVER) continue;
        int k = glyph_slot_for(rec, &rec->cands[i].box);
        if (k >= 0 && slot[k] < 0) {
            slot[k] = i;
            used[i] = true;
        }
    }
    /* 3. Structure: Close is red or hugs the corner; the others follow at an even pitch */
    if (slot[DISC_BTN_CLOSE] < 0) {
        int best = -1;
        for (int i = 0; i < rec->ncands; i++) {
            if (used[i] || rec->cands[i].src != DISC_SRC_HOVER) continue;
            const DiscCand *c = &rec->cands[i];
            if (c->red) {
                best = i;
                break;
            }
            if (c->box.roff <= 28 && c->box.top <= 28 &&
                (best < 0 || c->box.roff < rec->cands[best].box.roff)) {
                best = i;
            }
        }
        if (best >= 0) {
            slot[DISC_BTN_CLOSE] = best;
            used[best] = true;
        }
    }
    int pitch1 = 0;
    if (slot[DISC_BTN_CLOSE] >= 0 && slot[DISC_BTN_MAX] < 0) {
        const DiscBox *cl = &rec->cands[slot[DISC_BTN_CLOSE]].box;
        int best = -1, best_p = 0;
        for (int i = 0; i < rec->ncands; i++) {
            if (used[i] || rec->cands[i].src != DISC_SRC_HOVER) continue;
            const DiscBox *b = &rec->cands[i].box;
            int p = box_center_roff(b) - box_center_roff(cl);
            if (p < 20 || p > 64 || !box_aligned(b, cl)) continue;
            if (best < 0 || p < best_p) {
                best = i;
                best_p = p;
            }
        }
        if (best >= 0) {
            slot[DISC_BTN_MAX] = best;
            used[best] = true;
        }
    }
    if (slot[DISC_BTN_CLOSE] >= 0 && slot[DISC_BTN_MAX] >= 0) {
        pitch1 = box_center_roff(&rec->cands[slot[DISC_BTN_MAX]].box) -
                 box_center_roff(&rec->cands[slot[DISC_BTN_CLOSE]].box);
    }
    if (slot[DISC_BTN_MAX] >= 0 && slot[DISC_BTN_MIN] < 0) {
        const DiscBox *mx = &rec->cands[slot[DISC_BTN_MAX]].box;
        int best = -1, best_p = 0;
        for (int i = 0; i < rec->ncands; i++) {
            if (used[i] || rec->cands[i].src != DISC_SRC_HOVER) continue;
            const DiscBox *b = &rec->cands[i].box;
            int p = box_center_roff(b) - box_center_roff(mx);
            if (p < 20 || p > 64 || !box_aligned(b, mx)) continue;
            if (pitch1 > 0 && abs(p - pitch1) > 5) continue;
            if (best < 0 || p < best_p) {
                best = i;
                best_p = p;
            }
        }
        if (best >= 0) {
            slot[DISC_BTN_MIN] = best;
            used[best] = true;
        }
    }

    bool all_hover = true;
    for (int k = 0; k < 3; k++) {
        if (slot[k] >= 0) {
            rec->btn[k] = rec->cands[slot[k]].box;
            rec->btn_src[k] = rec->cands[slot[k]].src;
            rec->btn_clicked[k] = (rec->cands[slot[k]].click_id == k);
        } else {
            memset(&rec->btn[k], 0, sizeof(rec->btn[k]));
            rec->btn_src[k] = DISC_SRC_NONE;
            rec->btn_clicked[k] = false;
        }
        if (rec->btn_src[k] != DISC_SRC_HOVER) all_hover = false;
    }
    rec->max_known = (slot[DISC_BTN_MAX] >= 0);

    const DiscBox *mn = &rec->btn[DISC_BTN_MIN];
    const DiscBox *mx = &rec->btn[DISC_BTN_MAX];
    const DiscBox *cl = &rec->btn[DISC_BTN_CLOSE];
    rec->complete = all_hover && box_aligned(mn, mx) && box_aligned(mx, cl) &&
                    mx->roff >= cl->roff + cl->w - 1 &&
                    mn->roff >= mx->roff + mx->w - 1;
}

static void remove_cand(DiscRecord *rec, int idx) {
    for (int i = idx; i + 1 < rec->ncands; i++) rec->cands[i] = rec->cands[i + 1];
    rec->ncands--;
}

static DiscCand *append_cand(DiscRecord *rec) {
    if (rec->ncands >= DISC_MAX_CANDS) {
        /* Evict the left-most candidate that no click vouched for */
        int ev = -1;
        for (int i = 0; i < rec->ncands; i++) {
            if (rec->cands[i].click_id >= 0) continue;
            if (ev < 0 || rec->cands[i].box.roff > rec->cands[ev].box.roff) ev = i;
        }
        if (ev < 0) ev = rec->ncands - 1;
        remove_cand(rec, ev);
    }
    DiscCand *c = &rec->cands[rec->ncands++];
    memset(c, 0, sizeof(*c));
    c->click_id = -1;
    return c;
}

bool disc_record_add_box(DiscRecord *rec, DiscBox box, bool red) {
    if (box.w <= 0 || box.h <= 0 || box.roff < 0 || box.top < 0) return false;
    for (int i = 0; i < rec->ncands; i++) {
        DiscCand *c = &rec->cands[i];
        if (abs(box_center_roff(&c->box) - box_center_roff(&box)) > 8 ||
            abs(box_center_top(&c->box) - box_center_top(&box)) > 8) {
            continue;
        }
        bool changed = false;
        if (c->src == DISC_SRC_POINT) {
            c->box = box;
            c->src = DISC_SRC_HOVER;
            c->shrink_votes = 0;
            changed = true;
        } else if (abs(c->box.roff - box.roff) <= 1 && abs(c->box.top - box.top) <= 1 &&
                   abs(c->box.w - box.w) <= 1 && abs(c->box.h - box.h) <= 1) {
            c->shrink_votes = 0;
        } else if (box.w * box.h >= c->box.w * c->box.h) {
            c->box = box; /* a hover fade-in grows the box until it is complete */
            c->shrink_votes = 0;
            changed = true;
        } else if (++c->shrink_votes >= 3) {
            c->box = box;
            c->shrink_votes = 0;
            changed = true;
        }
        if (red && !c->red) {
            c->red = true;
            changed = true;
        }
        if (changed) {
            rec->dirty = true;
            disc_record_solve(rec);
        }
        return changed;
    }
    DiscCand *c = append_cand(rec);
    c->box = box;
    c->red = red;
    c->src = DISC_SRC_HOVER;
    rec->dirty = true;
    disc_record_solve(rec);
    return true;
}

bool disc_record_add_click(DiscRecord *rec, int pt_roff, int pt_top, int btn_id) {
    if (btn_id < 0 || btn_id > 2) return false;
    if (btn_id == DISC_BTN_MAX) rec->max_fail = 0;

    int hit = -1;
    for (int i = 0; i < rec->ncands; i++) {
        const DiscBox *b = &rec->cands[i].box;
        if (pt_roff > b->roff && pt_roff <= b->roff + b->w &&
            pt_top >= b->top && pt_top < b->top + b->h) {
            hit = i;
            break;
        }
    }
    if (hit >= 0 && rec->cands[hit].click_id == btn_id) return false;

    for (int i = 0; i < rec->ncands; i++) {
        if (rec->cands[i].click_id == btn_id) rec->cands[i].click_id = -1;
    }
    if (hit >= 0) {
        rec->cands[hit].click_id = btn_id;
    } else {
        DiscBox nb;
        int pitch = rec->has_glyph ? rec->glyph_cx[DISC_BTN_MAX] - rec->glyph_cx[DISC_BTN_CLOSE] : 0;
        int k = -1;
        if (rec->has_glyph) {
            for (int g = 0; g < 3; g++) {
                if (abs(pt_roff - rec->glyph_cx[g]) <= pitch / 2) k = g;
            }
        }
        if (k >= 0) {
            int s = clamp_int(pitch, 20, 46);
            nb.w = s;
            nb.h = s < 40 ? s : 40;
            nb.roff = rec->glyph_cx[k] - s / 2;
            nb.top = rec->glyph_cy - nb.h / 2;
        } else {
            nb.w = 24;
            nb.h = 24;
            nb.roff = pt_roff - 12;
            nb.top = pt_top - 12;
        }
        if (nb.roff < 0) nb.roff = 0;
        if (nb.top < 0) nb.top = 0;
        DiscCand *c = append_cand(rec);
        c->box = nb;
        c->src = DISC_SRC_POINT;
        c->click_id = btn_id;
    }
    rec->dirty = true;
    disc_record_solve(rec);
    return true;
}

bool disc_record_set_glyphs(DiscRecord *rec, const int cx[3], int cy) {
    if (rec->has_glyph) {
        bool same = abs(rec->glyph_cy - cy) <= 3;
        for (int k = 0; k < 3; k++) {
            if (abs(rec->glyph_cx[k] - cx[k]) > 3) same = false;
        }
        if (same) {
            rec->glyph_votes = 0;
            return false;
        }
        if (++rec->glyph_votes < 2) return false;
    }
    for (int k = 0; k < 3; k++) rec->glyph_cx[k] = cx[k];
    rec->glyph_cy = cy;
    rec->has_glyph = true;
    rec->glyph_votes = 0;
    rec->dirty = true;
    disc_record_solve(rec);
    return true;
}

void disc_record_max_miss(DiscRecord *rec) {
    if (!rec->max_known) return;
    if (++rec->max_fail < 2) return;
    rec->max_fail = 0;
    for (int i = 0; i < rec->ncands; i++) {
        if (box_equal(&rec->cands[i].box, &rec->btn[DISC_BTN_MAX])) {
            remove_cand(rec, i);
            break;
        }
    }
    rec->dirty = true;
    disc_record_solve(rec);
}

#ifndef DISCOVER_PURE_ONLY

/* ======================================================================================
 * Store
 * ====================================================================================== */

typedef struct {
    Window win;
    char cls[64];
    bool maximized;
    bool focused;
    Rect frame;
    Rect client;
    Rect band; /* root coordinates */

    uint32_t *base;
    uint64_t base_at;
    struct {
        uint32_t *img;
        int px;
        int py;
    } pend[MAX_PENDING];
    int npend;

    bool in_band;
    int lx;
    int ly;
    int samples_here;
    uint64_t dwell_at;
    uint64_t post_at;
    uint64_t out_since; /* pointer seen outside the band since then (0 = not yet) */
    uint64_t last_capture_at;
} Track;

typedef struct {
    bool armed;
    bool watching;
    Window win;
    char cls[64];
    bool was_max;
    bool in_max_box;
    int pt_roff;
    int pt_top;
    int press_x;
    int press_y;
    uint64_t deadline;
    uint64_t next_poll;
    uint64_t last_press_at;
} ClickWatch;

static struct {
    Display *dpy;
    Window root;
    const X11Atoms *atoms;
    int scale;
    bool debug;
    bool enabled;

    DiscRecord recs[DISC_MAX_RECORDS];
    char path[512];
    struct timespec mtime;
    unsigned version;
    uint64_t save_at;

    Track t;
    ClickWatch cw;
    uint64_t verify_fail_at;
    int verify_fails;
    char verify_cls[64];
    Window retry_win; /* overlay waiting for the window to paint its title bar */
    int retry_left;
    uint64_t retry_at;
} G;

static void track_drop_images(Track *t);

static uint64_t disc_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

const char *discover_store_path(void) {
    if (!G.path[0]) {
        const char *ov = getenv("WIN11_SNAP_LEARNED");
        const char *state = getenv("XDG_STATE_HOME");
        const char *home = getenv("HOME");
        if (ov && ov[0]) {
            snprintf(G.path, sizeof(G.path), "%s", ov);
        } else if (state && state[0]) {
            snprintf(G.path, sizeof(G.path), "%s/win11-snap/learned.conf", state);
        } else if (home) {
            snprintf(G.path, sizeof(G.path), "%s/.local/state/win11-snap/learned.conf", home);
        }
    }
    return G.path;
}

static DiscRecord *find_rec(DiscRecord *recs, const char *cls, bool maximized) {
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        if (recs[i].in_use && recs[i].maximized == maximized && strcmp(recs[i].wm_class, cls) == 0) {
            return &recs[i];
        }
    }
    return NULL;
}

static DiscRecord *get_rec(DiscRecord *recs, const char *cls, bool maximized) {
    DiscRecord *r = find_rec(recs, cls, maximized);
    if (r || !cls[0]) return r;
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        if (!recs[i].in_use) {
            memset(&recs[i], 0, sizeof(recs[i]));
            recs[i].in_use = true;
            recs[i].maximized = maximized;
            snprintf(recs[i].wm_class, sizeof(recs[i].wm_class), "%s", cls);
            return &recs[i];
        }
    }
    return NULL;
}

static bool rec_has_content(const DiscRecord *r) { return r->ncands > 0 || r->has_glyph; }

static bool load_file(const char *path, DiscRecord *recs, int scale) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;
    char line[256];
    DiscRecord *cur = NULL;
    bool scale_ok = true;
    while (fgets(line, sizeof(line), fp)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        size_t len = strlen(s);
        while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ')) s[--len] = '\0';
        if (!s[0] || s[0] == '#') continue;
        if (s[0] == '[') {
            cur = NULL;
            char *end = strrchr(s, ']');
            char *bar = strrchr(s, '|');
            if (!end || !bar || bar > end || !scale_ok) continue;
            *end = '\0';
            *bar = '\0';
            cur = get_rec(recs, s + 1, strcmp(bar + 1, "max") == 0);
            continue;
        }
        int a[7];
        if (sscanf(s, "scale = %d", &a[0]) == 1) {
            scale_ok = (a[0] == scale);
        } else if (cur && sscanf(s, "glyph = %d,%d,%d,%d", &a[0], &a[1], &a[2], &a[3]) == 4) {
            cur->glyph_cx[DISC_BTN_MIN] = a[0];
            cur->glyph_cx[DISC_BTN_MAX] = a[1];
            cur->glyph_cx[DISC_BTN_CLOSE] = a[2];
            cur->glyph_cy = a[3];
            cur->has_glyph = true;
        } else if (cur && cur->ncands < DISC_MAX_CANDS &&
                   sscanf(s, "box = %d,%d,%d,%d,%d,%d,%d",
                          &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6]) == 7 &&
                   a[0] >= 0 && a[1] >= 0 && a[2] > 0 && a[2] <= 120 && a[3] > 0 && a[3] <= 120) {
            DiscCand *c = &cur->cands[cur->ncands++];
            memset(c, 0, sizeof(*c));
            c->box = (DiscBox){a[0], a[1], a[2], a[3]};
            c->red = a[4] != 0;
            c->click_id = (a[5] >= 0 && a[5] <= 2) ? a[5] : -1;
            c->src = (a[6] == DISC_SRC_HOVER) ? DISC_SRC_HOVER : DISC_SRC_POINT;
        }
    }
    fclose(fp);
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        if (recs[i].in_use) disc_record_solve(&recs[i]);
    }
    return true;
}

static void mkdir_parents(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static void remember_mtime(void) {
    struct stat st;
    if (stat(discover_store_path(), &st) == 0) {
        G.mtime = st.st_mtim;
    } else {
        memset(&G.mtime, 0, sizeof(G.mtime));
    }
}

void discover_flush(void) {
    const char *path = discover_store_path();
    G.save_at = 0;
    if (!path[0]) return;

    /* Merge with what another process (a --probe-window run) may have written meanwhile */
    static DiscRecord disk[DISC_MAX_RECORDS];
    memset(disk, 0, sizeof(disk));
    if (load_file(path, disk, G.scale)) {
        for (int i = 0; i < DISC_MAX_RECORDS; i++) {
            if (!disk[i].in_use) continue;
            DiscRecord *mine = find_rec(G.recs, disk[i].wm_class, disk[i].maximized);
            if (!mine) {
                mine = get_rec(G.recs, disk[i].wm_class, disk[i].maximized);
                if (mine) *mine = disk[i];
            } else if (!mine->dirty) {
                *mine = disk[i];
            }
        }
    }

    mkdir_parents(path);
    char tmp[540];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) {
        if (G.debug) fprintf(stderr, "[discover] cannot write %s: %s\n", tmp, strerror(errno));
        return;
    }
    fprintf(fp, "# win11-snapd: caption-button geometry measured per WM_CLASS and state.\n"
                "# Generated file. Deleting it (or `win11-snapd --forget-learned`) makes the daemon measure again.\n"
                "# box = right_offset,top_offset,width,height,red,click_id,source\n"
                "scale = %d\n", G.scale);
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        DiscRecord *r = &G.recs[i];
        if (!r->in_use) continue;
        r->dirty = false;
        if (!rec_has_content(r)) {
            r->in_use = false; /* tombstone of an invalidated record */
            continue;
        }
        fprintf(fp, "\n[%s|%s]\n", r->wm_class, r->maximized ? "max" : "normal");
        if (r->has_glyph) {
            fprintf(fp, "glyph = %d,%d,%d,%d\n", r->glyph_cx[DISC_BTN_MIN], r->glyph_cx[DISC_BTN_MAX],
                    r->glyph_cx[DISC_BTN_CLOSE], r->glyph_cy);
        }
        for (int c = 0; c < r->ncands; c++) {
            const DiscCand *cd = &r->cands[c];
            fprintf(fp, "box = %d,%d,%d,%d,%d,%d,%d\n", cd->box.roff, cd->box.top, cd->box.w, cd->box.h,
                    cd->red ? 1 : 0, cd->click_id, cd->src);
        }
    }
    fclose(fp);
    if (rename(tmp, path) != 0 && G.debug) {
        fprintf(stderr, "[discover] cannot replace %s: %s\n", path, strerror(errno));
    }
    remember_mtime();
}

static void mark_changed(void) {
    G.version++;
    if (G.save_at == 0) G.save_at = disc_now() + 1500;
}

void discover_init(Display *dpy, Window root, const X11Atoms *atoms, int dpi_scale, bool debug) {
    memset(&G.t, 0, sizeof(G.t));
    memset(&G.cw, 0, sizeof(G.cw));
    memset(G.recs, 0, sizeof(G.recs));
    G.dpy = dpy;
    G.root = root;
    G.atoms = atoms;
    G.scale = dpi_scale < 1 ? 1 : dpi_scale;
    G.debug = debug;
    G.enabled = true;
    G.save_at = 0;
    load_file(discover_store_path(), G.recs, G.scale);
    remember_mtime();
    G.version++;
}

void discover_shutdown(void) {
    if (G.save_at) discover_flush();
    track_drop_images(&G.t);
}

void discover_set_enabled(bool enabled) {
    if (G.enabled != enabled) G.version++;
    G.enabled = enabled;
}

bool discover_is_enabled(void) { return G.enabled; }
unsigned discover_version(void) { return G.version; }

const DiscRecord *discover_lookup(const char *wm_class, bool maximized) {
    if (!G.enabled || !wm_class || !wm_class[0]) return NULL;
    const DiscRecord *r = find_rec(G.recs, wm_class, maximized);
    return (r && rec_has_content(r)) ? r : NULL;
}

void discover_invalidate(const char *wm_class, bool maximized) {
    DiscRecord *r = find_rec(G.recs, wm_class, maximized);
    if (!r) return;
    r->ncands = 0;
    r->has_glyph = false;
    r->max_fail = 0;
    r->dirty = true;
    disc_record_solve(r);
    mark_changed();
}

int discover_forget(const char *wm_class) {
    int n = 0;
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        DiscRecord *r = &G.recs[i];
        if (!r->in_use || !rec_has_content(r)) continue;
        if (wm_class && strcmp(r->wm_class, wm_class) != 0) continue;
        r->ncands = 0;
        r->has_glyph = false;
        r->dirty = true;
        disc_record_solve(r);
        n++;
    }
    if (n > 0) {
        G.version++;
        discover_flush();
    }
    return n;
}

void discover_reload_if_changed(void) {
    struct stat st;
    const char *path = discover_store_path();
    if (!path[0] || stat(path, &st) != 0) return;
    if (st.st_mtim.tv_sec == G.mtime.tv_sec && st.st_mtim.tv_nsec == G.mtime.tv_nsec) return;
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        if (G.recs[i].in_use && G.recs[i].dirty) {
            discover_flush(); /* merges both sides */
            G.version++;
            return;
        }
    }
    memset(G.recs, 0, sizeof(G.recs));
    load_file(path, G.recs, G.scale);
    remember_mtime();
    G.version++;
    if (G.debug) fprintf(stderr, "[discover] reloaded %s\n", path);
}

static const char *btn_name(int k) {
    return k == DISC_BTN_MIN ? "min" : (k == DISC_BTN_MAX ? "max" : "close");
}

static const char *src_name(const DiscRecord *r, int k) {
    if (r->btn_src[k] == DISC_SRC_NONE) return "-";
    if (r->btn_src[k] == DISC_SRC_HOVER) return r->btn_clicked[k] ? "hover+click" : "hover";
    return "click";
}

void discover_dump(FILE *fp) {
    int n = 0;
    for (int i = 0; i < DISC_MAX_RECORDS; i++) {
        const DiscRecord *r = &G.recs[i];
        if (!r->in_use || !rec_has_content(r)) continue;
        n++;
        fprintf(fp, "%s [%s]%s%s\n", r->wm_class, r->maximized ? "maximized" : "normal",
                r->complete ? "  complete" : "", r->max_known ? "  max-known" : "");
        for (int k = 0; k < 3; k++) {
            if (r->btn_src[k] == DISC_SRC_NONE) {
                fprintf(fp, "    %-5s  not measured\n", btn_name(k));
            } else {
                fprintf(fp, "    %-5s  %dx%d  right=%d top=%d  (%s)\n", btn_name(k),
                        r->btn[k].w, r->btn[k].h, r->btn[k].roff, r->btn[k].top, src_name(r, k));
            }
        }
        if (r->has_glyph) {
            fprintf(fp, "    glyph centres from the right: %d / %d / %d, y=%d\n",
                    r->glyph_cx[DISC_BTN_MIN], r->glyph_cx[DISC_BTN_MAX],
                    r->glyph_cx[DISC_BTN_CLOSE], r->glyph_cy);
        }
    }
    if (n == 0) fprintf(fp, "(nothing measured yet: %s)\n", discover_store_path());
}

/* ======================================================================================
 * Live measurement
 * ====================================================================================== */

static uint32_t *capture(Window win, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return NULL;
    x11_take_last_error();
    XImage *im = XGetImage(G.dpy, win, x, y, (unsigned int)w, (unsigned int)h, AllPlanes, ZPixmap);
    if (!im || x11_take_last_error() != 0) {
        if (im) XDestroyImage(im);
        return NULL;
    }
    uint32_t *buf = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (buf) {
        for (int yy = 0; yy < h; yy++) {
            for (int xx = 0; xx < w; xx++) {
                buf[yy * w + xx] = (uint32_t)XGetPixel(im, xx, yy);
            }
        }
    }
    XDestroyImage(im);
    return buf;
}

static void band_for(const WindowInfo *info, Rect *band) {
    int bw = DISC_BAND_W;
    if (bw > info->frame_rect.w - 40) bw = info->frame_rect.w - 40;
    int bh = DISC_BAND_H;
    if (bh > info->frame_rect.h) bh = info->frame_rect.h;
    *band = (Rect){info->frame_rect.x + info->frame_rect.w - bw, info->frame_rect.y, bw, bh};
}

static void track_drop_images(Track *t) {
    free(t->base);
    t->base = NULL;
    for (int i = 0; i < t->npend; i++) free(t->pend[i].img);
    t->npend = 0;
}

static void track_reset(Track *t, Window win) {
    track_drop_images(t);
    memset(t, 0, sizeof(*t));
    t->win = win;
}

static uint32_t *capture_band(const Track *t) {
    return capture(t->win, t->band.x - t->client.x, t->band.y - t->client.y, t->band.w, t->band.h);
}

static void process_sample(Track *t, const uint32_t *cur, int px, int py) {
    Rect r;
    bool red = false;
    if (!t->base || !disc_measure_hover(t->base, cur, t->band.w, t->band.h, px, py, &r, &red)) {
        if (G.debug) {
            fprintf(stderr, "[discover] '%s': no highlight under the pointer at band (%d,%d)\n", t->cls, px, py);
        }
        return;
    }
    DiscRecord *rec = get_rec(G.recs, t->cls, t->maximized);
    if (!rec) return;
    DiscBox box = {t->band.w - (r.x + r.w), r.y, r.w, r.h};
    if (disc_record_add_box(rec, box, red)) {
        mark_changed();
        if (G.debug) {
            fprintf(stderr, "[discover] '%s' %s: hover box %dx%d right=%d top=%d%s -> %s%s\n",
                    t->cls, t->maximized ? "max" : "normal", box.w, box.h, box.roff, box.top,
                    red ? " (red)" : "", rec->complete ? "complete" : "partial",
                    rec->max_known ? ", max known" : "");
        }
    }
}

static void capture_base(Track *t, uint64_t now) {
    uint32_t *buf = capture_band(t);
    t->last_capture_at = now;
    if (!buf) return;
    free(t->base);
    t->base = buf;
    t->base_at = now;

    int cx[3], cy = 0;
    if (disc_detect_glyphs(buf, t->band.w, t->band.h, cx, &cy)) {
        DiscRecord *rec = get_rec(G.recs, t->cls, t->maximized);
        int roff[3] = {t->band.w - cx[0], t->band.w - cx[1], t->band.w - cx[2]};
        if (rec && disc_record_set_glyphs(rec, roff, cy)) {
            mark_changed();
            if (G.debug) {
                fprintf(stderr, "[discover] '%s' %s: glyphs at right=%d/%d/%d y=%d\n", t->cls,
                        t->maximized ? "max" : "normal", roff[0], roff[1], roff[2], cy);
            }
        }
    }
    for (int i = 0; i < t->npend; i++) {
        process_sample(t, t->pend[i].img, t->pend[i].px, t->pend[i].py);
        free(t->pend[i].img);
    }
    t->npend = 0;
}

static void pointer_away(Track *t, uint64_t now) {
    if (t->win == None) return;
    t->in_band = false;
    t->dwell_at = 0;
    if (t->out_since == 0) {
        t->out_since = now;
        if (t->npend > 0) t->post_at = now + POST_BASE_MS;
    }
}

void discover_pointer(const WindowInfo *info, bool focused, int px, int py, uint64_t now) {
    Track *t = &G.t;
    if (!G.enabled || !G.dpy) return;
    if (!info || !info->valid || !info->needs_discovery) {
        pointer_away(t, now);
        return;
    }
    if (t->win != info->win) track_reset(t, info->win);

    bool geom_changed = t->maximized != info->is_maximized || t->focused != focused ||
                        t->frame.w != info->frame_rect.w || t->frame.h != info->frame_rect.h ||
                        t->client.w != info->client_rect.w || t->client.h != info->client_rect.h;
    if (geom_changed) track_drop_images(t);
    snprintf(t->cls, sizeof(t->cls), "%s", info->wm_class);
    t->maximized = info->is_maximized;
    t->focused = focused;
    t->frame = info->frame_rect;
    t->client = info->client_rect;
    band_for(info, &t->band);

    if (rect_contains(t->band, px, py)) {
        if (!t->in_band || abs(px - t->lx) > 2 || abs(py - t->ly) > 2) {
            t->lx = px;
            t->ly = py;
            t->samples_here = 0;
            t->dwell_at = now + DWELL_MS;
        }
        t->in_band = true;
        t->post_at = 0;
        t->out_since = 0;
        return;
    }

    /* A no-hover baseline is only trusted once the pointer has been seen away from the band for
     * a moment: the app needs time to repaint the button it was highlighting. */
    t->in_band = false;
    t->dwell_at = 0;
    if (t->out_since == 0) {
        t->out_since = now;
        t->post_at = now + POST_BASE_MS;
        return;
    }
    Rect guard = {t->band.x - 10, t->band.y, t->band.w + 10, t->band.h + 10};
    bool stale = !t->base || now - t->base_at >= BASE_REFRESH_MS;
    if (stale && !rect_contains(guard, px, py) && now - t->out_since >= POST_BASE_MS &&
        now - t->last_capture_at >= CAPTURE_THROTTLE_MS) {
        capture_base(t, now);
        t->post_at = 0;
    }
}

static bool read_states(Window win, bool *out_max, bool *out_hidden) {
    Atom type = None;
    int fmt = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    *out_max = false;
    *out_hidden = false;
    x11_take_last_error();
    if (XGetWindowProperty(G.dpy, win, G.atoms->net_wm_state, 0, 32, False, XA_ATOM,
                           &type, &fmt, &n, &after, &data) != Success || x11_take_last_error() != 0) {
        if (data) XFree(data);
        return false;
    }
    Atom *st = (Atom *)data;
    for (unsigned long i = 0; i < n; i++) {
        if (st[i] == G.atoms->net_wm_state_maximized_horz || st[i] == G.atoms->net_wm_state_maximized_vert) {
            *out_max = true;
        }
        if (st[i] == G.atoms->net_wm_state_hidden) *out_hidden = true;
    }
    if (data) XFree(data);
    return true;
}

void discover_button_press(const WindowInfo *info, bool on_overlay, int px, int py, uint64_t now) {
    ClickWatch *cw = &G.cw;
    bool dbl = (cw->last_press_at > 0 && now - cw->last_press_at < 500);
    cw->last_press_at = now;
    cw->armed = false;
    cw->watching = false;
    G.t.dwell_at = 0;
    /* A double click anywhere on a title bar toggles Maximize: it proves nothing about a button */
    if (!G.enabled || !G.dpy || dbl || on_overlay || !info || !info->valid) return;
    if (info->kind == WIN_KIND_SSD || info->has_win11_max_button_prop) return;

    int rel_r = info->frame_rect.x + info->frame_rect.w - px;
    int rel_t = py - info->frame_rect.y;
    if (rel_r <= 0 || rel_r > DISC_BAND_W || rel_t < 0 || rel_t >= DISC_BAND_H) return;

    cw->armed = true;
    cw->win = info->win;
    snprintf(cw->cls, sizeof(cw->cls), "%s", info->wm_class);
    cw->was_max = info->is_maximized;
    cw->in_max_box = info->has_learned_geom && rect_contains(info->max_btn_rect, px, py);
    cw->pt_roff = rel_r;
    cw->pt_top = rel_t;
    cw->press_x = px;
    cw->press_y = py;
}

void discover_button_release(int px, int py, uint64_t now) {
    ClickWatch *cw = &G.cw;
    if (!cw->armed) return;
    cw->armed = false;
    if (abs(px - cw->press_x) > 4 || abs(py - cw->press_y) > 4) return; /* a drag, not a click */
    cw->watching = true;
    cw->deadline = now + CLICK_WATCH_MS;
    cw->next_poll = now + 60;
}

static void click_poll(uint64_t now) {
    ClickWatch *cw = &G.cw;
    cw->next_poll = now + 80;

    int outcome = -1;
    XWindowAttributes wa;
    bool is_max = false, hidden = false;
    x11_take_last_error();
    if (!XGetWindowAttributes(G.dpy, cw->win, &wa) || x11_take_last_error() != 0) {
        outcome = DISC_BTN_CLOSE;
    } else if (read_states(cw->win, &is_max, &hidden)) {
        if (hidden) outcome = DISC_BTN_MIN;
        else if (is_max != cw->was_max) outcome = DISC_BTN_MAX;
        else if (wa.map_state == IsUnmapped) outcome = DISC_BTN_CLOSE;
    } else if (wa.map_state == IsUnmapped) {
        outcome = DISC_BTN_CLOSE;
    }

    if (outcome >= 0) {
        cw->watching = false;
        DiscRecord *rec = get_rec(G.recs, cw->cls, cw->was_max);
        if (rec && disc_record_add_click(rec, cw->pt_roff, cw->pt_top, outcome)) {
            mark_changed();
            if (G.debug) {
                fprintf(stderr, "[discover] '%s' %s: click at right=%d top=%d was %s\n", cw->cls,
                        cw->was_max ? "max" : "normal", cw->pt_roff, cw->pt_top, btn_name(outcome));
            }
        }
    } else if (now >= cw->deadline) {
        cw->watching = false;
        if (cw->in_max_box) {
            DiscRecord *rec = find_rec(G.recs, cw->cls, cw->was_max);
            if (rec) {
                bool was_known = rec->max_known;
                disc_record_max_miss(rec);
                if (rec->dirty) mark_changed();
                if (G.debug && was_known && !rec->max_known) {
                    fprintf(stderr, "[discover] '%s': clicks on the learned Maximize box did nothing; forgetting it\n",
                            cw->cls);
                }
            }
        }
    }
}

void discover_tick(uint64_t now) {
    Track *t = &G.t;
    if (!G.dpy) return;

    if (t->win != None && t->dwell_at && now >= t->dwell_at) {
        t->dwell_at = 0;
        int qx = 0, qy = 0;
        unsigned int mask = 0;
        bool steady = x11_query_pointer(G.dpy, G.root, &qx, &qy, &mask, NULL) &&
                      (mask & (Button1Mask | Button2Mask | Button3Mask)) == 0 &&
                      abs(qx - t->lx) <= 2 && abs(qy - t->ly) <= 2;
        if (steady) {
            uint32_t *cur = capture_band(t);
            if (!cur) {
                if (G.debug) fprintf(stderr, "[discover] '%s': cannot read the window image\n", t->cls);
                track_reset(t, None);
            } else if (t->base && now - t->base_at <= BASE_MAX_AGE_MS) {
                process_sample(t, cur, t->lx - t->band.x, t->ly - t->band.y);
                free(cur);
            } else {
                /* No baseline yet: keep the sample until the pointer leaves the band */
                if (t->npend >= MAX_PENDING) {
                    free(t->pend[0].img);
                    for (int i = 1; i < t->npend; i++) t->pend[i - 1] = t->pend[i];
                    t->npend--;
                }
                t->pend[t->npend].img = cur;
                t->pend[t->npend].px = t->lx - t->band.x;
                t->pend[t->npend].py = t->ly - t->band.y;
                t->npend++;
                if (G.debug) fprintf(stderr, "[discover] '%s': sample kept until a baseline exists\n", t->cls);
            }
            if (t->win != None && ++t->samples_here < 2) t->dwell_at = now + DWELL_REPEAT_MS;
        }
    }

    if (t->win != None && t->post_at && now >= t->post_at) {
        t->post_at = 0;
        int qx = 0, qy = 0;
        unsigned int mask = 0;
        Rect guard = {t->band.x - 10, t->band.y, t->band.w + 10, t->band.h + 10};
        if (x11_query_pointer(G.dpy, G.root, &qx, &qy, &mask, NULL) && !rect_contains(guard, qx, qy) &&
            (t->npend > 0 || !t->base || now - t->base_at >= BASE_REFRESH_MS)) {
            capture_base(t, now);
        }
    }

    if (G.cw.watching && now >= G.cw.next_poll) click_poll(now);
    if (G.retry_at && now >= G.retry_at) {
        G.retry_at = 0;
        G.version++; /* makes the daemon run its overlay sync again */
    }
    if (G.save_at && now >= G.save_at) discover_flush();
}

int discover_poll_timeout(uint64_t now) {
    uint64_t next = 0;
    const Track *t = &G.t;
    if (t->win != None && t->dwell_at) next = t->dwell_at;
    if (t->win != None && t->post_at && (next == 0 || t->post_at < next)) next = t->post_at;
    if (G.cw.watching && (next == 0 || G.cw.next_poll < next)) next = G.cw.next_poll;
    if (G.save_at && (next == 0 || G.save_at < next)) next = G.save_at;
    if (G.retry_at && (next == 0 || G.retry_at < next)) next = G.retry_at;
    if (next == 0) return -1;
    return next > now ? (int)(next - now) : 0;
}

static void verify_retry_later(Window win, uint64_t now) {
    if (G.retry_win != win) {
        G.retry_win = win;
        G.retry_left = 10;
        G.retry_at = 0;
    }
    if (G.retry_left > 0 && G.retry_at == 0) {
        G.retry_left--;
        G.retry_at = now + 500;
    }
}

bool discover_verify_overlay(const WindowInfo *info) {
    const DiscRecord *rc = discover_lookup(info->wm_class, info->is_maximized);
    if (!rc || !rc->complete) return false;
    if (!rc->has_glyph) return true;

    Rect band;
    band_for(info, &band);
    uint32_t *buf = capture(info->win, band.x - info->client_rect.x, band.y - info->client_rect.y,
                            band.w, band.h);
    if (!buf) return true;
    int cx[3], cy = 0;
    bool found = disc_detect_glyphs(buf, band.w, band.h, cx, &cy);
    free(buf);
    uint64_t now = disc_now();
    if (!found) {
        /* Title bar not painted yet (window just mapped): look again shortly */
        verify_retry_later(info->win, now);
        return false;
    }

    bool match = true;
    for (int k = 0; k < 3; k++) {
        if (abs((band.w - cx[k]) - rc->glyph_cx[k]) > 4) match = false;
    }
    if (match) {
        if (strcmp(G.verify_cls, info->wm_class) == 0) G.verify_fails = 0;
        if (G.retry_win == info->win) G.retry_at = 0;
        return true;
    }

    /* The buttons are not where they were measured. Only forget after it stays that way. */
    verify_retry_later(info->win, now);
    if (strcmp(G.verify_cls, info->wm_class) != 0 || G.verify_fails == 0) {
        snprintf(G.verify_cls, sizeof(G.verify_cls), "%s", info->wm_class);
        G.verify_fails = 0;
        G.verify_fail_at = now;
    }
    G.verify_fails++;
    if (G.verify_fails >= 3 && now - G.verify_fail_at >= 1500) {
        if (G.debug) {
            fprintf(stderr, "[discover] '%s' %s: buttons moved since they were measured; measuring again\n",
                    info->wm_class, info->is_maximized ? "max" : "normal");
        }
        G.verify_fails = 0;
        discover_invalidate(info->wm_class, info->is_maximized);
    }
    return false;
}

/* ======================================================================================
 * One-shot active calibration
 * ====================================================================================== */

static int find_overlay_children(Window win, Window *out, int max_out) {
    Window r = None, parent = None, *kids = NULL;
    unsigned int nk = 0;
    int n = 0;
    x11_take_last_error();
    if (!XQueryTree(G.dpy, win, &r, &parent, &kids, &nk) || x11_take_last_error() != 0) {
        if (kids) XFree(kids);
        return 0;
    }
    for (unsigned int i = 0; i < nk && n < max_out; i++) {
        Atom type = None;
        int fmt = 0;
        unsigned long ni = 0, after = 0;
        unsigned char *data = NULL;
        if (XGetWindowProperty(G.dpy, kids[i], G.atoms->win11_snap_overlay, 0, 1, False, AnyPropertyType,
                               &type, &fmt, &ni, &after, &data) == Success && data && ni > 0) {
            out[n++] = kids[i];
        }
        if (data) XFree(data);
    }
    if (kids) XFree(kids);
    x11_take_last_error();
    return n;
}

static void signal_running_daemon(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) return;
    char path[512], buf[64] = "";
    snprintf(path, sizeof(path), "%s/win11-snapd.pid", rt);
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    if (!fgets(buf, sizeof(buf), fp)) buf[0] = '\0';
    fclose(fp);
    long pid = atol(buf);
    if (pid <= 1 || pid == (long)getpid()) return;
    snprintf(path, sizeof(path), "/proc/%ld/comm", pid);
    fp = fopen(path, "r");
    if (!fp) return;
    if (!fgets(buf, sizeof(buf), fp)) buf[0] = '\0';
    fclose(fp);
    if (strncmp(buf, "win11-snapd", 11) == 0) kill((pid_t)pid, SIGUSR1);
}

int discover_probe_window(const AppConfig *cfg, Window win) {
    WindowInfo info;
    if (win == None || !x11_read_window_info(G.dpy, G.root, G.atoms, cfg, win, &info) || !info.valid) {
        fprintf(stderr, "Janela 0x%lx não é uma janela normal maximizável.\n", (unsigned long)win);
        return 1;
    }
    if (info.kind == WIN_KIND_SSD) {
        printf("'%s' usa a moldura do Muffin: a geometria já vem do tema, nada a medir.\n", info.wm_class);
        return 0;
    }
    if (info.has_win11_max_button_prop) {
        printf("'%s' declara _WIN11_MAX_BUTTON: nada a medir.\n", info.wm_class);
        return 0;
    }

    Rect band;
    band_for(&info, &band);
    int bx = band.x - info.client_rect.x;
    int by = band.y - info.client_rect.y;

    Window kids[8];
    int nk = find_overlay_children(win, kids, 8);
    int ox = 0, oy = 0;
    unsigned int mask = 0;
    x11_query_pointer(G.dpy, G.root, &ox, &oy, &mask, NULL);

    printf("Medindo '%s' (%s). O ponteiro vai se mover sozinho por alguns segundos...\n",
           info.wm_class, info.is_maximized ? "maximizada" : "normal");
    fflush(stdout);

    for (int i = 0; i < nk; i++) XUnmapWindow(G.dpy, kids[i]);
    int rest_y = info.frame_rect.y + (info.frame_rect.h / 2 < 300 ? info.frame_rect.h / 2 : 300);
    XWarpPointer(G.dpy, None, G.root, 0, 0, 0, 0, info.frame_rect.x + info.frame_rect.w / 2, rest_y);
    XSync(G.dpy, False);
    sleep_ms(500);

    DiscRecord nr;
    memset(&nr, 0, sizeof(nr));
    nr.in_use = true;
    nr.maximized = info.is_maximized;
    snprintf(nr.wm_class, sizeof(nr.wm_class), "%s", info.wm_class);

    uint32_t *base = capture(win, bx, by, band.w, band.h);
    int rows[5] = {16, 32, 46, 6, -1};
    if (base) {
        int cx[3], cy = 0;
        if (disc_detect_glyphs(base, band.w, band.h, cx, &cy)) {
            int roff[3] = {band.w - cx[0], band.w - cx[1], band.w - cx[2]};
            disc_record_set_glyphs(&nr, roff, cy);
            rows[0] = cy;
            rows[1] = cy <= 24 ? 32 : 16;
            rows[2] = 46;
            rows[3] = 6;
        }
        for (int ri = 0; ri < 4 && rows[ri] >= 0 && !nr.complete; ri++) {
            int row = rows[ri];
            if (row >= band.h - 1) continue;
            int px = band.w - 6;
            while (px > 8 && !nr.complete && nr.ncands < DISC_MAX_CANDS) {
                XWarpPointer(G.dpy, None, G.root, 0, 0, 0, 0, band.x + px, band.y + row);
                XSync(G.dpy, False);
                sleep_ms(230);
                uint32_t *cur = capture(win, bx, by, band.w, band.h);
                Rect r;
                bool red = false;
                if (cur && disc_measure_hover(base, cur, band.w, band.h, px, row, &r, &red)) {
                    DiscBox box = {band.w - (r.x + r.w), r.y, r.w, r.h};
                    disc_record_add_box(&nr, box, red);
                    /* Second look once a hover fade-in has finished: the larger box wins */
                    sleep_ms(150);
                    uint32_t *again = capture(win, bx, by, band.w, band.h);
                    Rect r2;
                    bool red2 = false;
                    if (again && disc_measure_hover(base, again, band.w, band.h, px, row, &r2, &red2)) {
                        DiscBox box2 = {band.w - (r2.x + r2.w), r2.y, r2.w, r2.h};
                        disc_record_add_box(&nr, box2, red2);
                        if (r2.x < r.x) r = r2;
                    }
                    free(again);
                    px = r.x - 5;
                } else {
                    px -= 10;
                }
                free(cur);
            }
        }
        free(base);
    }

    XWarpPointer(G.dpy, None, G.root, 0, 0, 0, 0, ox, oy);
    for (int i = 0; i < nk; i++) XMapRaised(G.dpy, kids[i]);
    XSync(G.dpy, False);

    if (nr.ncands == 0) {
        printf("Nenhum realce encontrado: a janela não reage ao ponteiro no canto superior direito\n"
               "(ou outra janela está por cima). Nada foi gravado.\n");
        return 2;
    }

    DiscRecord *dst = get_rec(G.recs, nr.wm_class, nr.maximized);
    if (!dst) {
        fprintf(stderr, "Memória de geometria cheia.\n");
        return 1;
    }
    *dst = nr;
    dst->dirty = true;
    disc_record_solve(dst);
    discover_flush();
    signal_running_daemon();

    for (int k = 0; k < 3; k++) {
        if (dst->btn_src[k] == DISC_SRC_NONE) {
            printf("  %-5s  não encontrado\n", btn_name(k));
        } else {
            printf("  %-5s  %dx%d  a %d px da direita e %d px do topo\n", btn_name(k),
                   dst->btn[k].w, dst->btn[k].h, dst->btn[k].roff, dst->btn[k].top);
        }
    }
    printf("%s Gravado em %s\n", dst->complete ? "Os três botões foram medidos." :
           "Medição parcial: o resto é aprendido com o uso.", discover_store_path());
    return dst->complete ? 0 : 3;
}

#endif /* DISCOVER_PURE_ONLY */
