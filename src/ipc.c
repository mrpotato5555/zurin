#define _GNU_SOURCE

#include "ipc.h"
#include "zurin.h"
#include "inject.h"
#include "screenshot.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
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

/** Protocol version reported by `version`/`status` (bumped on breaking
 *  command or event changes). */
#define IPC_PROTOCOL_VERSION 2

/** Additive feature flags advertised by `version`/`status` so clients (zmcp)
 *  can enable functionality without guessing from the protocol number. */
#define IPC_CAPABILITIES                                                       \
  "\"show_focus_id\",\"status_locked\",\"clients_monitor\","                  \
  "\"clients_focused\",\"events_config\",\"events_layout\",\"events_gaps\","  \
  "\"events_opacity\",\"events_move\",\"workspaces_all\","                    \
  "\"screenshot_file\",\"wallpaper\",\"persistent\",\"input\""

/** Event classes selectable by `subscribe <event...>`. */
enum {
  IPC_EV_WORKSPACE = 1u << 0,
  IPC_EV_FOCUS = 1u << 1,
  IPC_EV_OPEN = 1u << 2,
  IPC_EV_CLOSE = 1u << 3,
  IPC_EV_TITLE = 1u << 4,
  IPC_EV_URGENT = 1u << 5,
  IPC_EV_STATE = 1u << 6,
  IPC_EV_MODE = 1u << 7,
  IPC_EV_MONITOR = 1u << 8,
  IPC_EV_CONFIG = 1u << 9,
  IPC_EV_LAYOUT = 1u << 10,
  IPC_EV_GAPS = 1u << 11,
  IPC_EV_OPACITY = 1u << 12,
  IPC_EV_MOVE = 1u << 13,
};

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
  int subscribed;               /**< 1 = streaming events, connection stays open */
  int persistent;               /**< 1 = opt-in: stays open for more commands */
  uint32_t events_filter;       /**< Event bitmask; 0 = all events */
} IpcClient;

static char *apps_cache = NULL;
/** Number of clients with `subscribed` set (fast broadcast short-circuit). */
static size_t subscriber_count = 0;

static int ipc_handle_connection(int fd, uint32_t mask, void *data);
static int ipc_client_read(int fd, uint32_t mask, void *data);
static int ipc_client_write(int fd, uint32_t mask, void *data);
static int ipc_client_timeout(void *data);
static IpcClient *ipc_client_new(int fd);
static void ipc_client_free(IpcClient *c);
static void ipc_client_start_write(IpcClient *c);
static int ipc_client_append_reply(IpcClient *c, const char *data);
static void ipc_process_command(IpcClient *c);
static void ipc_broadcast(uint32_t type, const char *json);

void ipc_invalidate_apps_cache(void) {
  free(apps_cache);
  apps_cache = NULL;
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
  return apps_cache;
}

/* ========================================================================== */
/*                             COMMAND HANDLERS                               */
/* ========================================================================== */

static void cmd_workspaces(int fd);
static void cmd_workspaces_all(int fd);
static void cmd_workspace_set(int fd, char *args);
static void cmd_monitors(int fd);
static void cmd_clients(int fd);
static void cmd_apps(int fd);
static void cmd_open(int fd, char *args);
static void cmd_close(int fd, char *args);
static void cmd_focus(int fd, char *args);
static void cmd_show_focus(int fd);
static void cmd_version(int fd);
static void cmd_status(int fd);
static void cmd_get(int fd, char *args);
static void cmd_dispatch(int fd, char *args);
static void cmd_spawn(int fd, char *args);
static void cmd_reload(int fd);
static void cmd_gaps(int fd, char *args);
static void cmd_opacity(int fd, char *args);
static void cmd_move(int fd, char *args);
static void cmd_monitor(int fd, char *args);
static void cmd_screenshot(int fd, char *args);
static void cmd_wallpaper(int fd, char *args);
static void cmd_type(int fd, char *args);
static void cmd_key(int fd, char *args);
static void cmd_pointer(int fd, char *args);
static void cmd_subscribe(IpcClient *c, char *args);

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

/**
 * @brief Cut `args` into whitespace-separated tokens without strtok().
 *
 * strtok() keeps global state, so a handler that parsed a command and then
 * called another parser (or a helper that used strtok) silently lost its
 * position. These helpers advance a caller-owned cursor instead.
 *
 * @param cursor current position; updated past the returned token
 * @return the next token, or NULL when the input is exhausted
 */
static char *ipc_token_next(char **cursor) {
  if (!cursor || !*cursor)
    return NULL;
  char *p = *cursor;
  while (*p == ' ' || *p == '\t')
    p++;
  if (!*p) {
    *cursor = p;
    return NULL;
  }
  char *token = p;
  while (*p && *p != ' ' && *p != '\t')
    p++;
  if (*p) {
    *p = '\0';
    p++;
  }
  *cursor = p;
  return token;
}

/**
 * @brief Return the rest of `args` as one trimmed string.
 *
 * Keeps the old `strtok(NULL, "")` semantics for arguments that may contain
 * spaces.
 */
static char *ipc_args_rest(char **cursor) {
  if (!cursor || !*cursor)
    return NULL;
  char *p = *cursor;
  while (*p == ' ' || *p == '\t')
    p++;
  *cursor = p + strlen(p);
  return *p ? p : NULL;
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

/* ========================================================================== */
/*                            EVENT BROADCASTING                              */
/* ========================================================================== */

int ipc_has_subscribers(void) { return subscriber_count > 0; }

/** Queue one JSON event line to every matching subscriber. */
static void ipc_broadcast(uint32_t type, const char *json) {
  if (subscriber_count == 0)
    return;

  IpcClient *c, *tmp;
  wl_list_for_each_safe(c, tmp, &ipc_clients, link) {
    if (!c->subscribed)
      continue;
    if (c->events_filter && !(c->events_filter & type))
      continue;
    if (ipc_client_append_reply(c, json) < 0 ||
        ipc_client_append_reply(c, "\n") < 0) {
      ipc_client_free(c);
      continue;
    }
    if (c->reading)
      ipc_client_start_write(c);
  }
}

/** Map an event name to its subscribe filter bit. */
static uint32_t event_type_for(const char *event) {
  if (strcmp(event, "client_focused") == 0)
    return IPC_EV_FOCUS;
  if (strcmp(event, "client_opened") == 0)
    return IPC_EV_OPEN;
  if (strcmp(event, "client_closed") == 0)
    return IPC_EV_CLOSE;
  if (strcmp(event, "client_title") == 0)
    return IPC_EV_TITLE;
  if (strcmp(event, "client_urgent") == 0)
    return IPC_EV_URGENT;
  return 0;
}

void ipc_emit_workspace(Monitor *m) {
  if (!ipc_has_subscribers() || !m)
    return;
  uint32_t tags = m->tagset[m->seltags];
  int ws = 0;
  for (int i = 0; i < TAGCOUNT; i++) {
    if (tags & (1u << i)) {
      ws = i + 1;
      break;
    }
  }
  char *obj = ipc_asprintf(
      "{\"event\":\"workspace_changed\",\"monitor\":\"%s\",\"workspace\":%d}",
      m->wlr_output->name, ws);
  if (obj) {
    ipc_broadcast(IPC_EV_WORKSPACE, obj);
    free(obj);
  }
}

void ipc_emit_client(const char *event, Client *c) {
  uint32_t type = event_type_for(event);
  if (!type || !ipc_has_subscribers() || !c)
    return;
  char *etitle = json_escape(client_get_title(c));
  char *eappid = json_escape(client_get_appid(c));
  char *obj = ipc_asprintf(
      "{\"event\":\"%s\",\"id\":\"0x%lx\",\"title\":\"%s\",\"appid\":\"%s\"}",
      event, (unsigned long)c, etitle ? etitle : "", eappid ? eappid : "");
  free(etitle);
  free(eappid);
  if (obj) {
    ipc_broadcast(type, obj);
    free(obj);
  }
}

void ipc_emit_close(Client *c) {
  if (!ipc_has_subscribers() || !c)
    return;
  /* Only the pointer id: titles may already be gone during destruction. */
  char *obj = ipc_asprintf("{\"event\":\"client_closed\",\"id\":\"0x%lx\"}",
                           (unsigned long)c);
  if (obj) {
    ipc_broadcast(IPC_EV_CLOSE, obj);
    free(obj);
  }
}

void ipc_emit_client_state(Client *c) {
  if (!ipc_has_subscribers() || !c)
    return;
  char *obj = ipc_asprintf(
      "{\"event\":\"client_state\",\"id\":\"0x%lx\",\"floating\":%s,"
      "\"fullscreen\":%s,\"fakefullscreen\":%s,\"sticky\":%s}",
      (unsigned long)c, c->isfloating ? "true" : "false",
      c->isfullscreen ? "true" : "false",
      c->isfakefullscreen ? "true" : "false", c->sticky ? "true" : "false");
  if (obj) {
    ipc_broadcast(IPC_EV_STATE, obj);
    free(obj);
  }
}

void ipc_emit_mode(const char *name) {
  if (!ipc_has_subscribers())
    return;
  char *obj = ipc_asprintf("{\"event\":\"mode_changed\",\"mode\":\"%s\"}",
                           name ? name : "default");
  if (obj) {
    ipc_broadcast(IPC_EV_MODE, obj);
    free(obj);
  }
}

void ipc_emit_monitor(const char *event, Monitor *m) {
  if (!ipc_has_subscribers() || !m)
    return;
  char *obj = ipc_asprintf("{\"event\":\"%s\",\"name\":\"%s\"}", event,
                           m->wlr_output->name);
  if (obj) {
    ipc_broadcast(IPC_EV_MONITOR, obj);
    free(obj);
  }
}

/** Emitted after a successful config reload (IPC `reload`). */
void ipc_emit_config_reloaded(void) {
  if (!ipc_has_subscribers())
    return;
  ipc_broadcast(IPC_EV_CONFIG, "{\"event\":\"config_reloaded\"}");
}

/** Emitted when a monitor's active layout changes. */
void ipc_emit_layout(Monitor *m) {
  if (!ipc_has_subscribers() || !m)
    return;
  char *obj = ipc_asprintf(
      "{\"event\":\"layout_changed\",\"layout\":\"%s\",\"monitor\":\"%s\"}",
      (m->lt[m->sellt]) ? m->lt[m->sellt]->symbol : "", m->wlr_output->name);
  if (obj) {
    ipc_broadcast(IPC_EV_LAYOUT, obj);
    free(obj);
  }
}

/** Emitted after runtime gaps changes (`gaps set` / `gaps reset`). */
void ipc_emit_gaps(void) {
  if (!ipc_has_subscribers())
    return;
  char *obj = ipc_asprintf("{\"event\":\"gaps_changed\",\"in\":%d,\"out\":%d}",
                           cfg.appearance.gaps_in, cfg.appearance.gaps_out);
  if (obj) {
    ipc_broadcast(IPC_EV_GAPS, obj);
    free(obj);
  }
}

/** Emitted when a window's opacity override changes. */
void ipc_emit_opacity(Client *c) {
  if (!ipc_has_subscribers() || !c)
    return;
  char *obj = ipc_asprintf(
      "{\"event\":\"client_opacity\",\"id\":\"0x%lx\",\"opacity\":%.3f,"
      "\"override\":%s}",
      (unsigned long)c, client_effective_opacity(c, c == focustop(c->mon)),
      c->has_opacity ? "true" : "false");
  if (obj) {
    ipc_broadcast(IPC_EV_OPACITY, obj);
    free(obj);
  }
}

/** Emitted when a window changes workspace and/or monitor. */
void ipc_emit_client_moved(Client *c) {
  if (!ipc_has_subscribers() || !c || !c->mon)
    return;
  int ws = 0;
  for (int i = 0; i < TAGCOUNT; i++) {
    if (c->tags & (1u << i)) {
      ws = i + 1;
      break;
    }
  }
  char *obj =
      ipc_asprintf("{\"event\":\"client_moved\",\"id\":\"0x%lx\","
                   "\"workspace\":%d,\"monitor\":\"%s\"}",
                   (unsigned long)c, ws, c->mon->wlr_output->name);
  if (obj) {
    ipc_broadcast(IPC_EV_MOVE, obj);
    free(obj);
  }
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
  if (c->subscribed && subscriber_count > 0)
    subscriber_count--;
  wl_list_remove(&c->link);
  free(c->reply);
  free(c);
}

/**
 * @brief Return a subscribed client to idle after its reply drained.
 *
 * Subscribers keep their connection open: once the pending events are sent,
 * the socket goes back to READABLE (to notice EOF) with no timeout.
 */
static void ipc_client_idle(IpcClient *c) {
  free(c->reply);
  c->reply = NULL;
  c->reply_len = 0;
  c->reply_sent = 0;
  c->len = 0; /* ready for the next command (persistent clients) */
  c->reading = 1;
  if (c->src) {
    wl_event_source_remove(c->src);
    c->src = NULL;
  }
  c->src = wl_event_loop_add_fd(ipc_loop, c->fd, WL_EVENT_READABLE,
                                ipc_client_read, c);
  if (!c->src)
    ipc_client_free(c);
  else if (c->timer)
    wl_event_source_timer_update(c->timer,
                                 c->subscribed ? 0 : IPC_TIMEOUT_MS);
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
  if (c->subscribed || c->persistent) {
    ipc_client_idle(c);
    return;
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

  /* Re-arm the timeout: the peer must drain the reply within 5s. Subscribers
   * stay connected indefinitely, so their timer stays disabled. */
  if (c->timer) {
    if (c->subscribed)
      wl_event_source_timer_update(c->timer, 0);
    else
      wl_event_source_timer_update(c->timer, IPC_TIMEOUT_MS);
  }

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
  if (c->subscribed)
    return 0; /* streaming clients have no idle timeout */
  if (c->persistent && c->reading) {
    /* Idle persistent connection: silently retire it (the client simply
     * opens a new one on the next command). */
    ipc_client_free(c);
    return 0;
  }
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
    if (args && strcmp(args, "all") == 0)
      cmd_workspaces_all(fd);
    else
      cmd_workspaces(fd);
  } else if (strcmp(cmd, "workspace") == 0) {
    // Handle "workspace list", "workspace set N", "workspace next|prev"
    if (!args) {
      ipc_send(fd, "ERR: usage: workspace list | set N | next | prev\n");
    } else if (strcmp(args, "list") == 0) {
      cmd_workspaces(fd);
    } else if (strcmp(args, "next") == 0 || strcmp(args, "prev") == 0) {
      if (locked) {
        ipc_send(fd, "ERR: locked\n");
      } else {
        Arg a = {0};
        if (args[0] == 'n')
          view_next(&a);
        else
          view_prev(&a);
        ipc_send(fd, "OK\n");
      }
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
  } else if (strcmp(cmd, "version") == 0) {
    cmd_version(fd);
  } else if (strcmp(cmd, "status") == 0) {
    cmd_status(fd);
  } else if (strcmp(cmd, "get") == 0) {
    cmd_get(fd, args);
  } else if (strcmp(cmd, "dispatch") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_dispatch(fd, args);
    }
  } else if (strcmp(cmd, "spawn") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_spawn(fd, args);
    }
  } else if (strcmp(cmd, "reload") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_reload(fd);
    }
  } else if (strcmp(cmd, "gaps") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_gaps(fd, args);
    }
  } else if (strcmp(cmd, "opacity") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_opacity(fd, args);
    }
  } else if (strcmp(cmd, "move") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_move(fd, args);
    }
  } else if (strcmp(cmd, "monitor") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_monitor(fd, args);
    }
  } else if (strcmp(cmd, "screenshot") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_screenshot(fd, args);
    }
  } else if (strcmp(cmd, "wallpaper") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_wallpaper(fd, args);
    }
  } else if (strcmp(cmd, "type") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_type(fd, args);
    }
  } else if (strcmp(cmd, "key") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_key(fd, args);
    }
  } else if (strcmp(cmd, "pointer") == 0) {
    if (locked) {
      ipc_send(fd, "ERR: locked\n");
    } else {
      cmd_pointer(fd, args);
    }
  } else if (strcmp(cmd, "persistent") == 0) {
    /* Opt-in connection mode: sequential commands, one reply line each,
       idled out after 5s of inactivity. */
    c->persistent = 1;
    ipc_send(fd, "OK\n");
  } else if (strcmp(cmd, "subscribe") == 0) {
    cmd_subscribe(c, args);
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

static void cmd_workspaces_all(int fd) {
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

      if (!first)
        ipc_send(fd, ",");
      first = 0;
      snprintf(buf, sizeof(buf),
               "{\"id\":%d,\"name\":\"%d\",\"monitor\":\"%s\",\"active\":%s,"
               "\"occupied\":%s}",
               i + 1, i + 1, m->wlr_output->name,
               (m->tagset[m->seltags] & mask) ? "true" : "false",
               has_clients ? "true" : "false");
      ipc_send(fd, buf);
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
          "\"workspace\":%d,\"monitor\":\"%s\",\"focused\":%s,"
          "\"floating\":%s,\"fullscreen\":%s,\"fakefullscreen\":%s,"
          "\"sticky\":%s,\"pip\":%s}",
          (unsigned long)c, etitle, eappid, ws,
          c->mon ? c->mon->wlr_output->name : "none",
          (c->mon && c == focustop(c->mon)) ? "true" : "false",
          c->isfloating ? "true" : "false",
          c->isfullscreen ? "true" : "false",
          c->isfakefullscreen ? "true" : "false",
          c->sticky ? "true" : "false", c->pip ? "true" : "false");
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

/** Detach and run a shell command (used by `open` and `spawn`). */
static void ipc_spawn_command(const char *cmd) {
  if (!cmd || !*cmd)
    return;
  pid_t pid = fork();
  if (pid == 0) {
    if (fork() == 0) {
      setsid();
      int max_fd = sysconf(_SC_OPEN_MAX);
      for (int i = 3; i < max_fd; i++)
        close(i);
      dup2(STDERR_FILENO, STDOUT_FILENO);
      execl("/bin/sh", "/bin/sh", "-c", cmd, NULL);
      _exit(1);
    }
    _exit(0);
  } else if (pid > 0) {
    waitpid(pid, NULL, 0);
  }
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

  ipc_spawn_command(cmd_to_run);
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
  } else if (strcmp(args, "left") == 0 || strcmp(args, "right") == 0 ||
             strcmp(args, "up") == 0 || strcmp(args, "down") == 0) {
    Arg a = {.i = 0};
    if (args[0] == 'l')
      a.i = WLR_DIRECTION_LEFT;
    else if (args[0] == 'r')
      a.i = WLR_DIRECTION_RIGHT;
    else if (args[0] == 'u')
      a.i = WLR_DIRECTION_UP;
    else
      a.i = WLR_DIRECTION_DOWN;
    focusdir(&a);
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
        "{\"id\":\"0x%lx\",\"title\":\"%s\",\"appid\":\"%s\","
        "\"geometry\":{\"x\":%d,\"y\":%d,"
        "\"width\":%d,\"height\":%d},\"tags\":%d,\"workspace\":%d,"
        "\"monitor\":\"%s\",\"floating\":%s,\"fullscreen\":%s}\n",
        (unsigned long)c, etitle, eappid, c->geom.x, c->geom.y, c->geom.width,
        c->geom.height, c->tags, ws,
        c->mon ? c->mon->wlr_output->name : "none",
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

/* ========================================================================== */
/*                        DYNAMIC CONTROL COMMANDS                            */
/* ========================================================================== */

static void cmd_version(int fd) {
  char *buf = ipc_asprintf(
      "{\"version\":\"%s\",\"protocol\":%d,\"capabilities\":[%s]}\n",
      VERSION, IPC_PROTOCOL_VERSION, IPC_CAPABILITIES);
  if (buf) {
    ipc_send(fd, buf);
    free(buf);
  }
}

static void cmd_status(int fd) {
  char *econf = json_escape(cfg.config_path ? cfg.config_path : "");
  char *buf = ipc_asprintf(
      "{\"version\":\"%s\",\"protocol\":%d,\"capabilities\":[%s],"
      "\"locked\":%s,\"mode\":\"%s\",\"layout\":\"%s\","
      "\"gaps\":{\"in\":%d,\"out\":%d},\"border\":%d,\"config\":\"%s\","
      "\"monitors\":%d,\"clients\":%d}\n",
      VERSION, IPC_PROTOCOL_VERSION, IPC_CAPABILITIES,
      locked ? "true" : "false",
      cfg.active_submap ? cfg.active_submap->name : "default",
      (selmon && selmon->lt[selmon->sellt]) ? selmon->lt[selmon->sellt]->symbol
                                            : "",
      cfg.appearance.gaps_in, cfg.appearance.gaps_out, (int)cfg.borderpx,
      econf ? econf : "", wl_list_length(&mons), wl_list_length(&clients));
  free(econf);
  if (buf) {
    ipc_send(fd, buf);
    free(buf);
  } else {
    ipc_send(fd, "{}\n");
  }
}

static void cmd_get(int fd, char *args) {
  char *cursor = args;
  char *key = ipc_token_next(&cursor);
  char *rest = ipc_args_rest(&cursor);
  if (!key) {
    ipc_send(fd, "ERR: usage: get mode|gaps|layout|border|opacity [id]\n");
    return;
  }

  char *buf = NULL;
  if (strcmp(key, "mode") == 0) {
    buf = ipc_asprintf("{\"mode\":\"%s\"}\n",
                       cfg.active_submap ? cfg.active_submap->name : "default");
  } else if (strcmp(key, "gaps") == 0) {
    buf = ipc_asprintf("{\"in\":%d,\"out\":%d}\n", cfg.appearance.gaps_in,
                       cfg.appearance.gaps_out);
  } else if (strcmp(key, "layout") == 0) {
    buf = ipc_asprintf("{\"layout\":\"%s\"}\n",
                       (selmon && selmon->lt[selmon->sellt])
                           ? selmon->lt[selmon->sellt]->symbol
                           : "");
  } else if (strcmp(key, "border") == 0) {
    buf = ipc_asprintf("{\"border\":%d}\n", (int)cfg.borderpx);
  } else if (strcmp(key, "opacity") == 0) {
    Client *c = (!rest || strcmp(rest, "active") == 0) ? focustop(selmon)
                                                       : ipc_find_client(rest);
    if (!c) {
      ipc_send(fd, "ERR: client not found\n");
      return;
    }
    buf = ipc_asprintf(
        "{\"id\":\"0x%lx\",\"opacity\":%.3f,\"override\":%s}\n",
        (unsigned long)c,
        client_effective_opacity(c, c == focustop(c->mon)),
        c->has_opacity ? "true" : "false");
  } else {
    ipc_send(fd, "ERR: unknown key\n");
    return;
  }

  if (buf) {
    ipc_send(fd, buf);
    free(buf);
  }
}

static void cmd_dispatch(int fd, char *args) {
  if (!args || !*args) {
    ipc_send(fd, "ERR: usage: dispatch <action> [args]\n");
    return;
  }

  void (*func)(const Arg *) = NULL;
  Arg arg;
  char errbuf[256];
  if (action_parse(args, &func, &arg, errbuf, sizeof(errbuf)) < 0) {
    char *msg = ipc_asprintf("ERR: %s\n", errbuf);
    if (msg) {
      ipc_send(fd, msg);
      free(msg);
    } else {
      ipc_send(fd, "ERR: bad action\n");
    }
    return;
  }

  if (func)
    func(&arg);
  action_free_arg(func, &arg);
  ipc_send(fd, "OK\n");
}

static void cmd_spawn(int fd, char *args) {
  if (!args || !*args) {
    ipc_send(fd, "ERR: usage: spawn <command>\n");
    return;
  }
  ipc_spawn_command(args);
  ipc_send(fd, "OK\n");
}

static void cmd_reload(int fd) {
  if (config_load(cfg.config_path) < 0) {
    ipc_send(fd, "ERR: config reload failed (see log)\n");
    return;
  }
  config_reapply_all();
  reload_wallpaper();
  printstatus();
  ipc_emit_config_reloaded();
  ipc_send(fd, "OK\n");
}

static void cmd_gaps(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: usage: gaps set <in> <out> | gaps reset\n");
    return;
  }
  if (strcmp(args, "reset") == 0) {
    cfg.appearance.gaps_in = cfg.appearance.gaps_in_saved;
    cfg.appearance.gaps_out = cfg.appearance.gaps_out_saved;
  } else {
    int in = 0, out = 0;
    if (sscanf(args, "set %d %d", &in, &out) != 2 || in < 0 || out < 0) {
      ipc_send(fd, "ERR: usage: gaps set <in> <out> | gaps reset\n");
      return;
    }
    cfg.appearance.gaps_in = in;
    cfg.appearance.gaps_out = out;
  }

  Monitor *m;
  wl_list_for_each(m, &mons, link)
    arrange(m);
  ipc_emit_gaps();
  ipc_send(fd, "OK\n");
}

static void cmd_opacity(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: usage: opacity <id|active> <0.0-1.0> | opacity reset <id>\n");
    return;
  }

  char *cursor = args;
  char *target = ipc_token_next(&cursor);
  char *value = ipc_args_rest(&cursor);
  int reset = 0;
  if (target && strcmp(target, "reset") == 0) {
    reset = 1;
    target = value;
    value = NULL;
  }
  if (!target) {
    ipc_send(fd, "ERR: usage: opacity <id|active> <0.0-1.0> | opacity reset <id>\n");
    return;
  }

  Client *c = strcmp(target, "active") == 0 ? focustop(selmon)
                                            : ipc_find_client(target);
  if (!c) {
    ipc_send(fd, "ERR: client not found\n");
    return;
  }

  if (reset) {
    c->has_opacity = 0;
  } else {
    char *end = NULL;
    double v = value ? strtod(value, &end) : -1.0;
    if (!value || end == value || *end != '\0' || v < 0.0 || v > 1.0) {
      ipc_send(fd, "ERR: opacity value must be between 0.0 and 1.0\n");
      return;
    }
    c->has_opacity = 1;
    c->opacity = (float)v;
  }
  client_update_opacity(c, c == focustop(c->mon));
  ipc_emit_opacity(c);
  ipc_send(fd, "OK\n");
}

static void cmd_move(int fd, char *args) {
  char *id = args ? strtok(args, " ") : NULL;
  char *monname = strtok(NULL, "");
  if (!id || !monname) {
    ipc_send(fd, "ERR: usage: move <id> <monitor>\n");
    return;
  }

  Client *c = ipc_find_client(id);
  if (!c) {
    ipc_send(fd, "ERR: client not found\n");
    return;
  }
  Monitor *m = monitor_by_name(monname);
  if (!m) {
    ipc_send(fd, "ERR: monitor not found\n");
    return;
  }
  setmon(c, m, 0);
  ipc_send(fd, "OK\n");
}

static void cmd_monitor(int fd, char *args) {
  if (!args || strncmp(args, "focus ", 6) != 0) {
    ipc_send(fd, "ERR: usage: monitor focus <name>\n");
    return;
  }
  Monitor *m = monitor_by_name(args + 6);
  if (!m) {
    ipc_send(fd, "ERR: monitor not found\n");
    return;
  }
  selmon = m;
  focusclient(focustop(m), 1);
  ipc_send(fd, "OK\n");
}

static void cmd_screenshot(int fd, char *args) {
  int mode;
  char *rest = NULL;

  if (args && strncmp(args, "region", 6) == 0) {
    mode = SCREENSHOT_REGION;
    rest = args + 6;
  } else if (args && strncmp(args, "window", 6) == 0) {
    mode = SCREENSHOT_WINDOW;
    rest = args + 6;
  } else if (args && strncmp(args, "output", 6) == 0) {
    mode = SCREENSHOT_OUTPUT;
    rest = args + 6;
  } else {
    ipc_send(fd, "ERR: usage: screenshot region|window|output [file <path>]\n");
    return;
  }

  /* Optional `file <path>` target (empty/absent = clipboard). */
  char *path = NULL;
  if (rest) {
    while (*rest == ' ')
      rest++;
    if (*rest) {
      if (strncmp(rest, "file ", 5) != 0) {
        ipc_send(fd, "ERR: usage: screenshot region|window|output [file <path>]\n");
        return;
      }
      path = rest + 5;
      while (*path == ' ')
        path++;
      if (!*path) {
        ipc_send(fd, "ERR: missing file path\n");
        return;
      }
    }
  }

  Arg a = {.i = mode};
  if (path)
    screenshot_take_to_file(&a, path);
  else
    screenshot_take(&a);
  ipc_send(fd, "OK\n");
}

/** Map a zbg drawing-mode keyword to the config integer (or -1). */
static int wallpaper_mode_from(const char *name) {
  if (strcmp(name, "fill") == 0)
    return 0;
  if (strcmp(name, "fit") == 0)
    return 1;
  if (strcmp(name, "tile") == 0)
    return 2;
  if (strcmp(name, "center") == 0)
    return 3;
  return -1;
}

static void cmd_wallpaper(int fd, char *args) {
  if (!args || strncmp(args, "set ", 4) != 0) {
    ipc_send(fd, "ERR: usage: wallpaper set <path> [fill|fit|tile|center]\n");
    return;
  }
  char *path = args + 4;
  while (*path == ' ')
    path++;
  if (!*path) {
    ipc_send(fd, "ERR: usage: wallpaper set <path> [fill|fit|tile|center]\n");
    return;
  }

  /* The path may contain spaces: only treat a trailing keyword as the mode. */
  int mode = -1;
  char *last_space = strrchr(path, ' ');
  if (last_space) {
    int candidate = wallpaper_mode_from(last_space + 1);
    if (candidate >= 0) {
      mode = candidate;
      *last_space = '\0';
    }
  }
  while (path[0] && path[strlen(path) - 1] == ' ')
    path[strlen(path) - 1] = '\0';

  if (access(path, F_OK) != 0) {
    ipc_send(fd, "ERR: wallpaper file not found\n");
    return;
  }

  char *new_path = strdup(path);
  if (!new_path) {
    ipc_send(fd, "ERR: out of memory\n");
    return;
  }
  char *old = cfg.appearance.wallpaper_path;
  cfg.appearance.wallpaper_path = new_path;
  free(old);
  if (mode >= 0)
    cfg.appearance.wallpaper_mode = mode;

  /* Runtime-only change (a config reload reverts it), same as gaps set. */
  reload_wallpaper();
  ipc_send(fd, "OK\n");
}

/* ========================================================================== */
/*                          INPUT INJECTION (ZUR-11)                          */
/* ========================================================================== */

static void cmd_type(int fd, char *args) {
  if (!args || !*args) {
    ipc_send(fd, "ERR: usage: type <text>\n");
    return;
  }
  char err[192];
  if (inject_text(args, err, sizeof(err)) < 0) {
    char *msg = ipc_asprintf("ERR: %s\n", err);
    if (msg) {
      ipc_send(fd, msg);
      free(msg);
    } else {
      ipc_send(fd, "ERR: input failed\n");
    }
    return;
  }
  ipc_send(fd, "OK\n");
}

static void cmd_key(int fd, char *args) {
  if (!args || !*args) {
    ipc_send(fd, "ERR: usage: key <combo> (e.g. super+q, ctrl+shift+t, Return)\n");
    return;
  }
  char err[192];
  if (inject_key_combo(args, err, sizeof(err)) < 0) {
    char *msg = ipc_asprintf("ERR: %s\n", err);
    if (msg) {
      ipc_send(fd, msg);
      free(msg);
    } else {
      ipc_send(fd, "ERR: input failed\n");
    }
    return;
  }
  ipc_send(fd, "OK\n");
}

/** Parse one finite double; returns 0 on success. */
static int parse_double(const char *text, double *out) {
  if (!text)
    return -1;
  char *end = NULL;
  double value = strtod(text, &end);
  if (end == text || *end != '\0' || isnan(value) || isinf(value))
    return -1;
  *out = value;
  return 0;
}

static void cmd_pointer(int fd, char *args) {
  if (!args) {
    ipc_send(fd, "ERR: usage: pointer move <x> <y> | click [left|right|middle] "
                 "| scroll <lines|up|down>\n");
    return;
  }
  char *cursor = args;
  char *action = ipc_token_next(&cursor);

  if (action && strcmp(action, "move") == 0) {
    char *xs = ipc_token_next(&cursor);
    char *ys = ipc_token_next(&cursor);
    double x, y;
    if (parse_double(xs, &x) < 0 || parse_double(ys, &y) < 0) {
      ipc_send(fd, "ERR: usage: pointer move <x> <y>\n");
      return;
    }
    double out_x, out_y;
    inject_pointer_move(x, y, &out_x, &out_y);
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"x\":%.0f,\"y\":%.0f}\n", out_x, out_y);
    ipc_send(fd, buf);
    return;
  }

  if (action && strcmp(action, "click") == 0) {
    char *button = ipc_token_next(&cursor);
    char err[128];
    if (inject_pointer_click(button, err, sizeof(err)) < 0) {
      char *msg = ipc_asprintf("ERR: %s\n", err);
      if (msg) {
        ipc_send(fd, msg);
        free(msg);
      } else {
        ipc_send(fd, "ERR: click failed\n");
      }
      return;
    }
    ipc_send(fd, "OK\n");
    return;
  }

  if (action && strcmp(action, "scroll") == 0) {
    char *amount = ipc_token_next(&cursor);
    double lines;
    if (amount && strcmp(amount, "up") == 0)
      lines = -1;
    else if (amount && strcmp(amount, "down") == 0)
      lines = 1;
    else if (parse_double(amount, &lines) < 0 || lines < -100 || lines > 100) {
      ipc_send(fd, "ERR: usage: pointer scroll <lines|up|down>\n");
      return;
    }
    char err[128];
    if (inject_pointer_scroll(lines, err, sizeof(err)) < 0) {
      char *msg = ipc_asprintf("ERR: %s\n", err);
      if (msg) {
        ipc_send(fd, msg);
        free(msg);
      } else {
        ipc_send(fd, "ERR: scroll failed\n");
      }
      return;
    }
    ipc_send(fd, "OK\n");
    return;
  }

  ipc_send(fd, "ERR: usage: pointer move <x> <y> | click [left|right|middle] | "
               "scroll <lines|up|down>\n");
}

/** Map a subscribe filter name to its bit. `all` maps to 0 (no filter). */
static int event_bit(const char *name, uint32_t *bit) {
  if (strcmp(name, "all") == 0)
    *bit = 0;
  else if (strcmp(name, "workspace") == 0)
    *bit = IPC_EV_WORKSPACE;
  else if (strcmp(name, "focus") == 0)
    *bit = IPC_EV_FOCUS;
  else if (strcmp(name, "open") == 0)
    *bit = IPC_EV_OPEN;
  else if (strcmp(name, "close") == 0)
    *bit = IPC_EV_CLOSE;
  else if (strcmp(name, "title") == 0)
    *bit = IPC_EV_TITLE;
  else if (strcmp(name, "urgent") == 0)
    *bit = IPC_EV_URGENT;
  else if (strcmp(name, "state") == 0)
    *bit = IPC_EV_STATE;
  else if (strcmp(name, "mode") == 0)
    *bit = IPC_EV_MODE;
  else if (strcmp(name, "monitor") == 0)
    *bit = IPC_EV_MONITOR;
  else if (strcmp(name, "config") == 0)
    *bit = IPC_EV_CONFIG;
  else if (strcmp(name, "layout") == 0)
    *bit = IPC_EV_LAYOUT;
  else if (strcmp(name, "gaps") == 0)
    *bit = IPC_EV_GAPS;
  else if (strcmp(name, "opacity") == 0)
    *bit = IPC_EV_OPACITY;
  else if (strcmp(name, "move") == 0)
    *bit = IPC_EV_MOVE;
  else
    return -1;
  return 0;
}

static void cmd_subscribe(IpcClient *c, char *args) {
  uint32_t filter = 0;
  if (args && *args) {
    char *tok = strtok(args, ", ");
    while (tok) {
      uint32_t bit;
      if (event_bit(tok, &bit) < 0) {
        char *msg = ipc_asprintf("ERR: unknown event '%s'\n", tok);
        if (msg) {
          ipc_send(c->fd, msg);
          free(msg);
        } else {
          ipc_send(c->fd, "ERR: bad event\n");
        }
        return;
      }
      filter |= bit;
      tok = strtok(NULL, ", ");
    }
  }

  if (!c->subscribed) {
    c->subscribed = 1;
    subscriber_count++;
  }
  c->events_filter = filter;
  if (c->timer)
    wl_event_source_timer_update(c->timer, 0);
  ipc_send(c->fd, "OK subscribed\n");
}
