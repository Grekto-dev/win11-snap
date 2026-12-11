#include "groups.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "x11_state.h"

#define GROUPS_MAX 32
#define GROUP_MEMBERS_MAX MAX_ZONES

typedef struct {
    uint32_t id;
    WorkArea wa;
    int n;
    Window win[GROUP_MEMBERS_MAX];
    Rect rect[GROUP_MEMBERS_MAX];
} SnapGroup;

static struct {
    Display *dpy;
    bool debug;
    char path[512];
    SnapGroup g[GROUPS_MAX];
    int ng;
    uint32_t next_id;
} S;

const char *groups_path(void) {
    return S.path;
}

static bool window_exists(Window w) {
    if (!S.dpy || w == None) return false;
    XWindowAttributes a;
    x11_take_last_error();
    Status ok = XGetWindowAttributes(S.dpy, w, &a);
    return ok && x11_take_last_error() == 0;
}

static void drop_group(int i) {
    memmove(&S.g[i], &S.g[i + 1], (size_t)(S.ng - i - 1) * sizeof(SnapGroup));
    S.ng--;
}

static void remove_member(SnapGroup *g, int k) {
    memmove(&g->win[k], &g->win[k + 1], (size_t)(g->n - k - 1) * sizeof(Window));
    memmove(&g->rect[k], &g->rect[k + 1], (size_t)(g->n - k - 1) * sizeof(Rect));
    g->n--;
}

/* Closed windows leave their groups; a group of one is no group */
static void prune(void) {
    for (int i = S.ng - 1; i >= 0; i--) {
        SnapGroup *g = &S.g[i];
        for (int k = g->n - 1; k >= 0; k--) {
            if (!window_exists(g->win[k])) remove_member(g, k);
        }
        if (g->n < 2) drop_group(i);
    }
}

static void save(void) {
    if (!S.path[0]) return;
    prune();
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", S.path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) {
        if (S.debug) fprintf(stderr, "[groups] cannot write %s: %s\n", tmp, strerror(errno));
        return;
    }
    fprintf(f, "# win11-snap groups v1\n");
    for (int i = 0; i < S.ng; i++) {
        const SnapGroup *g = &S.g[i];
        fprintf(f, "group %u %d %d %d %d\n", g->id, g->wa.x, g->wa.y, g->wa.w, g->wa.h);
        for (int k = 0; k < g->n; k++) {
            fprintf(f, "member 0x%lx %d %d %d %d\n", (unsigned long)g->win[k],
                    g->rect[k].x, g->rect[k].y, g->rect[k].w, g->rect[k].h);
        }
    }
    bool ok = fflush(f) == 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, S.path) != 0) {
        unlink(tmp);
        return;
    }
    if (S.debug) fprintf(stderr, "[groups] %d group(s) -> %s\n", S.ng, S.path);
}

static void load(void) {
    FILE *f = fopen(S.path, "r");
    if (!f) return;
    char line[256];
    SnapGroup *cur = NULL;
    while (fgets(line, sizeof(line), f)) {
        unsigned int id = 0;
        unsigned long xid = 0;
        int a, b, c, d;
        if (sscanf(line, "group %u %d %d %d %d", &id, &a, &b, &c, &d) == 5) {
            cur = NULL;
            if (S.ng < GROUPS_MAX && id != 0) {
                cur = &S.g[S.ng++];
                memset(cur, 0, sizeof(*cur));
                cur->id = id;
                cur->wa = (WorkArea){a, b, c, d};
                if (id >= S.next_id) S.next_id = id + 1;
            }
        } else if (cur && sscanf(line, "member %lx %d %d %d %d", &xid, &a, &b, &c, &d) == 5 &&
                   cur->n < GROUP_MEMBERS_MAX) {
            cur->win[cur->n] = (Window)xid;
            cur->rect[cur->n] = (Rect){a, b, c, d};
            cur->n++;
        }
    }
    fclose(f);
}

void groups_init(Display *dpy, bool debug) {
    memset(&S, 0, sizeof(S));
    S.dpy = dpy;
    S.debug = debug;
    S.next_id = 1;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) {
        snprintf(S.path, sizeof(S.path), "%s/win11-snap-groups", rt);
    } else {
        snprintf(S.path, sizeof(S.path), "/tmp/win11-snap-groups-%d", (int)getuid());
    }
    /* Groups survive a daemon restart as long as their windows do */
    load();
    save();
}

static SnapGroup *find(uint32_t id) {
    for (int i = 0; i < S.ng; i++) {
        if (S.g[i].id == id) return &S.g[i];
    }
    return NULL;
}

static bool take_out(Window win) {
    bool changed = false;
    for (int i = S.ng - 1; i >= 0; i--) {
        SnapGroup *g = &S.g[i];
        for (int k = g->n - 1; k >= 0; k--) {
            if (g->win[k] == win) {
                remove_member(g, k);
                changed = true;
            }
        }
        if (changed && g->n < 2) drop_group(i);
    }
    return changed;
}

void groups_forget_window(Window win) {
    if (win == None) return;
    if (take_out(win)) save();
}

uint32_t groups_create(WorkArea wa, Window first, Rect first_rect) {
    if (first == None) return 0;
    take_out(first);
    if (S.ng >= GROUPS_MAX) drop_group(0); /* oldest group goes */
    SnapGroup *g = &S.g[S.ng++];
    memset(g, 0, sizeof(*g));
    g->id = S.next_id++;
    if (S.next_id == 0) S.next_id = 1;
    g->wa = wa;
    g->win[0] = first;
    g->rect[0] = first_rect;
    g->n = 1;
    /* Not written yet: a group needs a second window (groups_add) */
    return g->id;
}

void groups_add(uint32_t id, Window win, Rect rect) {
    if (win == None) return;
    take_out(win);
    SnapGroup *g = find(id);
    if (!g || g->n >= GROUP_MEMBERS_MAX) return;
    g->win[g->n] = win;
    g->rect[g->n] = rect;
    g->n++;
    if (S.debug) fprintf(stderr, "[groups] group %u: added 0x%lx (%d windows)\n", id, (unsigned long)win, g->n);
    save();
}
