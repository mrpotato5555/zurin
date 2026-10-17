/**
 * @file actions.c
 * @brief Shared keybind/gesture/IPC action parsing.
 *
 * Every place that turns a user-provided action string ("workspace 3",
 * "spawn kitty -e htop", "screenshot region") into a function pointer plus
 * Arg goes through action_parse(). This keeps keybinds, gestures and the IPC
 * `dispatch` command consistent and gives `zurin -t` a single place to
 * validate action names and arguments.
 *
 * Payload-owning actions keep the allocation in Arg.v so a parsed bind can
 * be stored in a Key/Gesture and released later with action_free_arg().
 */

#include "zurin.h"
#include "screenshot.h"

#include <stdlib.h>
#include <string.h>

/** Release the heap payload owned by (func, arg), if any. */
void action_free_arg(void (*func)(const Arg *), const Arg *arg) {
  if (!func || !arg || !arg->v)
    return;
  if (func == spawn) {
    char **argv = (char **)arg->v;
    for (int i = 0; argv[i]; i++)
      free(argv[i]);
    free(argv);
  } else if (func == resizeactive) {
    free((void *)arg->v);
  } else if (func == setmode) {
    free((void *)arg->v);
  }
}

/** Build a NULL-terminated argv array from a shell-style command string. */
static char **parse_argv(const char *cmd) {
  if (!cmd || !*cmd)
    return NULL;

  /* An empty argv would exec nothing: reject whitespace-only commands. */
  int argc = 0;
  char *tmp = strdup(cmd);
  if (!tmp)
    return NULL;
  for (char *t = strtok(tmp, " "); t; t = strtok(NULL, " "))
    argc++;
  free(tmp);
  if (argc == 0)
    return NULL;

  char **argv = calloc(argc + 1, sizeof(char *));
  if (!argv)
    return NULL;

  tmp = strdup(cmd);
  if (!tmp) {
    free(argv);
    return NULL;
  }
  int ac = 0;
  for (char *p = strtok(tmp, " "); p; p = strtok(NULL, " "))
    argv[ac++] = strdup(p);
  free(tmp);
  return argv;
}

/** Parse a workspace number (1..TAGCOUNT) into a tag bitmask. */
static int parse_workspace_mask(const char *argstr, uint32_t *out) {
  if (!argstr)
    return -1;
  if (strcmp(argstr, "all") == 0) {
    *out = ~0u;
    return 0;
  }
  char *end = NULL;
  long ws = strtol(argstr, &end, 10);
  if (end == argstr || *end != '\0' || ws < 1 || ws > TAGCOUNT)
    return -1;
  *out = 1u << (ws - 1);
  return 0;
}

/** Map left/right/up/down to the layout coordinates wlroots uses. */
static int parse_direction(const char *str) {
  if (!str)
    return 0;
  if (strcmp(str, "up") == 0)
    return WLR_DIRECTION_UP;
  if (strcmp(str, "down") == 0)
    return WLR_DIRECTION_DOWN;
  if (strcmp(str, "left") == 0)
    return WLR_DIRECTION_LEFT;
  if (strcmp(str, "right") == 0)
    return WLR_DIRECTION_RIGHT;
  return 0;
}

static int parse_screenshot_mode(const char *argstr, int *out) {
  if (!argstr)
    return -1;
  if (strcmp(argstr, "window") == 0)
    *out = SCREENSHOT_WINDOW;
  else if (strcmp(argstr, "output") == 0)
    *out = SCREENSHOT_OUTPUT;
  else if (strcmp(argstr, "region") == 0)
    *out = SCREENSHOT_REGION;
  else
    return -1;
  return 0;
}

int action_parse(const char *line, void (**func)(const Arg *), Arg *arg,
                 char *errbuf, size_t errbuf_size) {
  *func = NULL;
  memset(arg, 0, sizeof(*arg));

  char *buf = strdup(line ? line : "");
  if (!buf) {
    snprintf(errbuf, errbuf_size, "out of memory");
    return -1;
  }
  char *cmd = strtok(buf, " ");
  char *argstr = strtok(NULL, "");

  if (!cmd)
    goto unknown;

  if (strcmp(cmd, "spawn") == 0) {
    if (!argstr || !*argstr) {
      snprintf(errbuf, errbuf_size, "spawn requires a command");
      free(buf);
      return -1;
    }
    /* Resolve the configured shortcuts before building argv. */
    const char *to_run = argstr;
    if (strcmp(argstr, "terminal") == 0 && cfg.terminal)
      to_run = cfg.terminal;
    else if (strcmp(argstr, "menu") == 0 && cfg.menu)
      to_run = cfg.menu;

    char **argv = parse_argv(to_run);
    if (!argv) {
      snprintf(errbuf, errbuf_size, "spawn requires a command");
      free(buf);
      return -1;
    }
    *func = spawn;
    arg->v = argv;
  } else if (strcmp(cmd, "focusstack") == 0) {
    *func = focusstack;
    arg->i = argstr ? atoi(argstr) : 0;
  } else if (strcmp(cmd, "focusdir") == 0) {
    int dir = parse_direction(argstr);
    if (!dir) {
      snprintf(errbuf, errbuf_size, "focusdir requires left|right|up|down");
      free(buf);
      return -1;
    }
    *func = focusdir;
    arg->i = dir;
  } else if (strcmp(cmd, "swapwindow") == 0) {
    int dir = parse_direction(argstr);
    if (!dir) {
      snprintf(errbuf, errbuf_size, "swapwindow requires left|right|up|down");
      free(buf);
      return -1;
    }
    *func = swapwindow;
    arg->i = dir;
  } else if (strcmp(cmd, "resizeactive") == 0) {
    int dx = 0, dy = 0;
    if (!argstr || sscanf(argstr, "%d %d", &dx, &dy) != 2) {
      snprintf(errbuf, errbuf_size, "resizeactive requires 'dx dy'");
      free(buf);
      return -1;
    }
    ResizeArg *r = malloc(sizeof(*r));
    if (!r) {
      snprintf(errbuf, errbuf_size, "out of memory");
      free(buf);
      return -1;
    }
    r->dx = dx;
    r->dy = dy;
    *func = resizeactive;
    arg->v = r;
  } else if (strcmp(cmd, "setopacity") == 0) {
    char *end = NULL;
    double v = argstr ? strtod(argstr, &end) : 0.0;
    if (!argstr || end == argstr || *end != '\0' || v < 0.0 || v > 1.0) {
      snprintf(errbuf, errbuf_size,
               "setopacity requires a value between 0.0 and 1.0");
      free(buf);
      return -1;
    }
    *func = setopacity;
    arg->f = (float)v;
  } else if (strcmp(cmd, "resetopacity") == 0) {
    *func = resetopacity;
  } else if (strcmp(cmd, "mode") == 0) {
    if (!argstr || !*argstr) {
      snprintf(errbuf, errbuf_size, "mode requires a submap name");
      free(buf);
      return -1;
    }
    char *name = strdup(argstr);
    if (!name) {
      snprintf(errbuf, errbuf_size, "out of memory");
      free(buf);
      return -1;
    }
    *func = setmode;
    arg->v = name;
  } else if (strcmp(cmd, "zoom") == 0) {
    *func = zoom;
  } else if (strcmp(cmd, "view") == 0 || strcmp(cmd, "workspace") == 0) {
    if (parse_workspace_mask(argstr, &arg->ui) < 0) {
      snprintf(errbuf, errbuf_size,
               "workspace requires a number 1-%d or 'all'", TAGCOUNT);
      free(buf);
      return -1;
    }
    *func = view;
  } else if (strcmp(cmd, "view_next") == 0) {
    *func = view_next;
  } else if (strcmp(cmd, "view_prev") == 0) {
    *func = view_prev;
  } else if (strcmp(cmd, "kill") == 0 || strcmp(cmd, "killclient") == 0) {
    *func = killclient;
  } else if (strcmp(cmd, "toggle_floating") == 0 ||
             strcmp(cmd, "togglefloating") == 0) {
    *func = togglefloating;
  } else if (strcmp(cmd, "fullscreen") == 0 ||
             strcmp(cmd, "togglefullscreen") == 0) {
    *func = togglefullscreen;
  } else if (strcmp(cmd, "fakefullscreen") == 0 ||
             strcmp(cmd, "toggle_fake_fullscreen") == 0) {
    *func = fakefullscreen;
  } else if (strcmp(cmd, "tag") == 0 ||
             strcmp(cmd, "move_to_workspace") == 0) {
    if (parse_workspace_mask(argstr, &arg->ui) < 0) {
      snprintf(errbuf, errbuf_size,
               "move_to_workspace requires a number 1-%d", TAGCOUNT);
      free(buf);
      return -1;
    }
    *func = tag;
  } else if (strcmp(cmd, "toggletag") == 0) {
    if (parse_workspace_mask(argstr, &arg->ui) < 0) {
      snprintf(errbuf, errbuf_size, "toggletag requires a number 1-%d",
               TAGCOUNT);
      free(buf);
      return -1;
    }
    *func = toggletag;
  } else if (strcmp(cmd, "toggleview") == 0) {
    if (parse_workspace_mask(argstr, &arg->ui) < 0) {
      snprintf(errbuf, errbuf_size, "toggleview requires a number 1-%d",
               TAGCOUNT);
      free(buf);
      return -1;
    }
    *func = toggleview;
  } else if (strcmp(cmd, "focusmon") == 0) {
    *func = focusmon;
    arg->i = parse_direction(argstr);
    if (!arg->i && argstr)
      arg->i = atoi(argstr);
  } else if (strcmp(cmd, "tagmon") == 0) {
    *func = tagmon;
    arg->i = parse_direction(argstr);
    if (!arg->i && argstr)
      arg->i = atoi(argstr);
  } else if (strcmp(cmd, "quit") == 0) {
    *func = quit;
  } else if (strcmp(cmd, "chvt") == 0) {
    *func = chvt;
    arg->ui = argstr ? (uint32_t)atoi(argstr) : 0;
  } else if (strcmp(cmd, "setlayout") == 0) {
    if (argstr) {
      char *end = NULL;
      long idx = strtol(argstr, &end, 10);
      if (end == argstr || *end != '\0' || idx < 1 ||
          idx > (long)cfg.layouts_count) {
        snprintf(errbuf, errbuf_size, "setlayout: invalid layout '%s'",
                 argstr);
        free(buf);
        return -1;
      }
      arg->v = &cfg.layouts[idx - 1];
    }
    *func = setlayout;
  } else if (strcmp(cmd, "screenshot") == 0) {
    if (parse_screenshot_mode(argstr, &arg->i) < 0) {
      snprintf(errbuf, errbuf_size,
               "screenshot requires region|window|output");
      free(buf);
      return -1;
    }
    *func = screenshot_take;
  } else {
    goto unknown;
  }

  free(buf);
  return 0;

unknown:
  snprintf(errbuf, errbuf_size, "unknown action '%s'", cmd ? cmd : "");
  free(buf);
  return -1;
}
