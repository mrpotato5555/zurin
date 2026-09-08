#define _GNU_SOURCE

#include "ipc.h"
#include "zurin.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>

#define IPC_TIMEOUT_MS 5000 /**< Per-client read/write timeout */
#define IPC_MAX_REPLY (1024 * 1024) /**< Upper bound for a generated reply */

static int socket_fd = -1;
static struct wl_event_source *event_source = NULL;
static struct wl_event_loop *ipc_loop = NULL;
static struct wl_list ipc_clients = {.next = &ipc_clients,
                                     .prev = &ipc_clients};

/**
 * @brief Per-connection state for an accepted IPC client.
 *
 * All I/O on the accepted socket is non-blocking and driven by the
 * wl_event_loop, so a misbehaving client can never stall the compositor.
 */
typedef struct IpcClient {
  struct wl_list link;         /**< Link in the global ipc_clients list */
  int fd;                      /**< Accepted client socket (non-blocking) */
  char buf[4096];              /**< Request accumulation buffer */
  size_t len;                  /**< Bytes currently in buf */
  struct wl_event_source *src; /**< Current fd event source */
  struct wl_event_source *timer; /**< 5s timeout source */
  int reading;                  /**< 1 = waiting for request, 0 = flushing reply */
  char *reply;                  /**< Accumulated reply (malloc'd) */
  size_t reply_len;             /**< Total reply bytes */
  size_t reply_sent;            /**< Bytes already written to the socket */
} IpcClient;

static char *apps_cache = NULL;
static size_t apps_cache_len = 0;

static int ipc_handle_connection(int fd, uint32_t mask, void *data);
static int ipc_client_read(int fd, uint32_t mask, void *data);
static int ipc_client_write(int fd, uint32_t mask, void *data);
static int ipc_client_timeout(void *data);
static IpcClient *ipc_client_new(int fd);
static void ipc_client_free(IpcClient *c);
static void ipc_client_start_write(IpcClient *c);
static int ipc_client_append_reply(IpcClient *c, const char *data);
static void ipc_process_command(IpcClient *c);

void ipc_invalidate_apps_cache(void) {
  free(apps_cache);
  apps_cache = NULL;
  apps_cache_len = 0;
}

static const char *ipc_get_apps_cache(void) {
  if (apps_cache)
    return apps_cache;

  size_t cap = 256;
  apps_cache = malloc(cap);
  if (!apps_cache) return NULL;
  int off = snprintf(apps_cache, cap, "[");
  int first = 1;

  for (size_t i = 0; i < cfg.apps_count; i++) {
    if (!first) {
      size_t needed = (size_t)off + 2;
      if (needed > cap) {
        cap = cap * 2 + 128;
        char *tmp = realloc(apps_cache, cap);
        if (!tmp) { free(apps_cache); apps_cache = NULL; return NULL; }
        apps_cache = tmp;
      }
      apps_cache[off++] = ',';
    }
    first = 0;
    size_t needed = (size_t)off + 3 + strlen(cfg.apps[i].name) + 2;
    if (needed > cap) {
      cap = needed + 64;
      char *tmp = realloc(apps_cache, cap);
      if (!tmp) { free(apps_cache); apps_cache = NULL; return NULL; }
      apps_cache = tmp;
    }
    off += snprintf(apps_cache + off, cap - (size_t)off, "\"%s\"", cfg.apps[i].name);
  }

  size_t needed = (size_t)off + 3;
  if (needed > cap) {
    cap = needed;
    char *tmp = realloc(apps_cache, cap);
    if (!tmp) { free(apps_cache); apps_cache = NULL; return NULL; }
    apps_cache = tmp;
  }
  snprintf(apps_cache + off, cap - (size_t)off, "]\n");
  apps_cache_len = strlen(apps_cache);
  return apps_cache;
}

/* ========================================================================== */
/*                             COMMAND HANDLERS                               */
/* ========================================================================== */

static void cmd_workspaces(int fd);
static void cmd_workspace_set(int fd, char *args);
static void cmd_monitors(int fd);
static void cmd_clients(int fd);
static void cmd_apps(int fd);
static void cmd_open(int fd, char *args);
static void cmd_close(int fd, char *args);
static void cmd_focus(int fd, char *args);
static void cmd_show_focus(int fd);

/* ========================================================================== */
/*                           CLIENT I/O MACHINERY                              */
/* ========================================================================== */

/**
 * @brief Escapes ", \ and control characters for JSON string values.
 *
 * Returns a malloc'd string that must be freed by the caller. NULL input is
 * treated as an empty string. Returns NULL only on allocation failure.
 */
static char *json_escape(const char *s) {
  if (!s)
    s = "";

  size_t cap = 64;
  char *out = malloc(cap);
  if (!out)
    return NULL;

  size_t n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    const char *esc = NULL;
    char hexbuf[8];
    size_t esc_len = 0;

    switch (*p) {
      case '"': esc = "\\\""; esc_len = 2; break;
      case '\\': esc = "\\\\"; esc_len = 2; break;
      case '\n': esc = "\\n"; esc_len = 2; break;
      case '\r': esc = "\\r"; esc_len = 2; break;
      case '\t': esc = "\\t"; esc_len = 2; break;
      case '\b': esc = "\\b"; esc_len = 2; break;
      case '\f': esc = "\\f"; esc_len = 2; break;
      default:
        if (*p < 0x20) {
          snprintf(hexbuf, sizeof(hexbuf), "\\u%04x", *p);
          esc = hexbuf;
          esc_len = 6;
        }
        break;
    }

    size_t add = esc ? esc_len : 1;
    if (n + add + 1 > cap) {
      cap = cap * 2 + 64;
      char *tmp = realloc(out, cap);
      if (!tmp) {
        free(out);
        return NULL;
      }
      out = tmp;
    }
    if (esc)
      memcpy(out + n, esc, esc_len);
    else
      out[n] = (char)*p;
    n += add;
  }
  out[n] = '\0';
  return out;
}

/** Build a malloc'd string from a printf-style format. NULL on failure. */
static char *ipc_asprintf(const char *fmt, ...) {
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int len = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (len < 0) {
    va_end(ap2);
    return NULL;
  }
  char *out = malloc((size_t)len + 1);
  if (out)
    vsnprintf(out, (size_t)len + 1, fmt, ap2);
  va_end(ap2);
  return out;
}

/** Append data to a client's reply buffer. Returns 0 on success, -1 on error. */
static int ipc_client_append_reply(IpcClient *c, const char *data) {
  size_t len = strlen(data);
  if (len == 0)
    return 0;

  if (c->reply_len + len > IPC_MAX_REPLY) {
    fprintf(stderr, "Zurin IPC: reply exceeds %d bytes, truncating\n",
            IPC_MAX_REPLY);
    len = IPC_MAX_REPLY - c->reply_len;
    if (len == 0)
      return -1;
  }

  char *tmp = realloc(c->reply, c->reply_len + len + 1);
  if (!tmp)
    return -1;
  c->reply = tmp;
  memcpy(c->reply + c->reply_len, data, len);
  c->reply_len += len;
  c->reply[c->reply_len] = '\0';
  return 0;
}

/** Look up a client by socket fd. */
static IpcClient *ipc_find_icclient(int fd) {
  IpcClient *c;
  wl_list_for_each(c, &ipc_clients, link) {
    if (c->fd == fd)
      return c;
  }
  return NULL;
}

/** Look up a window client by the pointer value passed as a hex string id. */
static Client *ipc_find_client(const char *id_str) {
  if (!id_str)
    return NULL;
  unsigned long id = strtoul(id_str, NULL, 0);
  Client *c;
  wl_list_for_each(c, &clients, link) {
    if ((unsigned long)c == id)
      return c;
  }
  return NULL;
}

/* Queue a chunk of the reply for client `fd`. Actual writes happen later in
 * ipc_client_flush(), driven by the WL_EVENT_WRITABLE callback. */
static void ipc_send(int fd, const char *data) {
  IpcClient *c = ipc_find_icclient(fd);
  if (c)
    ipc_client_append_reply(c, data);
}

/** Free a client: remove event sources, close the socket, free memory. */
static void ipc_client_free(IpcClient *c) {
  if (c->src) {
    wl_event_source_remove(c->src);
    c->src = NULL;
  }
  if (c->timer) {
    wl_event_source_remove(c->timer);
    c->timer = NULL;
  }
  if (c->fd >= 0) {
    close(c->fd);
    c->fd = -1;
  }
  wl_list_remove(&c->link);
  free(c->reply);
  free(c);
}

/**
 * @brief Write as much of the pending reply as the socket accepts.
 *
 * Non-blocking send loop. On EAGAIN the client stays registered for
 * WL_EVENT_WRITABLE and the callback retries later.
 */
static void ipc_client_flush(IpcClient *c) {
  if (!c->reply) {
    ipc_client_free(c);
    return;
  }
  while (c->reply_sent < c->reply_len) {
    ssize_t n = send(c->fd, c->reply + c->reply_sent,
                     c->reply_len - c->reply_sent, MSG_NOSIGNAL);
    if (n < 0) {
      /* EINTR: nothing sent; the level-triggered source re-fires later. */
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return; /* Retry when writable. */
      ipc_client_free(c);
      return;
    }
    if (n == 0) {
      ipc_client_free(c);
      return;
    }
    c->reply_sent += (size_t)n;
  }
  ipc_client_free(c);
}

/** Switch a client from reading its request to flushing its reply. */
static void ipc_client_start_write(IpcClient *c) {
  if (c->src) {
    wl_event_source_remove(c->src);
    c->src = NULL;
  }
  c->reading = 0;

  c->src = wl_event_loop_add_fd(ipc_loop, c->fd, WL_EVENT_WRITABLE,
                                ipc_client_write, c);
  if (!c->src) {
    ipc_client_free(c);
    return;
  }

  /* Re-arm the timeout: the peer must drain the reply within 5s. */
  if (c->timer)
    wl_event_source_timer_update(c->timer, IPC_TIMEOUT_MS);

  ipc_client_flush(c);
}

static int ipc_client_write(int fd, uint32_t mask, void *data) {
  IpcClient *c = data;
  (void)fd;
  if (mask & WL_EVENT_ERROR) {
    /* Hard socket error: drop the client instead of busy-looping on a
     * level-triggered EPOLLERR. */
    ipc_client_free(c);
    return 0;
  }
  if (mask & (WL_EVENT_WRITABLE | WL_EVENT_HANGUP)) {
    /* On HANGUP the pending send() in the flush fails with EPIPE and the
     * client is freed, so a closed peer can never spin the loop. */
    ipc_client_flush(c);
  }
  return 0;
}

/** One-shot 5s timer: covers both a stalled request and an undrained reply. */
static int ipc_client_timeout(void *data) {
  IpcClient *c = data;
  if (c->reading) {
    ipc_client_append_reply(c, "ERR: timeout\n");
    ipc_client_start_write(c);
  } else {
    ipc_client_free(c);
  }
  return 0;
}

static int ipc_client_read(int fd, uint32_t mask, void *data) {
  IpcClient *c = data;
  (void)fd;

  if (mask & WL_EVENT_ERROR) {
    /* Hard socket error: drop the client immediately. Keeping the source
     * would busy-loop the event loop, since EPOLLERR is level-triggered. */
    ipc_client_free(c);
    return 0;
  }

  if (!(mask & (WL_EVENT_READABLE | WL_EVENT_HANGUP)))
    return 0;

  if (c->len >= sizeof(c->buf) - 1) {
    /* No room left and no newline seen: the request is too large. */
    ipc_client_append_reply(c, "ERR: command too long\n");
    ipc_client_start_write(c);
    return 0;
  }

  ssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, 0);
  if (n < 0) {
    /* EINTR: no data consumed; the level-triggered source re-fires later. */
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
      return 0;
    ipc_client_free(c);
    return 0;
  }
  if (n == 0) {
    /* EOF. Old protocol clients may send the command without a trailing
     * newline and close their side: treat whatever is buffered as a
     * complete request instead of dropping it silently. */
    if (c->len > 0) {
      if (c->buf[c->len - 1] == '\r')
        c->len--;
      c->buf[c->len] = '\0';
      ipc_process_command(c);
    } else {
      ipc_client_free(c);
    }
    return 0;
  }

  c->len += (size_t)n;

  char *nl = memchr(c->buf, '\n', c->len);
  if (nl) {
    size_t line_len = (size_t)(nl - c->buf);
    if (line_len > 0 && c->buf[line_len - 1] == '\r')
      c->buf[line_len - 1] = '\0';
    else
      c->buf[line_len] = '\0';
    if (line_len + 1 < c->len)
      fprintf(stderr,
              "Zurin IPC: discarding %zu bytes of pipelined data after "
              "the first command\n",
              c->len - line_len - 1);
    ipc_process_command(c);
    return 0;
  }

  if (c->len >= sizeof(c->buf) - 1) {
    /* No room left and no newline seen: the request is too large. */
    ipc_client_append_reply(c, "ERR: command too long\n");
    ipc_client_start_write(c);
    return 0;
  }

  /* Partial request; wait for the rest. The 5s timer still applies. */
  return 0;
}

static IpcClient *ipc_client_new(int fd) {
  IpcClient *c = calloc(1, sizeof(*c));
  if (!c) {
    perror("Zurin IPC: calloc");
    return NULL;
  }
  c->fd = fd;
  c->reading = 1;

  c->src = wl_event_loop_add_fd(ipc_loop, fd, WL_EVENT_READABLE,
                                ipc_client_read, c);
  c->timer = wl_event_loop_add_timer(ipc_loop, ipc_client_timeout, c);
  if (!c->src || !c->timer ||
      wl_event_source_timer_update(c->timer, IPC_TIMEOUT_MS) < 0) {
    fprintf(stderr, "Zurin IPC: failed to register client event source\n");
    if (c->src)
      wl_event_source_remove(c->src);
    if (c->timer)
      wl_event_source_remove(c->timer);
    free(c);
    return NULL;
  }

  wl_list_insert(&ipc_clients, &c->link);
  return c;
}

/**
 * @brief Check the connecting peer belongs to the current user.
 *
 * Uses SO_PEERCRED so that even with permissive socket permissions, foreign
 * local users are denied. On platforms without SO_PEERCRED the check is a
 * no-op (the 0600 socket mode still protects us).
 */
static int ipc_peer_allowed(int fd) {
#ifdef SO_PEERCRED
  struct ucred cred;
  socklen_t len = sizeof(cred);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
    perror("Zurin IPC: getsockopt(SO_PEERCRED)");
    return -1;
  }
  return cred.uid == getuid() ? 0 : -1;
#else
  (void)fd;
  return 0;
#endif
}

/* ========================================================================== */
/*                             CORE IMPLEMENTATION                            */
/* ========================================================================== */

int ipc_init(struct wl_display *display) {
  /* Re-init: drop the stale listen source first, otherwise it keeps polling
   * a socket we are about to close (the source holds its own dup of the fd). */
  if (event_source) {
    wl_event_source_remove(event_source);
    event_source = NULL;
  }
  if (socket_fd >= 0) {
    close(socket_fd);
    socket_fd = -1;
  }

  const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
  if (!runtime_dir) {
    fprintf(stderr, "Zurin IPC: XDG_RUNTIME_DIR not set\n");
    return -1;
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;

  if (snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/zurin.sock", runtime_dir) >= (int)sizeof(addr.sun_path)) {
    fprintf(stderr, "Zurin IPC: Socket path too long\n");
    return -1;
  }

  socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (socket_fd < 0) {
    perror("Zurin IPC: socket");
    return -1;
  }

  unlink(addr.sun_path);

  if (bind(socket_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("Zurin IPC: bind");
    close(socket_fd);
    socket_fd = -1;
    return -1;
  }

  /* Restrict the socket to the current user regardless of umask. */
  if (chmod(addr.sun_path, 0600) < 0) {
    fprintf(stderr, "Zurin IPC: chmod %s: %s\n", addr.sun_path, strerror(errno));
  }

  if (listen(socket_fd, 100) < 0) {
    perror("Zurin IPC: listen");
    close(socket_fd);
    socket_fd = -1;
    return -1;
  }

  ipc_loop = wl_display_get_event_loop(display);
  event_source = wl_event_loop_add_fd(ipc_loop, socket_fd, WL_EVENT_READABLE,
                                      ipc_handle_connection, NULL);
  if (!event_source) {
    fprintf(stderr, "Zurin IPC: failed to register listen event source\n");
    close(socket_fd);
    socket_fd = -1;
    return -1;
  }

  printf("Zurin IPC: Listening on %s\n", addr.sun_path);
  return 0;
}

void ipc_cleanup(void) {
  if (event_source) {
    wl_event_source_remove(event_source);
    event_source = NULL;
  }

  /* Tear down any clients still connected. */
  IpcClient *c, *tmp;
  wl_list_for_each_safe(c, tmp, &ipc_clients, link)
    ipc_client_free(c);

  if (socket_fd >= 0) {
    close(socket_fd);
    socket_fd = -1;
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (runtime_dir) {
      char path[1024];
      snprintf(path, sizeof(path), "%s/zurin.sock", runtime_dir);
      unlink(path);
    }
  }
}

static int ipc_handle_connection(int fd, uint32_t mask, void *data) {
  (void)data;
  (void)fd;
  if (!(mask & WL_EVENT_READABLE))
    return 0;

  /* Accept every pending connection; the listening socket is non-blocking. */
  for (;;) {
    int client_fd = accept(socket_fd, NULL, NULL);
    if (client_fd < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        perror("Zurin IPC: accept");
      break;
    }

    /* accept() does not inherit O_NONBLOCK; set both flags explicitly. */
    if (fd_set_nonblock(client_fd) < 0 ||
        fcntl(client_fd, F_SETFD, FD_CLOEXEC) < 0) {
      close(client_fd);
      continue;
    }

    if (ipc_peer_allowed(client_fd) < 0) {
      /* Foreign user: reject without processing anything. */
      IpcClient *c = ipc_client_new(client_fd);
      if (!c) {
        close(client_fd);
        continue;
      }
      ipc_client_append_reply(c, "ERR: permission denied\n");
      ipc_client_start_write(c);
      continue;
    }

    if (!ipc_client_new(client_fd))
      close(client_fd);
  }
  return 0;
}

static void ipc_process_command(IpcClient *c) {
  char *cmd = strtok(c->buf, " ");
  char *args = strtok(NULL, "");
  int fd = c->fd;

  if (!cmd) {
    ipc_send(fd, "ERR: empty command\n");
    ipc_client_start_write(c);
    return;
  }

  if (strcmp(cmd, "workspaces") == 0) {
    cmd_workspaces(fd);
  } else if (strcmp(cmd, "workspace") == 0) {
    // Handle "workspace list" and "workspace set N"
    if (!args) {
      ipc_send(fd, "ERR: usage: workspace list | workspace set N\n");
    } else if (strcmp(args, "list") == 0) {
      cmd_workspaces(fd);
    } else if (strncmp(args, "set ", 4) == 0) {
      if (locked) {
        ipc_send(fd, "ERR: locked\n");
      } else {
        cmd_workspace_set(fd, args + 4);
      }
    } else {
      // Try direct number
      if (locked) {
        ipc_send(fd, "ERR: locked\n");
      } else {
        cmd_workspace_set(fd, args);
      }
    }
  } else if (strcmp(cmd, "monitors") == 0) {
    cmd_monitors(fd);
  } else if (strcmp(cmd, "clients") == 0) {
    cmd_clients(fd);
  } else if (strcmp(cmd, "apps") == 0) {
    cmd_apps(fd);
  } else if (strcmp(cmd, "open") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_open(fd, args);
    }
  } else if (strcmp(cmd, "close") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_close(fd, args);
    }
  } else if (strcmp(cmd, "focus") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_focus(fd, args);
    }
  } else if (strcmp(cmd, "show-focus") == 0) {
    cmd_show_focus(fd);
  } else {
    ipc_send(fd, "ERR: unknown command\n");
  }

  ipc_client_start_write(c);
}

/* ========================================================================== */
/*                             COMMAND LOGIC                                  */
/* ========================================================================== */

static void cmd_workspaces(int fd) {
  ipc_send(fd, "[");
  Monitor *m;
  int first = 1;
  char buf[512];

  wl_list_for_each(m, &mons, link) {
    for (int i = 0; i < TAGCOUNT; i++) {
      unsigned int mask = 1 << i;
      int has_clients = 0;
      Client *c;
      wl_list_for_each(c, &clients, link) {
        if (c->mon == m && (c->tags & mask)) {
          has_clients = 1;
          break;
        }
      }

      int is_viewed = (m->tagset[m->seltags] & mask) ? 1 : 0;

      if (has_clients || is_viewed) {
        if (!first)
          ipc_send(fd, ",");
        first = 0;
        snprintf(buf, sizeof(buf),
                 "{\"id\":%d,\"name\":\"%d\",\"monitor\":\"%s\",\"active\":%s}",
                 i + 1, i + 1, m->wlr_output->name,
                 is_viewed ? "true" : "false");
        ipc_send(fd, buf);
      }
    }
  }
  ipc_send(fd, "]\n");
}

static void cmd_workspace_set(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: missing workspace number\n");
    return;
  }

  int ws = atoi(args);
  if (ws < 1 || ws > TAGCOUNT) {
    ipc_send(fd, "ERR: invalid workspace (1-10)\n");
    return;
  }

  // Switch to workspace
  Arg a = {.ui = 1 << (ws - 1)};
  view(&a);

  ipc_send(fd, "OK\n");
}

static void cmd_monitors(int fd) {
  ipc_send(fd, "[");
  Monitor *m;
  int first = 1;
  char buf[512];

  wl_list_for_each(m, &mons, link) {
    if (!first)
      ipc_send(fd, ",");
    first = 0;
    snprintf(buf, sizeof(buf),
             "{\"name\":\"%s\",\"width\":%d,\"height\":%d,\"refresh\":%d,"
             "\"scale\":%f,\"focused\":%s}",
             m->wlr_output->name, m->wlr_output->width, m->wlr_output->height,
             m->wlr_output->refresh, m->wlr_output->scale,
             m == selmon ? "true" : "false");
    ipc_send(fd, buf);
  }
  ipc_send(fd, "]\n");
}

static void cmd_clients(int fd) {
  ipc_send(fd, "[");
  Client *c;
  int first = 1;

  wl_list_for_each(c, &clients, link) {
    if (!first)
      ipc_send(fd, ",");
    first = 0;

    int ws = 0;
    for (int i = 0; i < TAGCOUNT; i++) {
      if (c->tags & (1 << i)) {
        ws = i + 1;
        break;
      }
    }

    /* Titles/appids are controlled by the graphical clients: escape them
     * and size the object exactly so truncation cannot break the JSON. */
    char *etitle = json_escape(client_get_title(c));
    char *eappid = json_escape(client_get_appid(c));
    char *obj = NULL;
    if (etitle && eappid) {
      obj = ipc_asprintf(
          "{\"id\":\"0x%lx\",\"title\":\"%s\",\"appid\":\"%s\","
          "\"workspace\":%d,\"floating\":%s,\"fullscreen\":%s}",
          (unsigned long)c, etitle, eappid, ws,
          c->isfloating ? "true" : "false",
          c->isfullscreen ? "true" : "false");
    }
    free(etitle);
    free(eappid);
    if (obj) {
      ipc_send(fd, obj);
      free(obj);
    } else {
      ipc_send(fd, "{}");
    }
  }
  ipc_send(fd, "]\n");
}

static void cmd_apps(int fd) {
  const char *cache = ipc_get_apps_cache();
  if (cache)
    ipc_send(fd, cache);
  else
    ipc_send(fd, "[]\n");
}

static void cmd_open(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: missing app name\n");
    return;
  }

  char *cmd_to_run = NULL;
  for (size_t i = 0; i < cfg.apps_count; i++) {
    if (strcmp(cfg.apps[i].name, args) == 0) {
      cmd_to_run = cfg.apps[i].command;
      break;
    }
  }

  if (!cmd_to_run) {
    ipc_send(fd, "ERR: app not configured\n");
    return;
  }

  // Double-fork pattern to completely detach child process
  pid_t pid = fork();
  if (pid == 0) {
    // First child - fork again and exit immediately
    if (fork() == 0) {
      // Grandchild - this is the actual process that will run the command
      setsid();

      // Close all file descriptors except stdin/stdout/stderr
      int max_fd = sysconf(_SC_OPEN_MAX);
      for (int i = 3; i < max_fd; i++) {
        close(i);
      }

      // Redirect stdout to stderr
      dup2(STDERR_FILENO, STDOUT_FILENO);

      execl("/bin/sh", "/bin/sh", "-c", cmd_to_run, NULL);
      _exit(1);
    }
    // First child exits immediately, orphaning grandchild
    _exit(0);
  } else if (pid > 0) {
    // Parent - wait for first child to exit (fast)
    waitpid(pid, NULL, 0);
  }

  ipc_send(fd, "OK\n");
}

static void cmd_close(int fd, char *args) {
  Client *c = ipc_find_client(args);
  if (!c) {
    ipc_send(fd, "ERR: client not found\n");
    return;
  }
  client_send_close(c);
  ipc_send(fd, "OK\n");
}

static void cmd_focus(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: missing arg\n");
    return;
  }
  if (strcmp(args, "next") == 0) {
    Arg a = {.i = +1};
    focusstack(&a);
    ipc_send(fd, "OK\n");
  } else if (strcmp(args, "prev") == 0) {
    Arg a = {.i = -1};
    focusstack(&a);
    ipc_send(fd, "OK\n");
  } else {
    Client *c = ipc_find_client(args);
    if (c) {
      focusclient(c, 1);
      ipc_send(fd, "OK\n");
    } else {
      ipc_send(fd, "ERR: client not found\n");
    }
  }
}

static void cmd_show_focus(int fd) {
  Client *c = focustop(selmon);
  if (!c) {
    ipc_send(fd, "{}\n");
    return;
  }

  char *etitle = json_escape(client_get_title(c));
  char *eappid = json_escape(client_get_appid(c));
  char *buf = NULL;
  if (etitle && eappid) {
    int ws = 0;
    for (int i = 0; i < TAGCOUNT; i++) {
      if (c->tags & (1 << i)) {
        ws = i + 1;
        break;
      }
    }
    buf = ipc_asprintf(
        "{\"title\":\"%s\",\"appid\":\"%s\",\"geometry\":{\"x\":%d,\"y\":%d,"
        "\"width\":%d,\"height\":%d},\"tags\":%d,\"workspace\":%d,"
        "\"monitor\":\"%s\",\"floating\":%s,\"fullscreen\":%s}\n",
        etitle, eappid, c->geom.x, c->geom.y, c->geom.width, c->geom.height,
        c->tags, ws, c->mon ? c->mon->wlr_output->name : "none",
        c->isfloating ? "true" : "false",
        c->isfullscreen ? "true" : "false");
  }
  free(etitle);
  free(eappid);
  if (buf) {
    ipc_send(fd, buf);
    free(buf);
  } else {
    ipc_send(fd, "{}\n");
  }
}
