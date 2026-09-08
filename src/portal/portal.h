#ifndef ZURIN_PORTAL_H
#define ZURIN_PORTAL_H

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <systemd/sd-bus.h>
#include <wayland-server.h>

#include "zurin.h"

struct wlr_backend;

typedef struct {
  struct wl_display *wl_display;
  struct wlr_backend *backend;
  struct wl_event_loop *loop;

  sd_bus *bus;
  sd_bus_slot *vtable_slot;
  struct pw_loop *pw_loop;
  struct pw_context *pw_context;
  struct pw_core *pw_core;
  struct wl_event_source *pw_src; /**< wl event source on the pw_loop fd */
  struct spa_hook pw_registry_listener;

  bool running;

  struct wl_list sessions;
} PortalManager;

enum SessionState {
  SESSION_CREATED,
  SESSION_SELECTED,
  SESSION_STARTING,
  SESSION_PICKING,
  SESSION_ACTIVE,
  SESSION_DENIED,
  SESSION_CLOSED
};

enum SessionSource { SOURCE_NONE, SOURCE_OUTPUT, SOURCE_WINDOW };

struct Session {
  struct wl_list link;
  char *id;
  char *app_id;
  enum SessionState state;
  enum SessionSource source;

  struct pw_stream *stream;
  struct spa_hook stream_listener;

  uint32_t width;
  uint32_t height;
  uint32_t stride;
  enum spa_video_format format;

  uint32_t node_id;
  struct wlr_output *output;

  /** Client being captured (SOURCE_WINDOW); cast to Client at use sites. */
  void *window;

  sd_bus_slot *session_slot;
  sd_bus_message *start_msg;
  sd_bus_message *select_msg;

  struct wl_listener output_commit;
  struct wl_listener output_destroy;
  struct wl_listener window_destroy;

  int consent_pid;
  int consent_fd;
  struct wl_event_source *consent_src;
  struct wl_event_source *consent_timer;
  char *menu_buf;
  size_t menu_buf_len;
  void (*consent_cb)(struct Session *, char *);

  uint64_t seq;
  PortalManager *pm;
};

extern PortalManager portal;

int portal_init(struct wl_display *display, struct wlr_backend *backend,
                struct wl_event_loop *loop);
void portal_destroy(void);

void reply_session_start(struct Session *s);
/** Re-arm the bus event source after queuing a reply outside the bus
 *  handler (keeps WRITABLE polled when the outgoing queue is full). */
void portal_bus_update(void);

int init_dbus_interfaces(PortalManager *pm);
int init_screencast(PortalManager *pm, struct wl_event_loop *loop);
int start_screencast(struct Session *session);

/** Destroy a session completely: detach listeners, stop the stream, answer
 *  pending Start/SelectSources requests with an error, unregister the D-Bus
 *  object and release all session memory. */
void session_free(struct Session *s);

/** Track destruction of the picked window (call right after a pick). */
void portal_watch_window(struct Session *s, void *window);

int portal_pick_active(void);
/** c is a Client * (NULL allowed); only valid while a pick is active. */
void portal_pick_click(void *c);
void portal_pick_cancel(void);

/** Abort any pending consent/menu/pick flow of the session, answering the
 *  pending SelectSources request with an error (used on session close or
 *  when the captured window disappears). */
void portal_consent_abort(struct Session *s);

#endif
