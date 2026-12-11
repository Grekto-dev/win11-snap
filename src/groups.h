#ifndef WIN11_SNAP_GROUPS_H
#define WIN11_SNAP_GROUPS_H

/*
 * Snap groups (Windows 11): windows placed together through Snap Assist form a group that the
 * taskbar shows as one extra preview card. The daemon only records who was placed where; the
 * taskbar applet decides at display time whether a member is still in its place (it can be moved,
 * maximized or closed at any moment).
 *
 * Published as a small text file, rewritten atomically on every change:
 *   $XDG_RUNTIME_DIR/win11-snap-groups
 *     group <id> <workarea x> <y> <w> <h>
 *     member <xid> <frame x> <y> <w> <h>      (one line per window, in the order they were placed)
 */

#include <stdbool.h>
#include <stdint.h>
#include <X11/Xlib.h>

#include "common.h"

void groups_init(Display *dpy, bool debug);
const char *groups_path(void);

/* A window was snapped on its own (or re-snapped): it leaves whatever group it was in. */
void groups_forget_window(Window win);

/* Snap Assist placed a second window next to `first`: returns the new group's id. */
uint32_t groups_create(WorkArea wa, Window first, Rect first_rect);
/* Snap Assist placed one more window in group `id`. */
void groups_add(uint32_t id, Window win, Rect rect);

#endif
