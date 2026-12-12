#include "platform/x11_dock.h"

#include <stdlib.h>
#include <string.h>

#ifdef NIATEMU_HAVE_XCB

#include <xcb/xcb.h>

struct X11Dock {
    xcb_connection_t *conn;
    xcb_window_t self;
    xcb_window_t root;
    xcb_atom_t atom_client_list;
    xcb_atom_t atom_socket_prop;
    xcb_atom_t atom_strip_prop;
    xcb_atom_t atom_utf8;
    xcb_atom_t atom_drop_prop;
    bool marked;
    uint32_t marked_ms;
};

static xcb_atom_t intern(xcb_connection_t *conn, const char *name)
{
    xcb_intern_atom_cookie_t cookie =
        xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name);
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn, cookie, NULL);
    if (reply == NULL) return XCB_ATOM_NONE;
    xcb_atom_t atom = reply->atom;
    free(reply);
    return atom;
}

X11Dock *x11_dock_open(uint32_t self_xid)
{
    xcb_connection_t *conn = xcb_connect(NULL, NULL);
    if (conn == NULL || xcb_connection_has_error(conn) != 0) {
        if (conn != NULL) xcb_disconnect(conn);
        return NULL;
    }
    const xcb_setup_t *setup = xcb_get_setup(conn);
    xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
    if (iter.rem == 0) {
        xcb_disconnect(conn);
        return NULL;
    }
    X11Dock *dock = calloc(1, sizeof(*dock));
    if (dock == NULL) {
        xcb_disconnect(conn);
        return NULL;
    }
    dock->conn = conn;
    dock->self = (xcb_window_t)self_xid;
    dock->root = iter.data->root;
    dock->atom_client_list = intern(conn, "_NET_CLIENT_LIST");
    dock->atom_socket_prop = intern(conn, "_NIATEMU_SOCKET");
    dock->atom_strip_prop = intern(conn, "_NIATEMU_STRIP_H");
    dock->atom_utf8 = intern(conn, "UTF8_STRING");
    dock->atom_drop_prop = intern(conn, "_NIATEMU_DROP");
    /* per-client event mask: selecting property-change notifications here
       does not affect the mask sdl uses on its own connection */
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(conn, dock->self, XCB_CW_EVENT_MASK, &mask);
    if (dock->atom_client_list == XCB_ATOM_NONE ||
        dock->atom_socket_prop == XCB_ATOM_NONE ||
        dock->atom_strip_prop == XCB_ATOM_NONE) {
        xcb_disconnect(conn);
        free(dock);
        return NULL;
    }
    return dock;
}

void x11_dock_publish(X11Dock *dock, const char *socket_path, uint32_t strip_height_px)
{
    if (dock == NULL || socket_path == NULL || socket_path[0] == '\0') return;
    xcb_change_property(dock->conn, XCB_PROP_MODE_REPLACE, dock->self,
                        dock->atom_socket_prop,
                        dock->atom_utf8 != XCB_ATOM_NONE ? dock->atom_utf8 : XCB_ATOM_STRING,
                        8, (uint32_t)strlen(socket_path), socket_path);
    xcb_change_property(dock->conn, XCB_PROP_MODE_REPLACE, dock->self,
                        dock->atom_strip_prop, XCB_ATOM_CARDINAL, 32, 1, &strip_height_px);
    xcb_flush(dock->conn);
}

/* read the target window's position in root coordinates. xcb_get_geometry
   reports coordinates relative to the parent, which differs from root when
   a reparenting window manager frames the window, so the origin is
   translated explicitly. */
static bool window_root_rect(xcb_connection_t *conn, xcb_window_t root, xcb_window_t window,
                             int32_t *out_x, int32_t *out_y, uint32_t *out_w)
{
    xcb_get_geometry_cookie_t geometry_cookie = xcb_get_geometry(conn, window);
    xcb_translate_coordinates_cookie_t translate_cookie =
        xcb_translate_coordinates(conn, window, root, 0, 0);
    xcb_get_geometry_reply_t *geometry = xcb_get_geometry_reply(conn, geometry_cookie, NULL);
    xcb_translate_coordinates_reply_t *translated =
        xcb_translate_coordinates_reply(conn, translate_cookie, NULL);
    bool ok = false;
    if (geometry != NULL && translated != NULL) {
        *out_x = translated->dst_x;
        *out_y = translated->dst_y;
        *out_w = geometry->width;
        ok = true;
    }
    free(geometry);
    free(translated);
    return ok;
}

static bool read_socket_property(xcb_connection_t *conn, xcb_atom_t property,
                                 xcb_window_t window, char *out, size_t capacity)
{
    xcb_get_property_cookie_t cookie =
        xcb_get_property(conn, 0, window, property, XCB_GET_PROPERTY_TYPE_ANY, 0, 64);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(conn, cookie, NULL);
    bool ok = false;
    if (reply != NULL) {
        int length = xcb_get_property_value_length(reply);
        if (length > 0 && (size_t)length < capacity) {
            memcpy(out, xcb_get_property_value(reply), (size_t)length);
            out[length] = '\0';
            ok = true;
        }
        free(reply);
    }
    return ok;
}

static uint32_t read_strip_property(xcb_connection_t *conn, xcb_atom_t property, xcb_window_t window)
{
    xcb_get_property_cookie_t cookie =
        xcb_get_property(conn, 0, window, property, XCB_ATOM_CARDINAL, 0, 1);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(conn, cookie, NULL);
    uint32_t value = 0;
    if (reply != NULL) {
        if (xcb_get_property_value_length(reply) == 4) {
            memcpy(&value, xcb_get_property_value(reply), 4);
        }
        free(reply);
    }
    return value;
}

bool x11_dock_hit(X11Dock *dock, int root_x, int root_y, char *out_socket, uint32_t *out_xid)
{
    if (dock == NULL || out_socket == NULL) return false;
    xcb_get_property_cookie_t cookie = xcb_get_property(dock->conn, 0, dock->root,
                                                      dock->atom_client_list,
                                                      XCB_ATOM_WINDOW, 0, 4096);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(dock->conn, cookie, NULL);
    if (reply == NULL) return false;
    xcb_window_t *windows = xcb_get_property_value(reply);
    int count = xcb_get_property_value_length(reply) / 4;
    bool hit = false;
    for (int index = 0; index < count && !hit; index++) {
        xcb_window_t window = windows[index];
        if (window == dock->self) continue;
        char socket_path[X11_DOCK_SOCKET_CAPACITY];
        if (!read_socket_property(dock->conn, dock->atom_socket_prop, window,
                                  socket_path, sizeof(socket_path))) {
            continue;
        }
        uint32_t strip_height = read_strip_property(dock->conn, dock->atom_strip_prop, window);
        if (strip_height == 0 || strip_height > 200) continue;
        int32_t x = 0;
        int32_t y = 0;
        uint32_t width = 0;
        if (!window_root_rect(dock->conn, dock->root, window, &x, &y, &width)) continue;
        if (root_x >= x && root_x < x + (int32_t)width &&
            root_y >= y && root_y < y + (int32_t)strip_height) {
            memcpy(out_socket, socket_path, sizeof(socket_path));
            if (out_xid != NULL) *out_xid = window;
            hit = true;
        }
    }
    free(reply);
    return hit;
}

void x11_dock_mark_target(X11Dock *dock, uint32_t target_xid, bool marked)
{
    if (dock == NULL || target_xid == 0) return;
    uint32_t value = 1;
    if (marked) {
        xcb_change_property(dock->conn, XCB_PROP_MODE_REPLACE, (xcb_window_t)target_xid,
                            dock->atom_drop_prop, XCB_ATOM_CARDINAL, 32, 1, &value);
    } else {
        xcb_delete_property(dock->conn, (xcb_window_t)target_xid, dock->atom_drop_prop);
    }
    xcb_flush(dock->conn);
}

bool x11_dock_marked(X11Dock *dock, uint32_t *out_marked_ms)
{
    if (dock == NULL) return false;
    xcb_generic_event_t *event;
    while ((event = xcb_poll_for_event(dock->conn)) != NULL) {
        uint8_t type = event->response_type & 0x7f;
        if (type == XCB_PROPERTY_NOTIFY) {
            xcb_property_notify_event_t *notify = (xcb_property_notify_event_t *)event;
            if (notify->atom == dock->atom_drop_prop && notify->window == dock->self) {
                dock->marked = notify->state == XCB_PROPERTY_NEW_VALUE;
                dock->marked_ms = notify->time;
            }
        }
        free(event);
    }
    if (out_marked_ms != NULL) *out_marked_ms = dock->marked_ms;
    return dock->marked;
}

void x11_dock_close(X11Dock *dock)
{
    if (dock == NULL) return;
    xcb_disconnect(dock->conn);
    free(dock);
}

#else /* no xcb: docking is a compile-time no-op */

X11Dock *x11_dock_open(uint32_t self_xid)
{
    (void)self_xid;
    return NULL;
}

void x11_dock_publish(X11Dock *dock, const char *socket_path, uint32_t strip_height_px)
{
    (void)dock;
    (void)socket_path;
    (void)strip_height_px;
}

bool x11_dock_hit(X11Dock *dock, int root_x, int root_y, char *out_socket, uint32_t *out_xid)
{
    (void)dock;
    (void)root_x;
    (void)root_y;
    (void)out_socket;
    (void)out_xid;
    return false;
}

void x11_dock_mark_target(X11Dock *dock, uint32_t target_xid, bool marked)
{
    (void)dock;
    (void)target_xid;
    (void)marked;
}

bool x11_dock_marked(X11Dock *dock, uint32_t *out_marked_ms)
{
    (void)dock;
    (void)out_marked_ms;
    return false;
}

void x11_dock_close(X11Dock *dock)
{
    (void)dock;
}

#endif
