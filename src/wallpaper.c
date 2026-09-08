#include "zurin.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static pid_t wallpaper_pid = -1;

/** Snapshot of the path currently handed to the running zbg instance. */
static char *current_path = NULL;
/** Snapshot of the mode currently handed to the running zbg instance. */
static int current_mode = -1;

/** Map a config wallpaper_mode integer to a zbg drawing-mode string. */
static const char *mode_to_str(int mode) {
  switch (mode) {
  case 1:
    return "fit";
  case 2:
    return "tile";
  case 3:
    return "center";
  case 0:
  default:
    return "fill";
  }
}

void reload_wallpaper(void) {
  const char *path = cfg.appearance.wallpaper_path;
  int mode = cfg.appearance.wallpaper_mode;

  /* Nothing configured: stop any running zbg and clear the snapshot. */
  if (!path || !*path) {
    if (wallpaper_pid > 0) {
      kill(wallpaper_pid, SIGTERM);
      wallpaper_pid = -1;
    }
    free(current_path);
    current_path = NULL;
    current_mode = -1;
    return;
  }

  /* Liveness check: if the previous zbg died on its own (reaped by the
   * SIGCHLD handler), wallpaper_pid is stale and must not suppress the
   * respawn. kill(pid, 0): 0/EPERM = alive, ESRCH = dead. */
  int running = 0;
  if (wallpaper_pid > 0) {
    errno = 0;
    if (kill(wallpaper_pid, 0) == 0 || errno == EPERM)
      running = 1;
    else
      wallpaper_pid = -1; /* stale: ESRCH or unrecoverable */
  }

  /* Conditional reload: only respawn when the path or mode actually changed,
   * or when there is no zbg running (never spawned). This keeps edits that do
   * not touch the wallpaper (e.g. keybind changes) from flashing the screen. */
  if (running && current_path && strcmp(current_path, path) == 0 &&
      current_mode == mode)
    return;

  /* Kill the previous instance before spawning the new one; the SIGCHLD
   * reaper in main() collects the zombie. The new zbg truncates the pid file
   * (O_TRUNC via "w") so there is no conflict. */
  if (wallpaper_pid > 0) {
    kill(wallpaper_pid, SIGTERM);
    wallpaper_pid = -1;
  }

  if (access(path, F_OK) != 0) {
    fprintf(stderr, "Zurin: Wallpaper file not found: %s\n", path);
    free(current_path);
    current_path = NULL;
    current_mode = -1;
    return;
  }

  pid_t pid = fork();
  if (pid < 0) {
    perror("Zurin: fork");
    return;
  }
  if (pid == 0) {
    const char *mode_str = mode_to_str(mode);
    setsid();
    execlp("zbg", "zbg", path, mode_str, NULL);

    /* zbg not on PATH: try relative build locations. */
    char *cwd = getcwd(NULL, 0);
    if (cwd) {
      char buf[1024];
      snprintf(buf, sizeof(buf), "%s/zbg", cwd);
      execl(buf, "zbg", path, mode_str, NULL);
      snprintf(buf, sizeof(buf), "%s/build/zbg", cwd);
      execl(buf, "zbg", path, mode_str, NULL);
      free(cwd);
    }
    execl("./zbg", "zbg", path, mode_str, NULL);
    execl("build/zbg", "zbg", path, mode_str, NULL);

    _exit(1);
  }

  wallpaper_pid = pid;

  /* Record what is now in use so later reloads can compare against it. */
  char *snap = strdup(path);
  free(current_path);
  current_path = snap;
  current_mode = mode;
}
