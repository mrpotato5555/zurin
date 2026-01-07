#ifndef ZURIN_PORTAL_H
#define ZURIN_PORTAL_H

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <systemd/sd-bus.h>
#include <wayland-server.h>

/* Forward declarations */
struct wlr_backend;

typedef struct {
  struct wl_display *wl_display;
  struct wlr_backend *backend;

  sd_bus *bus;
  struct pw_loop *pw_loop;
  struct pw_context *pw_context;
  struct pw_core *pw_core;
  struct spa_hook pw_registry_listener;

  /* State */
  bool running;

  /* Sessions */
  struct wl_list sessions; /* List of struct Session */
} PortalManager;

enum SessionState {
  SESSION_CREATED,
  SESSION_SELECTED,
  SESSION_STARTING,
  SESSION_ACTIVE,
  SESSION_CLOSED
};

struct Session {
  struct wl_list link;
  char *id;
  char *handle_token;
  enum SessionState state;

  /* PipeWire state */
  struct pw_stream *stream;
  struct spa_hook stream_listener;

  /* Stream parameters */
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  enum spa_video_format format;

  /* Selected source */
  uint32_t node_id;          /* PipeWire node ID if applicable */
  struct wlr_output *output; /* If capturing output */

  /* DBus session object slot */
  sd_bus_slot *session_slot;
  /* Stashed Start method message for async reply */
  sd_bus_message *start_msg;

  /* Timer to drive the stream */
  struct wl_listener output_commit;
  struct spa_source *timer;

  uint64_t seq; /* Frame sequence number */
  PortalManager *pm;
};

/* Global portal instance */
extern PortalManager portal;

/* Public API */
int portal_init(struct wl_display *display, struct wlr_backend *backend,
                struct wl_event_loop *loop);
void portal_destroy(void);

void reply_session_start(struct Session *s);
void portal_destroy(void);

/* Internal subcomponents */
int init_dbus_interfaces(PortalManager *pm);
int init_screencast(PortalManager *pm, struct wl_event_loop *loop);
int start_screencast(struct Session *session);

#endif /* ZURIN_PORTAL_H */
