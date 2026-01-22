#include "zurin.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

static pid_t wallpaper_pid = -1;

void reload_wallpaper(void) {
  if (wallpaper_pid > 0) {
    kill(wallpaper_pid, SIGTERM);
    wallpaper_pid = -1;
  }

  fprintf(stderr, "DEBUG: reload_wallpaper() called, path=%s\n", 
          cfg.appearance.wallpaper_path ? cfg.appearance.wallpaper_path : "(null)");

  if (!cfg.appearance.wallpaper_path) {
    fprintf(stderr, "DEBUG: No wallpaper path configured\n");
    return;
  }

  // Check if file exists
  if (access(cfg.appearance.wallpaper_path, F_OK) != 0) {
    fprintf(stderr, "Zurin: Wallpaper file not found: %s\n",
            cfg.appearance.wallpaper_path);
    return;
  }

  fprintf(stderr, "DEBUG: Spawning zbg with path: %s\n", cfg.appearance.wallpaper_path);

  // Double-fork pattern to completely detach wallpaper process
  if ((wallpaper_pid = fork()) == 0) {
    if (fork() == 0) {
      setsid();
      // Spawn zbg client
      execlp("zbg", "zbg", cfg.appearance.wallpaper_path, NULL);

      // If zbg not found, try build directory
      char *cwd = getcwd(NULL, 0);
      if (cwd) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/zbg", cwd);
        execl(path, "zbg", cfg.appearance.wallpaper_path, NULL);

        snprintf(path, sizeof(path), "%s/build/zbg", cwd);
        execl(path, "zbg", cfg.appearance.wallpaper_path, NULL);

        free(cwd);
      }

      // Fallback relative
      execl("./zbg", "zbg", cfg.appearance.wallpaper_path, NULL);
      execl("build/zbg", "zbg", cfg.appearance.wallpaper_path, NULL);

      exit(1);
    }
    exit(0);
  }
}
