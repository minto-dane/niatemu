#ifndef NIATEMU_X11_DOCK_H
#define NIATEMU_X11_DOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* cross-window tab docking support for x11. chrome merges dragged tabs
   across windows because every chrome window lives in one browser process;
   niatemu windows are separate processes, so the geometry hand-off uses the
   x server itself as the shared medium: each window publishes its control
   socket path and tab-strip height as x properties on its own top-level
   window, and a dragging window enumerates _NET_CLIENT_LIST to hit-test the
   pointer (tracked in root coordinates through mouse capture) against the
   other windows' strips. on wayland this is impossible by design — the
   compositor never reveals other windows' positions — so the whole module
   is x11-only and compiles to no-ops elsewhere. */

#define X11_DOCK_SOCKET_CAPACITY 256

typedef struct X11Dock X11Dock;

/* connect to the x server and intern atoms. returns NULL when xcb is
   unavailable or the connection fails. self_xid is this process's top-level
   x window, excluded from hit results. */
X11Dock *x11_dock_open(uint32_t self_xid);

/* publish the control socket path and strip pixel height as properties on
   our own window so other niatemu instances can hit-test us. cheap enough
   to re-issue whenever the strip height changes. */
void x11_dock_publish(X11Dock *dock, const char *socket_path, uint32_t strip_height_px);

/* hit-test a root-coordinate point against every other niatemu window's
   tab strip. on hit, copies the target's control socket path into
   out_socket (capacity X11_DOCK_SOCKET_CAPACITY), stores the target's x
   window id in out_xid when non-NULL, and returns true. */
bool x11_dock_hit(X11Dock *dock, int root_x, int root_y, char *out_socket, uint32_t *out_xid);

/* drop-target highlighting: the dragging process cannot draw into another
   process's window, but x11 lets any client write properties on any window.
   marking sets a property on the target's top-level window; the target
   watches its own property notifications and paints its own strip highlight.
   this is the only cross-process feedback channel that works without the
   target cooperating in real time. */
void x11_dock_mark_target(X11Dock *dock, uint32_t target_xid, bool marked);

/* drain pending xcb events for our own window and report whether the drop
   mark is currently set on us. also returns the timestamp of the last mark
   event through out_marked_ms so callers can expire stale marks after a
   crashed or aborted drag. monotonic milliseconds, xcb timestamp units. */
bool x11_dock_marked(X11Dock *dock, uint32_t *out_marked_ms);

void x11_dock_close(X11Dock *dock);

#endif
