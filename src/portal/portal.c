#include "portal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

PortalManager portal = {0};

static int bus_handler(int fd, uint32_t mask, void *data) {
  PortalManager *pm = data;
  (void)fd;
  (void)mask;
  while (sd_bus_process(pm->bus, NULL) > 0)
    ;
  return 0;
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
    return -1;
  }

  ret = sd_bus_request_name(portal.bus,
                            "org.freedesktop.impl.portal.desktop.zurin", 0);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to acquire service name: %s\n",
            strerror(-ret));
    return -1;
  }

  if (init_dbus_interfaces(&portal) < 0) {
    return -1;
  }

  if (init_screencast(&portal, loop) < 0) {
    return -1;
  }

  int fd = sd_bus_get_fd(portal.bus);
  if (fd >= 0) {
    wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE, bus_handler, &portal);
  }

  portal.running = true;
  fprintf(stderr, "Portal: Initialized successfully\n");
  return 0;
}

void portal_destroy(void) {
  if (portal.bus) {
    sd_bus_unref(portal.bus);
  }
  pw_deinit();
}
