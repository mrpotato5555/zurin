#include "portal.h"
#include "screenshot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#if defined(HAVE_ELOGIND)
#include <elogind/systemd/sd-bus.h>
#elif defined(HAVE_BASU)
#include <basu/sd-bus.h>
#elif defined(HAVE_SYSTEMD)
#include <systemd/sd-bus.h>
#else
#error "No sd-bus implementation found (need elogind, basu, or systemd)"
#endif

#include <unistd.h>

/** Session currently waiting for a window pick (see portal_pick_*). */
static struct Session *pick_session;

/** Timeout (ms) before a consent menu is treated as cancelled. */
#define MENU_TIMEOUT_MS 30000

/** Maximum number of bytes fed to the picker's stdin (pipe holds 64 KiB). */
#define MENU_STDIN_MAX (32 * 1024)

/** Command line of the picker, copied before fork; owned by the child. */
static char menu_cmd[512];

#define MENU_ENTIRE_SCREEN "Entire screen \u2014 "
#define MENU_WINDOW "Window\u2026"
#define MENU_CANCEL "Cancel"

/* ========================================================================== */
/*                            Permission store                                */
/* ========================================================================== */

/** Name of a source for the permission store ("output"/"window"). */
static const char *source_name(enum SessionSource src) {
  return src == SOURCE_WINDOW ? "window" : "output";
}

/** Recursively create a directory path (best effort, 0700). */
static void mkdir_p(const char *path) {
  char tmp[1024];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      mkdir(tmp, 0700);
      *p = '/';
    }
  }
  mkdir(tmp, 0700);
}

/** Build the permission store path into buf; returns 0 or -1. */
static int permissions_path(char *buf, size_t len) {
  const char *state = getenv("XDG_STATE_HOME");
  char dir[1024];
  if (state && *state) {
    snprintf(dir, sizeof(dir), "%s/zurin", state);
  } else {
    const char *home = getenv("HOME");
    if (!home || !*home)
      return -1;
    snprintf(dir, sizeof(dir), "%s/.local/state/zurin", home);
  }
  snprintf(buf, len, "%s/portal-permissions", dir);
  return 0;
}

/** Return 1 if the app has an "always" grant for the given source. */
static int permission_lookup(const char *app_id, enum SessionSource src) {
  char path[1024];
  if (!app_id || permissions_path(path, sizeof(path)) < 0)
    return 0;

  FILE *f = fopen(path, "r");
  if (!f)
    return 0;

  char line[1024];
  int found = 0;
  while (fgets(line, sizeof(line), f)) {
    char *srcs = strchr(line, '\t');
    if (!srcs)
      continue;
    *srcs++ = '\0';
    char *grant = strchr(srcs, '\t');
    if (!grant)
      continue;
    *grant++ = '\0';
    size_t glen = strlen(grant);
    while (glen > 0 && (grant[glen - 1] == '\n' || grant[glen - 1] == '\r'))
      grant[--glen] = '\0';

    if (strcmp(line, app_id) == 0 && strcmp(srcs, source_name(src)) == 0 &&
        strcmp(grant, "always") == 0) {
      found = 1;
      break;
    }
  }
  fclose(f);
  return found;
}

/** Persist an "always" grant for the given app/source (best effort). */
static void permission_set(const char *app_id, enum SessionSource src) {
  char path[1024];
  char clean[256];
  size_t i = 0;
  const char *p;

  if (!app_id || permissions_path(path, sizeof(path)) < 0)
    return;

  /* app_id is remote input: strip separators/newlines so it cannot forge
   * extra lines (or columns) in the store. */
  for (p = app_id; *p && i + 1 < sizeof(clean); p++) {
    if (*p == '\t' || *p == '\n' || *p == '\r')
      continue;
    clean[i++] = *p;
  }
  clean[i] = '\0';
  if (!clean[0])
    return;

  char dir[1024];
  snprintf(dir, sizeof(dir), "%s", path);
  char *slash = strrchr(dir, '/');
  if (slash) {
    *slash = '\0';
    mkdir_p(dir);
  }

  FILE *f = fopen(path, "a");
  if (!f)
    return;
  fprintf(f, "%s\t%s\talways\n", clean, source_name(src));
  fclose(f);
}

/* ========================================================================== */
/*                               Menu pickers                                 */
/* ========================================================================== */

static void consent_deny(struct Session *s);
static void reply_select_success(struct Session *s);
static void consent_menu_start(struct Session *s);
static void source_menu_start(struct Session *s);
static void persist_menu_start(struct Session *s);

/** Remove the active menu's event sources/pipe/child (no callback). */
static void menu_cleanup(struct Session *s) {
  if (s->consent_src) {
    wl_event_source_remove(s->consent_src);
    s->consent_src = NULL;
  }
  if (s->consent_timer) {
    wl_event_source_remove(s->consent_timer);
    s->consent_timer = NULL;
  }
  if (s->consent_fd >= 0) {
    close(s->consent_fd);
    s->consent_fd = -1;
  }
  if (s->consent_pid > 0) {
    kill(s->consent_pid, SIGTERM);
    waitpid(s->consent_pid, NULL, WNOHANG);
    s->consent_pid = -1;
  }
  free(s->menu_buf);
  s->menu_buf = NULL;
  s->menu_buf_len = 0;
  s->consent_cb = NULL;
}

/** Read the picker's stdout until EOF, then deliver the result. */
static int menu_read_cb(int fd, uint32_t mask, void *data) {
  struct Session *s = data;
  (void)mask;
  char buf[1024];
  ssize_t n;

  while ((n = read(fd, buf, sizeof(buf))) > 0) {
    char *nbuf = realloc(s->menu_buf, s->menu_buf_len + (size_t)n + 1);
    if (!nbuf) {
      void (*cb)(struct Session *, char *) = s->consent_cb;
      s->consent_cb = NULL;
      menu_cleanup(s);
      if (cb)
        cb(s, NULL);
      return 0;
    }
    s->menu_buf = nbuf;
    memcpy(s->menu_buf + s->menu_buf_len, buf, (size_t)n);
    s->menu_buf_len += (size_t)n;
    s->menu_buf[s->menu_buf_len] = '\0';
  }

  if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
    return 0;

  /* EOF or error: the picker finished (or died) — deliver the first line. */
  void (*cb)(struct Session *, char *) = s->consent_cb;
  s->consent_cb = NULL;

  char line[1024];
  line[0] = '\0';
  if (s->menu_buf) {
    char *nl = strchr(s->menu_buf, '\n');
    size_t len = nl ? (size_t)(nl - s->menu_buf) : strlen(s->menu_buf);
    if (len >= sizeof(line))
      len = sizeof(line) - 1;
    memcpy(line, s->menu_buf, len);
    line[len] = '\0';
    /* Some pickers echo CRLF: strip a trailing '\r' before comparing. */
    while (len > 0 && line[len - 1] == '\r')
      line[--len] = '\0';
  }

  menu_cleanup(s);

  if (cb)
    cb(s, line[0] ? line : NULL);
  return 0;
}

/** Timeout on the picker: treat as a cancellation (NULL result). */
static int menu_timeout_cb(void *data) {
  struct Session *s = data;
  void (*cb)(struct Session *, char *) = s->consent_cb;
  s->consent_cb = NULL;
  menu_cleanup(s);
  if (cb)
    cb(s, NULL);
  return 0;
}

/** Exec the configured picker in the forked child: split cfg.menu on
 * spaces/tabs into an argv (same pattern as parse_keybinds in config.c;
 * execlp with a literal "fuzzel --dmenu" string would not work). */
static void menu_exec_child(char *cmd) {
  char *argv[64];
  int argc = 0;
  char *tok;

  for (tok = strtok(cmd, " \t"); tok && argc < 63; tok = strtok(NULL, " \t"))
    argv[argc++] = tok;
  argv[argc] = NULL;
  if (argc == 0)
    _exit(127);
  execvp(argv[0], argv);
  _exit(127);
}

/**
 * Run the dmenu-style picker (cfg.menu) with the given options.
 *
 * The parent feeds the options via stdin (one per line) and closes the write
 * end before forking; the selection is read back from stdout. Everything is
 * asynchronous: the parent only registers non-blocking event sources on the
 * pipe. The child only touches pipe fds and its own COW copy of menu_cmd, so
 * the caller may free the options as soon as menu_run returns.
 */
static int menu_run(struct Session *s, const char **options, int n,
                    void (*on_result)(struct Session *, char *)) {
  int in_pipe[2] = {-1, -1}, out_pipe[2] = {-1, -1};
  size_t total = 0;
  pid_t pid;

  if (!cfg.menu || !*cfg.menu || strlen(cfg.menu) >= sizeof(menu_cmd))
    return -1;

  if (pipe(in_pipe) < 0)
    return -1;
  if (pipe(out_pipe) < 0) {
    close(in_pipe[0]);
    close(in_pipe[1]);
    return -1;
  }

  /* Feed the options from the parent: the payload is a few KB, far below
   * the pipe capacity, so the writes cannot block. */
  snprintf(menu_cmd, sizeof(menu_cmd), "%s", cfg.menu);
  for (int i = 0; i < n; i++) {
    size_t len = strlen(options[i]);
    if (total + len + 1 > MENU_STDIN_MAX ||
        dprintf(in_pipe[1], "%s\n", options[i]) < 0)
      goto fail;
    total += len + 1;
  }
  close(in_pipe[1]);
  in_pipe[1] = -1;

  pid = fork();
  if (pid < 0)
    goto fail;

  if (pid == 0) {
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    close(in_pipe[0]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    setsid();
    menu_exec_child(menu_cmd);
  }

  close(in_pipe[0]);
  in_pipe[0] = -1;
  close(out_pipe[1]);
  out_pipe[1] = -1;

  s->consent_fd = out_pipe[0];
  s->consent_pid = (int)pid;
  s->consent_cb = on_result;
  s->menu_buf = NULL;
  s->menu_buf_len = 0;
  if (fd_set_nonblock(s->consent_fd) < 0) {
    menu_cleanup(s); /* closes the fd and reaps the child */
    return -1;
  }

  s->consent_src = wl_event_loop_add_fd(portal.loop, s->consent_fd,
                                        WL_EVENT_READABLE, menu_read_cb, s);
  s->consent_timer = wl_event_loop_add_timer(portal.loop, menu_timeout_cb, s);
  if (!s->consent_src || !s->consent_timer) {
    menu_cleanup(s);
    return -1;
  }
  wl_event_source_timer_update(s->consent_timer, MENU_TIMEOUT_MS);

  return 0;

fail:
  if (in_pipe[0] >= 0)
    close(in_pipe[0]);
  if (in_pipe[1] >= 0)
    close(in_pipe[1]);
  if (out_pipe[0] >= 0)
    close(out_pipe[0]);
  if (out_pipe[1] >= 0)
    close(out_pipe[1]);
  return -1;
}

/* ========================================================================== */
/*                           Consent state machine                            */
/* ========================================================================== */

/** Replace newlines in a menu label (avoid option injection). */
static void menu_label_sanitize(char *dst, size_t dstlen, const char *src) {
  size_t i = 0;
  while (src && *src && i + 1 < dstlen) {
    dst[i++] = (*src == '\n' || *src == '\r') ? ' ' : *src;
    src++;
  }
  dst[i] = '\0';
}

/** Build the "Allow screen sharing for <app>" label. */
static void consent_allow_label(struct Session *s, char *buf, size_t n) {
  char app[256];
  menu_label_sanitize(app, sizeof(app), s->app_id);
  snprintf(buf, n, "Allow screen sharing for %s", app);
}

/** Build the "Yes, always allow <app>" label. */
static void persist_allow_label(struct Session *s, char *buf, size_t n) {
  char app[256];
  menu_label_sanitize(app, sizeof(app), s->app_id);
  snprintf(buf, n, "Yes, always allow %s", app);
}

/** Reply to the pending SelectSources with success and clear the message. */
static void reply_select_success(struct Session *s) {
  if (!s->select_msg)
    return;

  sd_bus_message *reply = NULL;
  int r = sd_bus_message_new_method_return(s->select_msg, &reply);
  if (r < 0) {
    fprintf(stderr, "Portal: Failed to create SelectSources reply: %s\n",
            strerror(-r));
    goto cleanup;
  }
  sd_bus_message_append(reply, "ua{sv}", 0, 0);
  sd_bus_send(sd_bus_message_get_bus(s->select_msg), reply, NULL);
  sd_bus_message_unref(reply);

cleanup:
  sd_bus_message_unref(s->select_msg);
  s->select_msg = NULL;
  portal_bus_update();
}

/** Deny the pending SelectSources (permission denied). */
static void consent_deny(struct Session *s) {
  s->state = SESSION_DENIED;
  if (pick_session == s)
    pick_session = NULL;

  if (s->select_msg) {
    sd_bus_reply_method_errorf(s->select_msg, SD_BUS_ERROR_FAILED,
                               "Permission denied");
    sd_bus_message_unref(s->select_msg);
    s->select_msg = NULL;
  }
  menu_cleanup(s);
  portal_bus_update();
}

/** Abort any active consent flow, answering the pending SelectSources with
 *  an error (used on session close or when the captured window disappears). */
void portal_consent_abort(struct Session *s) {
  if (pick_session == s)
    pick_session = NULL;

  if (s->select_msg) {
    sd_bus_reply_method_errorf(s->select_msg, SD_BUS_ERROR_FAILED,
                               "Session closed");
    sd_bus_message_unref(s->select_msg);
    s->select_msg = NULL;
  }

  menu_cleanup(s);
  portal_bus_update();
}

/** Consent menu result: "Allow ..." proceeds, anything else denies. */
static void consent_on_result(struct Session *s, char *result) {
  char allow[512];
  consent_allow_label(s, allow, sizeof(allow));
  if (result && strcmp(result, allow) == 0)
    source_menu_start(s);
  else
    consent_deny(s);
}

/** Source menu result. */
static void source_on_result(struct Session *s, char *result) {
  if (!result) {
    consent_deny(s);
    return;
  }

  if (strcmp(result, MENU_CANCEL) == 0) {
    consent_deny(s);
    return;
  }

  if (strcmp(result, MENU_WINDOW) == 0) {
    /* pick_session is a single global: deny a stale pick from another
     * session instead of orphaning it in SESSION_PICKING forever. */
    if (pick_session && pick_session != s)
      consent_deny(pick_session);
    /* Only one modal pick at a time: cancel any active screenshot
     * selection before entering the portal window pick. */
    screenshot_cancel();
    s->source = SOURCE_WINDOW;
    s->state = SESSION_PICKING;
    pick_session = s;
    return;
  }

  const char *prefix = MENU_ENTIRE_SCREEN;
  if (strncmp(result, prefix, strlen(prefix)) != 0) {
    consent_deny(s);
    return;
  }
  const char *name = result + strlen(prefix);

  Monitor *m;
  wl_list_for_each(m, &mons, link) {
    if (m->wlr_output && strcmp(m->wlr_output->name, name) == 0) {
      s->source = SOURCE_OUTPUT;
      s->output = m->wlr_output;
      s->state = SESSION_SELECTED;
      if (permission_lookup(s->app_id, SOURCE_OUTPUT))
        reply_select_success(s);
      else
        persist_menu_start(s);
      return;
    }
  }
  consent_deny(s);
}

/** Persist menu result: "Yes" stores the grant; always replies success. */
static void persist_on_result(struct Session *s, char *result) {
  char yes[512];
  persist_allow_label(s, yes, sizeof(yes));
  if (result && strcmp(result, yes) == 0)
    permission_set(s->app_id, s->source);
  reply_select_success(s);
}

/** Ask the user to allow screen sharing for the app. */
static void consent_menu_start(struct Session *s) {
  char allow[512];
  consent_allow_label(s, allow, sizeof(allow));
  const char *opts[] = {allow, "Deny"};
  if (menu_run(s, opts, 2, consent_on_result) < 0)
    consent_deny(s);
}

/** Ask the user which source to share. */
static void source_menu_start(struct Session *s) {
  Monitor *m;
  int count = 0;
  wl_list_for_each(m, &mons, link)
    count++;

  char **labels = calloc((size_t)count + 2, sizeof(char *));
  const char **opts = calloc((size_t)count + 2, sizeof(char *));
  if (!labels || !opts) {
    free(labels);
    free(opts);
    consent_deny(s);
    return;
  }

  int i = 0;
  wl_list_for_each(m, &mons, link) {
    char label[256];
    snprintf(label, sizeof(label), "%s%s", MENU_ENTIRE_SCREEN,
             m->wlr_output->name);
    labels[i] = strdup(label);
    opts[i] = labels[i] ? labels[i] : "";
    i++;
  }
  labels[i] = strdup(MENU_WINDOW);
  opts[i] = labels[i] ? labels[i] : "";
  i++;
  labels[i] = strdup(MENU_CANCEL);
  opts[i] = labels[i] ? labels[i] : "";
  i++;

  if (menu_run(s, opts, i, source_on_result) < 0) {
    for (int j = 0; j < i; j++)
      free(labels[j]);
    free(labels);
    free(opts);
    consent_deny(s);
    return;
  }

  for (int j = 0; j < i; j++)
    free(labels[j]);
  free(labels);
  free(opts);
}

/** Ask whether to remember the grant. */
static void persist_menu_start(struct Session *s) {
  char yes[512];
  persist_allow_label(s, yes, sizeof(yes));
  const char *opts[] = {yes, "No, ask every time"};
  if (menu_run(s, opts, 2, persist_on_result) < 0)
    reply_select_success(s);
}

/* ========================================================================== */
/*                        Window picking (input.c hooks)                      */
/* ========================================================================== */

int portal_pick_active(void) { return pick_session != NULL; }

void portal_pick_click(void *c) {
  struct Session *s = pick_session;
  if (!s || !c || s->state != SESSION_PICKING)
    return;

  s->window = c;
  s->source = SOURCE_WINDOW;
  s->state = SESSION_SELECTED;
  pick_session = NULL;

  /* Watch the window from now on: if it dies between the pick and Start,
   * the session must not end up holding a dangling Client pointer. */
  portal_watch_window(s, c);

  if (permission_lookup(s->app_id, SOURCE_WINDOW))
    reply_select_success(s);
  else
    persist_menu_start(s);
}

void portal_pick_cancel(void) {
  struct Session *s = pick_session;
  if (!s || s->state != SESSION_PICKING)
    return;
  consent_deny(s);
}

/* ========================================================================== */
/*                               D-Bus methods                                */
/* ========================================================================== */

/** Remove a wl_signal listener and re-initialize its link. */
static void signal_listener_remove(struct wl_listener *l) {
  wl_list_remove(&l->link);
  wl_list_init(&l->link);
}

/** Destroy a session completely: detach listeners, stop the stream, answer
 *  any pending requests with an error, unregister the D-Bus object and
 *  release all session memory. */
void session_free(struct Session *s) {
  if (pick_session == s)
    pick_session = NULL;

  if (!wl_list_empty(&s->output_commit.link))
    signal_listener_remove(&s->output_commit);
  if (!wl_list_empty(&s->output_destroy.link))
    signal_listener_remove(&s->output_destroy);
  if (!wl_list_empty(&s->window_destroy.link))
    signal_listener_remove(&s->window_destroy);
  s->output = NULL;
  s->window = NULL;

  if (s->stream) {
    pw_stream_destroy(s->stream);
    s->stream = NULL;
  }

  /* Never leave a pending Start request unanswered. */
  if (s->start_msg) {
    sd_bus_reply_method_errorf(s->start_msg, SD_BUS_ERROR_FAILED,
                               "Session closed");
    sd_bus_message_unref(s->start_msg);
    s->start_msg = NULL;
  }

  /* Kills any running consent/menu/pick flow and answers the pending
   * SelectSources with an error (also frees menu_buf). */
  portal_consent_abort(s);

  if (s->session_slot) {
    sd_bus_slot_unref(s->session_slot);
    s->session_slot = NULL;
  }

  wl_list_remove(&s->link);

  free(s->id);
  free(s->app_id);
  free(s);
}

static int method_session_close(sd_bus_message *m, void *userdata,
                                sd_bus_error *ret_error) {
  struct Session *s = userdata;
  fprintf(stderr, "Portal: Session Close: %s\n", s->id);

  s->state = SESSION_CLOSED;
  if (pick_session == s)
    pick_session = NULL;

  /* Emit the Closed signal and reply while s->id and the object are still
   * alive; session_free then tears everything down and frees the session. */
  sd_bus_emit_signal(sd_bus_message_get_bus(m), s->id,
                     "org.freedesktop.impl.portal.Session", "Closed", "");
  int ret = sd_bus_reply_method_return(m, "");

  session_free(s);
  return ret;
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

  ret = sd_bus_message_read(m, "oos", &handle, &session_handle, &app_id);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");
  (void)handle; /* request handle: consumed but not retained */

  const char *prefix = "/org/freedesktop/portal/desktop/session/";
  if (!session_handle ||
      strncmp(session_handle, prefix, strlen(prefix)) != 0)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Invalid session handle");

  struct Session *iter;
  wl_list_for_each(iter, &pm->sessions, link) {
    if (iter->id && strcmp(iter->id, session_handle) == 0)
      return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                              "Session already exists");
  }

  /* Cap the number of live sessions (each holds PipeWire buffers, menus and
   * consent state): anti-DoS. */
  int nsessions = 0;
  wl_list_for_each(iter, &pm->sessions, link)
    nsessions++;
  if (nsessions >= 32)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_LIMITS_EXCEEDED,
                            "Too many sessions");

  fprintf(stderr, "Portal: CreateSession: %s (app: %s)\n", session_handle,
          app_id);

  struct Session *s = calloc(1, sizeof(struct Session));
  if (!s)
    return -ENOMEM;

  s->id = strdup(session_handle);
  s->app_id = app_id ? strdup(app_id) : NULL;
  if (!s->id || (app_id && !s->app_id)) {
    free(s->id);
    free(s->app_id);
    free(s);
    return -ENOMEM;
  }

  s->state = SESSION_CREATED;
  s->source = SOURCE_NONE;
  s->pm = pm;
  s->consent_fd = -1;
  s->consent_pid = -1;
  wl_list_init(&s->output_commit.link);
  wl_list_init(&s->output_destroy.link);
  wl_list_init(&s->window_destroy.link);
  wl_list_insert(&pm->sessions, &s->link);

  ret = sd_bus_add_object_vtable(pm->bus, &s->session_slot, session_handle,
                                 "org.freedesktop.impl.portal.Session",
                                 session_vtable, s);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to register session object: %s\n",
            strerror(-ret));
    wl_list_remove(&s->link);
    if (s->session_slot)
      sd_bus_slot_unref(s->session_slot);
    free(s->id);
    free(s->app_id);
    free(s);
    return ret;
  }

  return sd_bus_reply_method_return(m, "ua{sv}", 0, 1, "session_handle", "s",
                                    session_handle);
}

/** Read the "types" option from SelectSources (for logging only). */
static int read_requested_types(sd_bus_message *m) {
  int r = sd_bus_message_enter_container(m, 'a', "{sv}");
  if (r < 0)
    return r;
  while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
    const char *key = NULL;
    if (sd_bus_message_read(m, "s", &key) < 0)
      goto malformed;
    if (key && strcmp(key, "types") == 0) {
      if (sd_bus_message_enter_container(m, 'v', "u") >= 0) {
        uint32_t types = 0;
        sd_bus_message_read(m, "u", &types);
        fprintf(stderr, "Portal: SelectSources: requested types: 0x%x\n",
                types);
        sd_bus_message_exit_container(m);
      }
    } else {
      sd_bus_message_skip(m, "v");
    }
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
  return 0;

malformed:
  /* Malformed element: close the 'e' container and the enclosing 'a' so
   * the message cursor is left balanced for the caller. */
  sd_bus_message_exit_container(m);
  sd_bus_message_exit_container(m);
  return 0;
}

static int method_select_sources(sd_bus_message *m, void *userdata,
                                 sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *handle, *session_handle, *app_id;
  int ret;

  ret = sd_bus_message_read(m, "oos", &handle, &session_handle, &app_id);
  if (ret < 0)
    return ret;
  if (read_requested_types(m) < 0)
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

  if (s->state != SESSION_CREATED)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Sources already selected or session in progress");

  if (s->select_msg)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                            "Selection already in progress");

  if (locked)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED, "Screen locked");

  s->select_msg = sd_bus_message_ref(m);

  if (permission_lookup(s->app_id, SOURCE_OUTPUT) ||
      permission_lookup(s->app_id, SOURCE_WINDOW))
    source_menu_start(s);
  else
    consent_menu_start(s);

  return 1;
}

void reply_session_start(struct Session *s) {
  if (!s->start_msg)
    return;

  sd_bus_message *reply = NULL;
  int r = sd_bus_message_new_method_return(s->start_msg, &reply);
  if (r < 0) {
    fprintf(stderr, "Portal: Failed to create reply message: %s\n",
            strerror(-r));
    goto cleanup;
  }

  sd_bus_message_append(reply, "u", 0);

  sd_bus_message_open_container(reply, 'a', "{sv}");

  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "streams");

  sd_bus_message_open_container(reply, 'v', "a(ua{sv})");

  sd_bus_message_open_container(reply, 'a', "(ua{sv})");

  sd_bus_message_open_container(reply, 'r', "ua{sv}");
  sd_bus_message_append(reply, "u", s->node_id);

  sd_bus_message_open_container(reply, 'a', "{sv}");

  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "source_type");
  sd_bus_message_open_container(reply, 'v', "u");
  sd_bus_message_append(reply, "u", 1);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);

  sd_bus_message_open_container(reply, 'e', "sv");
  sd_bus_message_append(reply, "s", "size");
  sd_bus_message_open_container(reply, 'v', "(ii)");
  sd_bus_message_append(reply, "(ii)", s->width, s->height);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);

  sd_bus_message_close_container(reply);

  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);
  sd_bus_message_close_container(reply);

  sd_bus_send(sd_bus_message_get_bus(s->start_msg), reply, NULL);
  sd_bus_message_unref(reply);

cleanup:
  sd_bus_message_unref(s->start_msg);
  s->start_msg = NULL;
  portal_bus_update();
}

static int method_start(sd_bus_message *m, void *userdata,
                        sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *handle, *session_handle, *app_id, *parent_window;
  int ret;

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

  if (s->state == SESSION_ACTIVE || s->state == SESSION_STARTING ||
      s->state == SESSION_PICKING)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED, "Already started");

  if (s->state != SESSION_SELECTED)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Sources not selected");

  if (s->source == SOURCE_NONE)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "No source selected");

  /* A Start arriving while the SelectSources reply is still pending (persist
   * menu) would race the selection flow: refuse until it completes. */
  if (s->select_msg)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Selection in progress");

  /* Belt-and-suspenders for a window destroyed between the pick and here:
   * the destroy listener is armed at pick time, but validate the pointer is
   * still a live client instead of dereferencing a dangling one. */
  if (s->source == SOURCE_WINDOW) {
    Client *iter;
    int alive = 0;
    wl_list_for_each(iter, &clients, link) {
      if (iter == s->window) {
        alive = 1;
        break;
      }
    }
    if (!alive)
      return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                              "Window no longer exists");
  }

  if (locked)
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED, "Screen locked");

  s->start_msg = sd_bus_message_ref(m);

  if (start_screencast(s) < 0) {
    sd_bus_message_unref(s->start_msg);
    s->start_msg = NULL;
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Failed to start screencast");
  }

  s->state = SESSION_ACTIVE;

  return 1;
}

static int method_open_pipewire_remote(sd_bus_message *m, void *userdata,
                                       sd_bus_error *ret_error) {
  PortalManager *pm = userdata;
  const char *session_handle;
  int ret;

  ret = sd_bus_message_read(m, "o", &session_handle);
  if (ret < 0)
    return ret;
  sd_bus_message_skip(m, "a{sv}");

  fprintf(stderr, "Portal: OpenPipeWireRemote: %s\n", session_handle);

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

  const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
  if (!runtime_dir) {
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "XDG_RUNTIME_DIR not set");
  }

  char path[1024];
  snprintf(path, sizeof(path), "%s/pipewire-0", runtime_dir);

  /* Non-blocking: a connect() to a full/unreachable socket must not stall
   * the compositor's event loop. */
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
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
    if (errno != EINPROGRESS)
      fprintf(stderr, "Portal: Failed to connect to PipeWire socket %s: %s\n",
              path, strerror(errno));
    else
      fprintf(stderr, "Portal: PipeWire socket %s busy\n", path);
    close(fd);
    return sd_bus_error_set(ret_error, SD_BUS_ERROR_FAILED,
                            "Failed to connect to PipeWire");
  }

  /* Hand the fd to the client: clear O_NONBLOCK first (the flag is shared
   * through the passed fd) and close our copy — sd-bus dups it on append. */
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0)
    fcntl(fd, F_SETFL, flags & ~(long)O_NONBLOCK);

  /* Build the reply before closing the fd: appending "h" duplicates it into
   * the message, the caller keeps ownership of this one. */
  sd_bus_message *reply = NULL;
  int r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) {
    close(fd);
    return r;
  }
  r = sd_bus_message_append(reply, "h", fd);
  if (r < 0) {
    sd_bus_message_unref(reply);
    close(fd);
    return r;
  }
  close(fd);
  r = sd_bus_send(sd_bus_message_get_bus(m), reply, NULL);
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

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
      pm->bus, &pm->vtable_slot, "/org/freedesktop/portal/desktop",
      "org.freedesktop.impl.portal.ScreenCast", screencast_vtable, pm);
  if (ret < 0) {
    fprintf(stderr, "Portal: Failed to register ScreenCast vtable: %s\n",
            strerror(-ret));
    return ret;
  }
  return 0;
}