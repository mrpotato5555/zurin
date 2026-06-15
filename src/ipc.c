#include "ipc.h"
#include "zurin.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>

static int socket_fd = -1;
static struct wl_event_source *event_source = NULL;

static char *apps_cache = NULL;
static size_t apps_cache_len = 0;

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

static int ipc_handle_connection(int fd, uint32_t mask, void *data);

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

/* Helper for safe non-blocking send */
static void ipc_send(int fd, const char *data) {
  size_t len = strlen(data);
  size_t sent = 0;
  while (sent < len) {
    ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct timespec ts = {0, 100000};
        nanosleep(&ts, NULL);
        continue;
      }
      break;
    }
    sent += n;
  }
}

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

/* ========================================================================== */
/*                             CORE IMPLEMENTATION                            */
/* ========================================================================== */

int ipc_init(struct wl_display *display) {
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
    return -1;
  }

  if (listen(socket_fd, 100) < 0) {
    perror("Zurin IPC: listen");
    close(socket_fd);
    return -1;
  }

  struct wl_event_loop *loop = wl_display_get_event_loop(display);
  event_source = wl_event_loop_add_fd(loop, socket_fd, WL_EVENT_READABLE,
                                      ipc_handle_connection, NULL);

  printf("Zurin IPC: Listening on %s\n", addr.sun_path);
  return 0;
}

void ipc_cleanup(void) {
  if (event_source) {
    wl_event_source_remove(event_source);
    event_source = NULL;
  }

  if (socket_fd >= 0) {
    close(socket_fd);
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

  int client_fd = accept(socket_fd, NULL, NULL);
  if (client_fd < 0) {
    if (errno != EAGAIN && errno != EWOULDBLOCK)
      perror("Zurin IPC: accept");
    return 0;
  }

  // Set CLOEXEC so child processes don't inherit this socket
  fcntl(client_fd, F_SETFD, FD_CLOEXEC);

  // Handle client synchronously (IPC commands are fast)
  char buffer[4096];
  ssize_t n = recv(client_fd, buffer, sizeof(buffer) - 1, 0);

  if (n <= 0) {
    close(client_fd);
    return 0;
  }

  buffer[n] = '\0';
  if (n > 0 && buffer[n - 1] == '\n')
    buffer[n - 1] = '\0';

  char *cmd = strtok(buffer, " ");
  char *args = strtok(NULL, "");

  if (!cmd) {
    ipc_send(client_fd, "ERR: empty command\n");
    close(client_fd);
    return 0;
  }

  if (strcmp(cmd, "workspaces") == 0) {
    cmd_workspaces(client_fd);
  } else if (strcmp(cmd, "workspace") == 0) {
    // Handle "workspace list" and "workspace set N"
    if (!args) {
      ipc_send(client_fd, "ERR: usage: workspace list | workspace set N\n");
    } else if (strcmp(args, "list") == 0) {
      cmd_workspaces(client_fd);
    } else if (strncmp(args, "set ", 4) == 0) {
      cmd_workspace_set(client_fd, args + 4);
    } else {
      // Try direct number
      cmd_workspace_set(client_fd, args);
    }
  } else if (strcmp(cmd, "monitors") == 0) {
    cmd_monitors(client_fd);
  } else if (strcmp(cmd, "clients") == 0) {
    cmd_clients(client_fd);
  } else if (strcmp(cmd, "apps") == 0) {
    cmd_apps(client_fd);
  } else if (strcmp(cmd, "open") == 0) {
    cmd_open(client_fd, args);
  } else if (strcmp(cmd, "close") == 0) {
    cmd_close(client_fd, args);
  } else if (strcmp(cmd, "focus") == 0) {
    cmd_focus(client_fd, args);
  } else if (strcmp(cmd, "show-focus") == 0) {
    cmd_show_focus(client_fd);
  } else {
    ipc_send(client_fd, "ERR: unknown command\n");
  }

  close(client_fd);
  return 0;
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
  char buf[1024];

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

    const char *title = client_get_title(c);
    const char *appid = client_get_appid(c);

    snprintf(buf, sizeof(buf),
             "{\"id\":\"0x%lx\",\"title\":\"%s\",\"appid\":\"%s\","
             "\"workspace\":%d,\"floating\":%s,\"fullscreen\":%s}",
             (unsigned long)c, title ? title : "", appid ? appid : "", ws,
             c->isfloating ? "true" : "false",
             c->isfullscreen ? "true" : "false");
    ipc_send(fd, buf);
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

  const char *title = client_get_title(c);
  const char *appid = client_get_appid(c);

  int ws = 0;
  for (int i = 0; i < TAGCOUNT; i++) {
    if (c->tags & (1 << i)) {
      ws = i + 1;
      break;
    }
  }

  char buf[2048];
  snprintf(buf, sizeof(buf),
           "{\"title\":\"%s\",\"appid\":\"%s\",\"geometry\":{\"x\":%d,\"y\":%d,"
           "\"width\":%d,\"height\":%d},\"tags\":%d,\"workspace\":%d,"
           "\"monitor\":\"%s\",\"floating\":%s,\"fullscreen\":%s}\n",
           title ? title : "", appid ? appid : "", c->geom.x, c->geom.y,
           c->geom.width, c->geom.height, c->tags, ws,
           c->mon ? c->mon->wlr_output->name : "none",
           c->isfloating ? "true" : "false",
           c->isfullscreen ? "true" : "false");

  ipc_send(fd, buf);
}
