#include "portal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

/* Helper to send response signal to Request object */

/* Session interface - Close method */
static int method_session_close(sd_bus_message *m, void *userdata,
                                sd_bus_error *ret_error) {
  struct Session *s = userdata;
  fprintf(stderr, "Portal: Session Close: %s\n", s->id);

  s->state = SESSION_CLOSED;

  /* Clean up Timer */
  if (s->timer) {
    pw_loop_destroy_source(s->pm->pw_loop, s->timer);
    s->timer = NULL;
  }

  /* Remove output listener */
  if (s->output) {
    wl_list_remove(&s->output_commit.link);
    s->output = NULL;
  }

  /* Clean up PipeWire stream if active */
  if (s->stream) {
    pw_stream_destroy(s->stream);
    s->stream = NULL;
  }

  /* Emit Closed signal */
  sd_bus_emit_signal(sd_bus_message_get_bus(m), s->id,
                     "org.freedesktop.impl.portal.Session", "Closed", "");

  return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable session_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", method_session_close,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Closed", "", 0), SD_BUS_VTABLE_END};

static int method_create_session(sd_bus_message *m, void *userdata,
                                 sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *handle, *session_handle, *app_id;
  int ret;

  /* Signature: oos a{sv} -> handle, session_handle, app_id, options */
  ret = sd_bus_message_read(m, "oos", &handle, &session_handle, &app_id);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");

  fprintf(stderr, "Portal: CreateSession: %s (app: %s)\n", session_handle,
          app_id);

  struct Session *s = calloc(1, sizeof(struct Session));
  s->id = strdup(session_handle);
  s->handle_token = strdup(handle);
  s->state = SESSION_CREATED;
  s->pm = pm;
  wl_list_insert(&pm->sessions, &s->link);

  /* Register Session object on DBus so frontend can find it */
  ret = sd_bus_add_object_vtable(pm->bus, &s->session_slot, session_handle,
                                 "org.freedesktop.impl.portal.Session",
                                 session_vtable, s);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to register session object: %s\n",
            strerror(-ret));
  }

  /* Return: u response, a{sv} results with session_handle */
  return sd_bus_reply_method_return(m, "ua{sv}", 0, 1, "session_handle", "s",
                                    session_handle);
}

static int method_select_sources(sd_bus_message *m, void *userdata,
                                 sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *handle, *session_handle, *app_id;
  int ret;

  /* Signature: oosa{sv} */
  ret = sd_bus_message_read(m, "oos", &handle, &session_handle, &app_id);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");

  fprintf(stderr, "Portal: SelectSources: %s\n", session_handle);

  struct Session *s = NULL, *iter;
  wl_list_for_each(iter, &pm->sessions, link) {
    if (strcmp(iter->id, session_handle) == 0) {
      s = iter;
      break;
    }
  }

  if (!s)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Session not found");

  s->state = SESSION_SELECTED;

  /* Return: u response, a{sv} empty results */
  return sd_bus_reply_method_return(m, "ua{sv}", 0, 0);
}

void reply_session_start(struct Session *s) {
  if (!s->start_msg)
    return;

  /* Build response manually for proper serialization */
  sd_bus_message *reply = NULL;
  int r = sd_bus_message_new_method_return(s->start_msg, &reply);
  if (r < 0) {
    fprintf(stderr, "Portal: Failed to create reply message: %s\n",
            strerror(-r));
    goto cleanup;
  }

  /* Append response code (0 = success) */
  sd_bus_message_append(reply, "u", 0);

  /* Open results dict a{sv} */
  sd_bus_message_open_container(reply, 'a', "{sv}");

  /* Add "streams" entry */
  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "streams");

  /* Variant containing a(ua{sv}) */
  sd_bus_message_open_container(reply, 'v', "a(ua{sv})");

  /* Array of streams */
  sd_bus_message_open_container(reply, 'a', "(ua{sv})");

  /* Single stream entry: (ua{sv}) */
  sd_bus_message_open_container(reply, 'r', "ua{sv}");
  sd_bus_message_append(reply, "u", s->node_id);
  /* Stream properties dict */
  sd_bus_message_open_container(reply, 'a', "{sv}");

  /* Add source_type: 1 = MONITOR */
  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "source_type");
  sd_bus_message_open_container(reply, 'v', "u");
  sd_bus_message_append(reply, "u", 1); /* MONITOR */
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);

  /* Add size: (width, height) */
  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "size");
  sd_bus_message_open_container(reply, 'v', "(ii)");
  sd_bus_message_append(reply, "(ii)", s->width, s->height);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);

  sd_bus_message_close_container(reply); /* close a{sv} */

  sd_bus_message_close_container(reply); /* close (ua{sv}) */
  sd_bus_message_close_container(reply); /* close a(ua{sv}) */
  sd_bus_message_close_container(reply); /* close variant */
  sd_bus_message_close_container(reply); /* close {sv} entry */
  sd_bus_message_close_container(reply); /* close a{sv} */

  sd_bus_send(sd_bus_message_get_bus(s->start_msg), reply, NULL);
  sd_bus_message_unref(reply);

cleanup:
  sd_bus_message_unref(s->start_msg);
  s->start_msg = NULL;
}

static int method_start(sd_bus_message *m, void *userdata,
                        sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *handle, *session_handle, *app_id, *parent_window;
  int ret;

  /* Signature: oossa{sv} */
  ret = sd_bus_message_read(m, "ooss", &handle, &session_handle, &app_id,
                            &parent_window);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");

  fprintf(stderr, "Portal: Start: %s\n", session_handle);

  struct Session *s = NULL, *iter;
  wl_list_for_each(iter, &pm->sessions, link) {
    if (strcmp(iter->id, session_handle) == 0) {
      s = iter;
      break;
    }
  }

  if (!s)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Session not found");

  /* Stash message for async reply */
  s->start_msg = sd_bus_message_ref(m);

  if (start_screencast(s) < 0) {
    sd_bus_message_unref(s->start_msg);
    s->start_msg = NULL;
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Failed to start screencast");
  }

  s->state = SESSION_ACTIVE;

  /* Return 1 to indicate we handled the method but reply is pending/sent later
   */
  return 1;
}

static int method_open_pipewire_remote(sd_bus_message *m, void *userdata,
                                       sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *session_handle;
  int ret;

  /* Signature: oa{sv} -> session_handle, options */
  ret = sd_bus_message_read(m, "o", &session_handle);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");

  fprintf(stderr, "Portal: OpenPipeWireRemote: %s\n", session_handle);

  /* Find session */
  struct Session *s = NULL, *iter;
  wl_list_for_each(iter, &pm->sessions, link) {
    if (strcmp(iter->id, session_handle) == 0) {
      s = iter;
      break;
    }
  }

  if (!s)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Session not found");

  /* Open a new connection to the PipeWire internal socket */
  /* The client (Firefox) will use this FD to connect to PipeWire */

  const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
  if (!runtime_dir) {
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "XDG_RUNTIME_DIR not set");
  }

  char path[1024];
  snprintf(path, sizeof(path), "%s/pipewire-0", runtime_dir);

  /* Create a Unix domain socket and connect to PipeWire */
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    fprintf(stderr, "Portal: Failed to create socket: %s\n", strerror(errno));
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Failed to create socket");
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    fprintf(stderr, "Portal: Failed to connect to PipeWire socket %s: %s\n",
            path, strerror(errno));
    close(fd);
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Failed to connect to PipeWire");
  }

  /* Return unix fd */
  return sd_bus_reply_method_return(m, "h", fd);
}

/* VTable */
static const sd_bus_vtable screencast_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "oosa{sv}", "ua{sv}", method_create_session,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SelectSources", "oosa{sv}", "ua{sv}", method_select_sources,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "oossa{sv}", "ua{sv}", method_start,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenPipeWireRemote", "oa{sv}", "h",
                  method_open_pipewire_remote, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

int init_dbus_interfaces(PortalManager *pm) {
  int ret;
  ret = sd_bus_add_object_vtable(
      pm->bus, NULL, "/org/freedesktop/portal/desktop",
      "org.freedesktop.impl.portal.ScreenCast", screencast_vtable, pm);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to register ScreenCast vtable: %s\n",
            strerror(-ret));
    return ret;
  }
  return 0;
}
