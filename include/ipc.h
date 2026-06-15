#ifndef ZURIN_IPC_H
#define ZURIN_IPC_H

#include <wayland-server.h>

int ipc_init(struct wl_display *display);
void ipc_cleanup(void);
void ipc_invalidate_apps_cache(void);

#endif // ZURIN_IPC_H
