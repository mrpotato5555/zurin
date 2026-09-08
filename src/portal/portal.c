#include "portal.h"
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

PortalManager portal = {0};

/** Bus event source; re-registered whenever sd_bus_get_events() changes so
 *  pending writes (full outgoing socket buffer) never stall. */
static struct wl_event_source *bus_src;
static uint32_t bus_mask;

static int bus_handler(int fd, uint32_t mask, void *data);

/** Register the bus fd with the poll mask sd-bus asks for. POLLOUT is never
 *  ignored: sd_bus_process() flushes queued data, so a writable wakeup must
 *  reach the handler or outgoing replies would stall. */
static void bus_update_mask(void) {
  uint32_t mask = 0;
  int events = sd_bus_get_events(portal.bus);
  if (events < 0)
    return;
  if (events & POLLIN)
    mask |= WL_EVENT_READABLE;
  if (events & POLLOUT)
    mask |= WL_EVENT_WRITABLE;
  if (mask == bus_mask)
    return;
  if (bus_src) {
    wl_event_source_remove(bus_src);
    bus_src = NULL;
  }
  if (mask) {
    bus_src = wl_event_loop_add_fd(portal.loop, sd_bus_get_fd(portal.bus),
                                   mask, bus_handler, &portal);
  }
  bus_mask = mask;
}

static int bus_handler(int fd, uint32_t mask, void *data) {
  PortalManager *pm = data;
  (void)fd;
  (void)mask;
  /* sd_bus_process() also drains pending outgoing data, so a writable
   * wakeup is serviced here as well. */
  while (sd_bus_process(pm->bus, NULL) > 0)
    ;
  bus_update_mask();
  return 0;
}

/** Recompute the bus poll mask after a reply was queued outside the bus
 *  handler (e.g. from a consent timer): if the outgoing queue is full the
 *  peer may be blocked waiting for our reply, so WRITABLE must be polled
 *  even though no incoming sd-bus event will ever arrive on its own. */
void portal_bus_update(void) { bus_update_mask(); }

/** Tear down everything the portal created. Idempotent: safe on a partially
 *  initialized portal and on repeated calls. */
static void portal_teardown(void) {
  struct Session *s, *tmp;

  if (bus_src) {
    wl_event_source_remove(bus_src);
    bus_src = NULL;
  }
  bus_mask = 0;

  wl_list_for_each_safe(s, tmp, &portal.sessions, link)
    session_free(s);

  if (portal.vtable_slot) {
    sd_bus_slot_unref(portal.vtable_slot);
    portal.vtable_slot = NULL;
  }

  if (portal.pw_core) {
    pw_core_disconnect(portal.pw_core);
    portal.pw_core = NULL;
  }
  if (portal.pw_src) {
    wl_event_source_remove(portal.pw_src);
    portal.pw_src = NULL;
  }
  if (portal.pw_context) {
    pw_context_destroy(portal.pw_context);
    portal.pw_context = NULL;
  }
  if (portal.pw_loop) {
    pw_loop_destroy(portal.pw_loop);
    portal.pw_loop = NULL;
  }
  if (portal.bus) {
    sd_bus_unref(portal.bus);
    portal.bus = NULL;
  }

  portal.running = false;
  pw_deinit();
}

int portal_init(struct wl_display *display, struct wlr_backend *backend,
                struct wl_event_loop *loop) {
  int ret = 0;

  portal.wl_display = display;
  portal.backend = backend;
  portal.loop = loop;
  wl_list_init(&portal.sessions);

  pw_init(NULL, NULL);

  ret = sd_bus_open_user(&portal.bus);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to connect to user bus: %s\n",
            strerror(-ret));
    portal_teardown();
    return -1;
  }

  ret = sd_bus_request_name(portal.bus,
                            "org.freedesktop.impl.portal.desktop.zurin", 0);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to acquire service name: %s\n",
            strerror(-ret));
    portal_teardown();
    return -1;
  }

  if (init_dbus_interfaces(&portal) < 0) {
    portal_teardown();
    return -1;
  }

  if (init_screencast(&portal, loop) < 0) {
    portal_teardown();
    return -1;
  }

  /* Fail closed: the D-Bus name is only held once the bus is actually
   * processed by the event loop (see bus_handler). */
  bus_update_mask();
  if (!bus_src) {
    fprintf(stderr, "Portal: Failed to register bus event source\n");
    portal_teardown();
    return -1;
  }

  portal.running = true;
  fprintf(stderr, "Portal: Initialized successfully\n");
  return 0;
}

void portal_destroy(void) { portal_teardown(); }
