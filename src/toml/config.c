#include "toml.h"
#include "zurin.h"
#include "ipc.h"
#include "screenshot.h"
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Config cfg = {0};
static int config_has_loaded = 0;
static int config_initialized = 0;

/** Number of semantic problems found by the last config_load(). */
static int config_error_total = 0;

int config_error_count(void) { return config_error_total; }

/**
 * @brief Report a semantic configuration problem and count it.
 *
 * Semantic problems (unknown action, invalid color, malformed value) do not
 * stop the compositor: the offending entry is ignored and the rest of the
 * config is used. `zurin -t` uses the counter to fail validation.
 */
static void config_error(const char *fmt, ...) {
  va_list ap;
  fprintf(stderr, "Zurin: ");
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  config_error_total++;
}

/**
 * @brief Warn about keys in a known table that no parser will ever read.
 *
 * Catches typos like `gaps_inn` in sections with a fixed key set. Counted as
 * an error for `zurin -t` because the user clearly meant something.
 */
static void warn_unknown_keys(toml_table_t *tab, const char *section,
                              const char *const *known, size_t known_count) {
  for (int i = 0;; i++) {
    const char *key = toml_key_in(tab, i);
    if (!key)
      break;
    int found = 0;
    for (size_t j = 0; j < known_count; j++) {
      if (strcmp(key, known[j]) == 0) {
        found = 1;
        break;
      }
    }
    if (!found)
      config_error("[%s] unknown key '%s'\n", section, key);
  }
}

/* Default bind arrays. setup_defaults() points these at its own static
 * storage; they live for the whole process and are never freed. */
static size_t default_keys_count = 0;
static size_t default_buttons_count = 0;
static size_t default_gestures_count = 0;
static size_t default_rules_count = 0;
static Key *default_keys = NULL;
static Button *default_buttons = NULL;
static Gesture *default_gestures = NULL;
static Rule *default_rules = NULL;

extern void spawn(const Arg *arg);
extern void focusstack(const Arg *arg);
extern void zoom(const Arg *arg);
extern void view(const Arg *arg);
extern void view_next(const Arg *arg);
extern void view_prev(const Arg *arg);
extern void killclient(const Arg *arg);
extern void togglefloating(const Arg *arg);
extern void togglefullscreen(const Arg *arg);
extern void tag(const Arg *arg);
extern void toggletag(const Arg *arg);
extern void toggleview(const Arg *arg);
extern void focusmon(const Arg *arg);
extern void tagmon(const Arg *arg);
extern void quit(const Arg *arg);
extern void moveresize(const Arg *arg);
extern void chvt(const Arg *arg);
extern void setlayout(const Arg *arg);
extern void dwindle(Monitor *m);

void dwindle(Monitor *m);

static void parse_env(toml_table_t *conf);
static void parse_apps(toml_table_t *conf);
static void parse_autostart(toml_table_t *conf);
static void parse_monitors(toml_table_t *conf);
static void parse_appearance(toml_table_t *conf);
static void parse_keyboard(toml_table_t *conf);
static void parse_keybinds(toml_table_t *conf);
static void parse_mousebinds(toml_table_t *conf);
static void parse_gestures(toml_table_t *conf);
static void parse_rules(toml_table_t *conf);
static void setup_defaults(void);

static void parse_color(const char *str, float out[4]) {
  if (!str || !*str) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    return;
  }

  unsigned int hex = 0;
  int n;
  if (str[0] == '0' && str[1] == 'x')
    n = sscanf(str + 2, "%8x", &hex);
  else if (str[0] == '#')
    n = sscanf(str + 1, "%8x", &hex);
  else
    n = sscanf(str, "%8x", &hex);

  if (n != 1) {
    config_error("invalid color '%s' (using opaque black)\n", str);
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    return;
  }

  out[0] = ((hex >> 24) & 0xFF) / 255.0f;
  out[1] = ((hex >> 16) & 0xFF) / 255.0f;
  out[2] = ((hex >> 8) & 0xFF) / 255.0f;
  out[3] = (hex & 0xFF) / 255.0f;
}

uint32_t parse_modifiers(const char *str) {
  uint32_t mods = 0;

  if (strstr(str, "Super") || strstr(str, "Logo") || strstr(str, "Win"))
    mods |= WLR_MODIFIER_LOGO;
  if (strstr(str, "Shift"))
    mods |= WLR_MODIFIER_SHIFT;
  if (strstr(str, "Ctrl") || strstr(str, "Control"))
    mods |= WLR_MODIFIER_CTRL;
  if (strstr(str, "Alt"))
    mods |= WLR_MODIFIER_ALT;

  return mods;
}

uint32_t parse_key(const char *str) {
  if (!str || !*str)
    return 0;
  return xkb_keysym_from_name(str, XKB_KEYSYM_CASE_INSENSITIVE);
}

static char *expand_path(const char *path) {
  if (!path)
    return NULL;
  if (path[0] == '~') {
    const char *home = getenv("HOME");
    if (home) {
      size_t len = strlen(home) + strlen(path + 1) + 1;
      char *expanded = malloc(len);
      if (expanded)
        snprintf(expanded, len, "%s%s", home, path + 1);
      return expanded;
    }
  }
  return strdup(path);
}

static void setup_defaults(void) {

  static const char *termcmd[] = {"kitty", "--single-instance", NULL};
  static const char *menucmd[] = {"wmenu-run", NULL};

  static Layout layouts[] = {
      {"[@]", dwindle},
      {"><>", NULL},
  };

  static Rule rules[] = {
      {NULL, NULL, 0, 0, -1},
  };

  static MonitorRule monrules[] = {

      {NULL, 1.0f, &layouts[0], WL_OUTPUT_TRANSFORM_NORMAL, -1, -1},
  };

#define MODKEY WLR_MODIFIER_LOGO

  static Key keys[] = {
      {MODKEY, XKB_KEY_q, spawn, {.v = termcmd}},
      {MODKEY, XKB_KEY_p, spawn, {.v = menucmd}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_s, screenshot_take,
       {.i = SCREENSHOT_REGION}},
      {MODKEY, XKB_KEY_j, focusstack, {.i = +1}},
      {MODKEY, XKB_KEY_k, focusstack, {.i = -1}},
      {MODKEY, XKB_KEY_Return, zoom, {0}},
      {MODKEY, XKB_KEY_Tab, killclient, {0}},
      {MODKEY, XKB_KEY_t, setlayout, {.v = &layouts[0]}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_space, togglefloating, {0}},
      {MODKEY, XKB_KEY_space, setlayout, {0}},
      {MODKEY, XKB_KEY_f, togglefullscreen, {0}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_f, setlayout, {.v = &layouts[1]}},
      {MODKEY, XKB_KEY_0, view, {.ui = ~0}},

      {MODKEY, XKB_KEY_1, view, {.ui = 1 << 0}},
      {MODKEY, XKB_KEY_2, view, {.ui = 1 << 1}},
      {MODKEY, XKB_KEY_3, view, {.ui = 1 << 2}},
      {MODKEY, XKB_KEY_4, view, {.ui = 1 << 3}},
      {MODKEY, XKB_KEY_5, view, {.ui = 1 << 4}},
      {MODKEY, XKB_KEY_6, view, {.ui = 1 << 5}},
      {MODKEY, XKB_KEY_7, view, {.ui = 1 << 6}},
      {MODKEY, XKB_KEY_8, view, {.ui = 1 << 7}},
      {MODKEY, XKB_KEY_9, view, {.ui = 1 << 8}},

      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_exclam, tag, {.ui = 1 << 0}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_quotedbl, tag, {.ui = 1 << 1}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_numbersign, tag, {.ui = 1 << 2}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_dollar, tag, {.ui = 1 << 3}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_percent, tag, {.ui = 1 << 4}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_ampersand, tag, {.ui = 1 << 5}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_slash, tag, {.ui = 1 << 6}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_parenleft, tag, {.ui = 1 << 7}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_parenright, tag, {.ui = 1 << 8}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_M, quit, {0}},

      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F1, chvt, {.ui = 1}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F2, chvt, {.ui = 2}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F3, chvt, {.ui = 3}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F4, chvt, {.ui = 4}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F5, chvt, {.ui = 5}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_F6, chvt, {.ui = 6}},

      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_1,
       chvt,
       {.ui = 1}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_2,
       chvt,
       {.ui = 2}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_3,
       chvt,
       {.ui = 3}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_4,
       chvt,
       {.ui = 4}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_5,
       chvt,
       {.ui = 5}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_6,
       chvt,
       {.ui = 6}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_7,
       chvt,
       {.ui = 7}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_8,
       chvt,
       {.ui = 8}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_9,
       chvt,
       {.ui = 9}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_10,
       chvt,
       {.ui = 10}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_11,
       chvt,
       {.ui = 11}},
      {WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT,
       XKB_KEY_XF86Switch_VT_12,
       chvt,
       {.ui = 12}},
  };

  static Button buttons[] = {
      {MODKEY, BTN_LEFT, moveresize, {.ui = CurMove}},
      {MODKEY, BTN_MIDDLE, togglefloating, {0}},
      {MODKEY, BTN_RIGHT, moveresize, {.ui = CurResize}},
  };

  cfg.sloppyfocus = 1;
  cfg.bypass_surface_visibility = 0;
  cfg.borderpx = 2;

  parse_color("0x005577ff", cfg.focuscolor);
  parse_color("0xff0000ff", cfg.urgentcolor);
  parse_color("0x333333ff", cfg.rootcolor);
  parse_color("0x444444ff", cfg.bordercolor);
  cfg.appearance.active_opacity = 1.0f;
  cfg.appearance.inactive_opacity = 1.0f;

  cfg.rules = rules;
  cfg.rules_count = sizeof(rules) / sizeof(rules[0]);

  cfg.layouts = layouts;
  cfg.layouts_count = sizeof(layouts) / sizeof(layouts[0]);

  cfg.monrules = monrules;
  cfg.monrules_count = sizeof(monrules) / sizeof(monrules[0]);

  cfg.keys = keys;
  cfg.keys_count = sizeof(keys) / sizeof(keys[0]);

  cfg.buttons = buttons;
  cfg.buttons_count = sizeof(buttons) / sizeof(buttons[0]);

  static Gesture gestures[] = {
      {GESTURE_SWIPE_LEFT, 3, focusstack, {.i = -1}},
      {GESTURE_SWIPE_RIGHT, 3, focusstack, {.i = +1}},
      {GESTURE_SWIPE_UP, 3, view, {.ui = ~0}},
      {GESTURE_SWIPE_DOWN, 3, togglefloating, {0}},
      {GESTURE_SWIPE_LEFT, 4, view_prev, {0}},
      {GESTURE_SWIPE_RIGHT, 4, view_next, {0}},
  };

  cfg.gestures = gestures;
  cfg.gestures_count = sizeof(gestures) / sizeof(gestures[0]);

  cfg.repeat_rate = 25;
  cfg.repeat_delay = 600;
  cfg.tap_to_click = 1;
  cfg.tap_and_drag = 1;
  cfg.drag_lock = 1;
  cfg.natural_scrolling = 0;
  cfg.disable_while_typing = 1;
  cfg.left_handed = 0;
  cfg.middle_button_emulation = 0;

  cfg.xkb_rules.rules = "";
  cfg.xkb_rules.model = "";
  cfg.xkb_rules.layout = "pt";
  cfg.xkb_rules.variant = "";
  cfg.xkb_rules.options = "";

  cfg.scroll_method = LIBINPUT_CONFIG_SCROLL_2FG;
  cfg.click_method = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
  cfg.log_level = WLR_INFO;

  /* Record the default bind arrays so reloads can rebuild from scratch. */
  default_keys = keys;
  default_keys_count = cfg.keys_count;
  default_buttons = buttons;
  default_buttons_count = cfg.buttons_count;
  default_gestures = gestures;
  default_gestures_count = cfg.gestures_count;
  default_rules = rules;
  default_rules_count = cfg.rules_count;
}

/** Free a NULL-terminated argv array allocated by the bind parsers. */
static void free_argv(char **argv) {
  if (!argv)
    return;
  for (int i = 0; argv[i]; i++)
    free(argv[i]);
  free(argv);
}

/**
 * Free the heap-allocated parts of the TOML portion of a keys array.
 * After parsing, arrays are laid out [TOML binds | static defaults], so the
 * TOML entries are the leading (count - default_keys_count) slots.
 */
static void free_keys_toml(Key *keys, size_t count) {
  if (!keys)
    return;
  size_t toml_count =
      count > default_keys_count ? count - default_keys_count : 0;
  for (size_t i = 0; i < toml_count; i++) {
    if (keys[i].func == spawn && keys[i].arg.v)
      free_argv((char **)keys[i].arg.v);
  }
}

/** Free the heap-allocated parts of the TOML portion of a gestures array. */
static void free_gestures_toml(Gesture *gestures, size_t count) {
  if (!gestures)
    return;
  size_t toml_count =
      count > default_gestures_count ? count - default_gestures_count : 0;
  for (size_t i = 0; i < toml_count; i++) {
    if (gestures[i].func == spawn && gestures[i].arg.v)
      free_argv((char **)gestures[i].arg.v);
  }
}

/** Free the strdup'd id/title of the TOML portion of a rules array. */
static void free_rules_toml(Rule *rules, size_t count) {
  if (!rules)
    return;
  size_t toml_count =
      count > default_rules_count ? count - default_rules_count : 0;
  for (size_t i = 0; i < toml_count; i++) {
    free((void *)rules[i].id);
    free((void *)rules[i].title);
  }
}

/**
 * Free all dynamically allocated bind arrays (TOML portions included).
 * Safe no-op when the arrays still point at static defaults. Nulls the
 * pointers so a second call can never double-free.
 */
static void free_toml_binds(void) {
  if (!config_has_loaded)
    return;
  if (cfg.keys && cfg.keys != default_keys) {
    free_keys_toml(cfg.keys, cfg.keys_count);
    free(cfg.keys);
  }
  cfg.keys = NULL;
  cfg.keys_count = 0;
  if (cfg.buttons && cfg.buttons != default_buttons)
    free(cfg.buttons);
  cfg.buttons = NULL;
  cfg.buttons_count = 0;
  if (cfg.gestures && cfg.gestures != default_gestures) {
    free_gestures_toml(cfg.gestures, cfg.gestures_count);
    free(cfg.gestures);
  }
  cfg.gestures = NULL;
  cfg.gestures_count = 0;
  if (cfg.rules && cfg.rules != default_rules) {
    free_rules_toml(cfg.rules, cfg.rules_count);
    free(cfg.rules);
  }
  cfg.rules = NULL;
  cfg.rules_count = 0;
}

/** Restore the keys array to the static defaults. */
static void reset_keys(void) {
  if (config_has_loaded && cfg.keys && cfg.keys != default_keys) {
    free_keys_toml(cfg.keys, cfg.keys_count);
    free(cfg.keys);
  }
  cfg.keys = default_keys;
  cfg.keys_count = default_keys_count;
}

/** Restore the buttons array to the static defaults. */
static void reset_buttons(void) {
  if (config_has_loaded && cfg.buttons && cfg.buttons != default_buttons)
    free(cfg.buttons);
  cfg.buttons = default_buttons;
  cfg.buttons_count = default_buttons_count;
}

/** Restore the gestures array to the static defaults. */
static void reset_gestures(void) {
  if (config_has_loaded && cfg.gestures && cfg.gestures != default_gestures) {
    free_gestures_toml(cfg.gestures, cfg.gestures_count);
    free(cfg.gestures);
  }
  cfg.gestures = default_gestures;
  cfg.gestures_count = default_gestures_count;
}

/** Restore the rules array to the static defaults. */
static void reset_rules(void) {
  if (config_has_loaded && cfg.rules && cfg.rules != default_rules) {
    free_rules_toml(cfg.rules, cfg.rules_count);
    free(cfg.rules);
  }
  cfg.rules = default_rules;
  cfg.rules_count = default_rules_count;
}

static FILE *try_open_config(char *resolved_path, size_t path_size) {
  FILE *fp = NULL;

  /* Production precedence: XDG_CONFIG_HOME, then ~/.config, then ./config.toml
   * as a dev fallback, then /etc. */
  const char *xdg_config = getenv("XDG_CONFIG_HOME");
  if (xdg_config && xdg_config[0]) {
    snprintf(resolved_path, path_size, "%s/zurin/config.toml", xdg_config);
    fp = fopen(resolved_path, "r");
    if (fp)
      return fp;
  }

  const char *home = getenv("HOME");
  if (home) {
    snprintf(resolved_path, path_size, "%s/.config/zurin/config.toml", home);
    fp = fopen(resolved_path, "r");
    if (fp)
      return fp;
  }

  snprintf(resolved_path, path_size, "./config.toml");
  fp = fopen(resolved_path, "r");
  if (fp)
    return fp;

  snprintf(resolved_path, path_size, "/etc/zurin/config.toml");
  fp = fopen(resolved_path, "r");
  if (fp)
    return fp;

  return NULL;
}

int config_load(const char *path) {

  config_error_total = 0;

  if (!config_initialized) {
    setup_defaults();
    config_initialized = 1;
  }

  char resolved_path[512];
  FILE *fp = NULL;

  if (path && path[0]) {
    strncpy(resolved_path, path, sizeof(resolved_path) - 1);
    resolved_path[sizeof(resolved_path) - 1] = '\0';
    fp = fopen(resolved_path, "r");
  }

  if (!fp) {
    fp = try_open_config(resolved_path, sizeof(resolved_path));
  }

  if (!fp) {
    fprintf(stderr, "Zurin: No config file found (using defaults)\n");
    fprintf(stderr, "  Searched: XDG_CONFIG_HOME, ~/.config/zurin, "
                    "./config.toml, /etc/zurin\n");
    return -2; /* no config file at all: only fatal for `zurin -t` */
  }

  char errbuf[256];
  toml_table_t *conf = toml_parse_file(fp, errbuf, sizeof(errbuf));
  fclose(fp);

  if (!conf) {
    config_error("Config parse error: %s\n", errbuf);
    /* Failed parse: leave the previously loaded config untouched. */
    return -1;
  }

  free(cfg.config_path);
  cfg.config_path = strdup(resolved_path);

  /* parse_apps must run before parse_keybinds so that "spawn terminal" and
   * "spawn menu" resolve against the freshly loaded commands. */
  parse_env(conf);
  parse_apps(conf);
  parse_autostart(conf);
  parse_monitors(conf);
  parse_appearance(conf);
  parse_keyboard(conf);
  parse_keybinds(conf);
  parse_mousebinds(conf);
  parse_gestures(conf);
  parse_rules(conf);

  toml_free(conf);

  config_has_loaded = 1;

  printf("Zurin: Configuration loaded from %s\n", resolved_path);
  return 0;
}

static void parse_env(toml_table_t *conf) {
  toml_table_t *env = toml_table_in(conf, "env");

  char **keys = NULL;
  char **values = NULL;
  size_t n = 0;

  if (env) {
    int count = toml_table_nkval(env);
    if (count > 0) {
      keys = calloc(count, sizeof(char *));
      values = calloc(count, sizeof(char *));
      if (!keys || !values) {
        config_error("out of memory parsing [env]\n");
        free(keys);
        free(values);
        return;
      }

      for (int i = 0;; i++) {
        const char *key = toml_key_in(env, i);
        if (!key)
          break;

        toml_datum_t val = toml_string_in(env, key);
        if (val.ok) {
          keys[n] = strdup(key);
          values[n] = val.u.s;
          n++;
        }
      }
    }
  }

  if (config_has_loaded) {
    for (size_t i = 0; i < cfg.env_count; i++) {
      free(cfg.env_keys[i]);
      free(cfg.env_values[i]);
    }
    free(cfg.env_keys);
    free(cfg.env_values);
  }

  cfg.env_keys = keys;
  cfg.env_values = values;
  cfg.env_count = n;
}

static void parse_apps(toml_table_t *conf) {
  char *terminal = strdup("kitty --single-instance");
  char *menu = strdup("wmenu-run");

  App *new_apps = NULL;
  size_t new_apps_count = 0;

  toml_table_t *apps = toml_table_in(conf, "apps");
  if (apps) {
    int count = 0;
    for (int i = 0; toml_key_in(apps, i) != NULL; i++) {
      count++;
    }

    if (count > 0) {
      new_apps = calloc(count, sizeof(App));
      if (!new_apps) {
        config_error("out of memory parsing [apps]\n");
      } else {
        size_t n = 0;
        for (int i = 0;; i++) {
          const char *key = toml_key_in(apps, i);
          if (!key)
            break;

          toml_datum_t cmd = toml_string_in(apps, key);
          if (cmd.ok) {
            new_apps[n].name = strdup(key);
            new_apps[n].command = cmd.u.s;
            n++;

            /* Update legacy pointers */
            if (strcmp(key, "terminal") == 0) {
              free(terminal);
              terminal = strdup(cmd.u.s);
            }
            if (strcmp(key, "menu") == 0) {
              free(menu);
              menu = strdup(cmd.u.s);
            }
          }
        }
        new_apps_count = n;
      }
    }
  }

  if (config_has_loaded) {
    for (size_t i = 0; i < cfg.apps_count; i++) {
      free(cfg.apps[i].name);
      free(cfg.apps[i].command);
    }
    free(cfg.apps);
    free(cfg.terminal);
    free(cfg.menu);
  }

  cfg.apps = new_apps;
  cfg.apps_count = new_apps_count;
  cfg.terminal = terminal;
  cfg.menu = menu;
}

static void parse_autostart(toml_table_t *conf) {
  toml_array_t *autostart = toml_array_in(conf, "autostart");
  if (!autostart) {
    /* Formato documentado: [autostart]\nautostart = [...] */
    toml_table_t *t = toml_table_in(conf, "autostart");
    if (t)
      autostart = toml_array_in(t, "autostart");
  }

  AutostartCmd *new_autostart = NULL;
  size_t n = 0;

  if (autostart) {
    int count = toml_array_nelem(autostart);
    if (count > 0) {
      new_autostart = calloc(count, sizeof(AutostartCmd));
      if (!new_autostart) {
        config_error("out of memory parsing [autostart]\n");
        return;
      }

      for (int i = 0; i < count; i++) {
        toml_datum_t cmd = toml_string_at(autostart, i);
        if (cmd.ok) {
          new_autostart[n].command = cmd.u.s;
          new_autostart[n].once = 1;
          n++;
        }
      }
    }
  }

  if (config_has_loaded) {
    for (size_t i = 0; i < cfg.autostart_count; i++)
      free(cfg.autostart[i].command);
    free(cfg.autostart);
  }

  cfg.autostart = new_autostart;
  cfg.autostart_count = n;
}

static void parse_monitors(toml_table_t *conf) {
  toml_table_t *monitors = toml_table_in(conf, "monitors");

  MonitorConfig *new_monitors = NULL;
  size_t n = 0;

  if (monitors) {
    int count = toml_table_ntab(monitors);
    if (count > 0) {
      new_monitors = calloc(count, sizeof(MonitorConfig));
      if (!new_monitors) {
        config_error("out of memory parsing [monitors]\n");
        return;
      }

      for (int i = 0;; i++) {
        const char *name = toml_key_in(monitors, i);
        if (!name)
          break;

        toml_table_t *mon = toml_table_in(monitors, name);
        if (!mon)
          continue;

        MonitorConfig *m = &new_monitors[n];
        m->name = strdup(name);
        m->enabled = 1;

        toml_datum_t w = toml_int_in(mon, "width");
        m->width = w.ok ? (int)w.u.i : 1920;

        toml_datum_t h = toml_int_in(mon, "height");
        m->height = h.ok ? (int)h.u.i : 1080;

        toml_datum_t r = toml_int_in(mon, "refresh_rate");
        m->refresh_rate = r.ok ? (int)r.u.i : 60;

        toml_datum_t s = toml_double_in(mon, "scale");
        m->scale = s.ok ? (float)s.u.d : 1.0f;

        toml_datum_t x = toml_int_in(mon, "x");
        m->x = x.ok ? (int)x.u.i : 0;

        toml_datum_t y = toml_int_in(mon, "y");
        m->y = y.ok ? (int)y.u.i : 0;

        n++;
      }
    }
  }

  if (config_has_loaded) {
    for (size_t i = 0; i < cfg.monitor_count; i++)
      free(cfg.monitors[i].name);
    free(cfg.monitors);
  }

  cfg.monitors = new_monitors;
  cfg.monitor_count = n;
}

static void parse_appearance(toml_table_t *conf) {
  cfg.appearance.gaps_in = 5;
  cfg.appearance.gaps_out = 10;
  cfg.appearance.border_width = 2;
  cfg.appearance.active_opacity = 1.0f;
  cfg.appearance.inactive_opacity = 1.0f;
  parse_color("0x005577ff", cfg.appearance.active_border_color);
  parse_color("0x444444ff", cfg.appearance.inactive_border_color);
  parse_color("0x222222ff", cfg.appearance.background_color);

  if (config_has_loaded)
    free(cfg.appearance.wallpaper_path);
  cfg.appearance.wallpaper_path = NULL;

  toml_table_t *settings = toml_table_in(conf, "settings");
  if (!settings)
    return;

  static const char *const settings_keys[] = {"appearance", "keyboard",
                                              "input"};
  warn_unknown_keys(settings, "settings", settings_keys, LENGTH(settings_keys));

  toml_table_t *appearance = toml_table_in(settings, "appearance");
  if (!appearance)
    return;

  static const char *const appearance_keys[] = {
      "gaps_in",       "gaps_out",           "border_width",
      "active_border_color", "inactive_border_color", "wallpaper",
      "wallpaper_mode", "active_opacity",    "inactive_opacity"};
  warn_unknown_keys(appearance, "settings.appearance", appearance_keys,
                    LENGTH(appearance_keys));

  toml_datum_t gaps_in = toml_int_in(appearance, "gaps_in");
  if (gaps_in.ok)
    cfg.appearance.gaps_in = (int)gaps_in.u.i;

  toml_datum_t gaps_out = toml_int_in(appearance, "gaps_out");
  if (gaps_out.ok)
    cfg.appearance.gaps_out = (int)gaps_out.u.i;

  toml_datum_t border = toml_int_in(appearance, "border_width");
  if (border.ok) {
    cfg.appearance.border_width = (int)border.u.i;
    cfg.borderpx = (unsigned int)border.u.i;
  }

  toml_datum_t active = toml_string_in(appearance, "active_border_color");
  if (active.ok) {
    parse_color(active.u.s, cfg.appearance.active_border_color);
    memcpy(cfg.focuscolor, cfg.appearance.active_border_color,
           sizeof(cfg.focuscolor));
    free(active.u.s);
  }

  toml_datum_t inactive = toml_string_in(appearance, "inactive_border_color");
  if (inactive.ok) {
    parse_color(inactive.u.s, cfg.appearance.inactive_border_color);
    memcpy(cfg.bordercolor, cfg.appearance.inactive_border_color,
           sizeof(cfg.bordercolor));
    free(inactive.u.s);
  }

  toml_datum_t opacity_active = toml_double_in(appearance, "active_opacity");
  if (opacity_active.ok) {
    cfg.appearance.active_opacity = (float)opacity_active.u.d;
  }

  toml_datum_t opacity_inactive =
      toml_double_in(appearance, "inactive_opacity");
  if (opacity_inactive.ok) {
    cfg.appearance.inactive_opacity = (float)opacity_inactive.u.d;
  }

  // Wallpaper
  toml_datum_t wp = toml_string_in(appearance, "wallpaper");
  if (wp.ok) {
    cfg.appearance.wallpaper_path = expand_path(wp.u.s);
    free(wp.u.s);
  }

  cfg.appearance.wallpaper_mode = 0; // default fill
  toml_datum_t wpm = toml_int_in(appearance, "wallpaper_mode");
  if (wpm.ok) {
    cfg.appearance.wallpaper_mode = (int)wpm.u.i;
  }
}

static void parse_keyboard(toml_table_t *conf) {
  char *layout = strdup("pt");
  char *variant = strdup("");
  char *options = strdup("");
  cfg.keyboard.repeat_rate = 25;
  cfg.keyboard.repeat_delay = 600;

  toml_table_t *settings = toml_table_in(conf, "settings");
  if (settings) {
    toml_table_t *keyboard = toml_table_in(settings, "keyboard");
    if (keyboard) {
      static const char *const keyboard_keys[] = {
          "layout", "variant", "options", "repeat_rate", "repeat_delay"};
      warn_unknown_keys(keyboard, "settings.keyboard", keyboard_keys,
                        LENGTH(keyboard_keys));

      toml_datum_t l = toml_string_in(keyboard, "layout");
      if (l.ok) {
        free(layout);
        layout = l.u.s;
      }

      toml_datum_t v = toml_string_in(keyboard, "variant");
      if (v.ok) {
        free(variant);
        variant = v.u.s;
      }

      toml_datum_t o = toml_string_in(keyboard, "options");
      if (o.ok) {
        free(options);
        options = o.u.s;
      }

      toml_datum_t rate = toml_int_in(keyboard, "repeat_rate");
      if (rate.ok)
        cfg.keyboard.repeat_rate = (int)rate.u.i;

      toml_datum_t delay = toml_int_in(keyboard, "repeat_delay");
      if (delay.ok)
        cfg.keyboard.repeat_delay = (int)delay.u.i;
    }
  }

  if (config_has_loaded) {
    free(cfg.keyboard.layout);
    free(cfg.keyboard.variant);
    free(cfg.keyboard.options);
  }

  cfg.keyboard.layout = layout;
  cfg.keyboard.variant = variant;
  cfg.keyboard.options = options;

  /* Keep xkb_rule_names pointing at the freshly allocated strings so reloads
   * never leave them dangling at the previous heap allocations (C10). */
  cfg.xkb_rules.layout = cfg.keyboard.layout;
  cfg.xkb_rules.variant = cfg.keyboard.variant;
  cfg.xkb_rules.options = cfg.keyboard.options;

  cfg.repeat_rate = cfg.keyboard.repeat_rate;
  cfg.repeat_delay = cfg.keyboard.repeat_delay;
}

static void (*get_action_func(const char *name))(const Arg *arg) {
  if (strcmp(name, "spawn") == 0)
    return spawn;
  if (strcmp(name, "focusstack") == 0)
    return focusstack;
  if (strcmp(name, "zoom") == 0)
    return zoom;
  if (strcmp(name, "view") == 0)
    return view;
  if (strcmp(name, "workspace") == 0)
    return view;
  if (strcmp(name, "kill") == 0 || strcmp(name, "killclient") == 0)
    return killclient;
  if (strcmp(name, "toggle_floating") == 0 ||
      strcmp(name, "togglefloating") == 0)
    return togglefloating;
  if (strcmp(name, "fullscreen") == 0 || strcmp(name, "togglefullscreen") == 0)
    return togglefullscreen;
  if (strcmp(name, "tag") == 0 || strcmp(name, "move_to_workspace") == 0)
    return tag;
  if (strcmp(name, "toggletag") == 0)
    return toggletag;
  if (strcmp(name, "toggleview") == 0)
    return toggleview;
  if (strcmp(name, "focusmon") == 0)
    return focusmon;
  if (strcmp(name, "tagmon") == 0)
    return tagmon;
  if (strcmp(name, "quit") == 0)
    return quit;
  if (strcmp(name, "chvt") == 0)
    return chvt;
  if (strcmp(name, "setlayout") == 0)
    return setlayout;
  if (strcmp(name, "screenshot") == 0)
    return screenshot_take;
  return NULL;
}

static void parse_keybinds(toml_table_t *conf) {
  toml_table_t *keys = toml_table_in(conf, "keybinds");
  if (!keys || toml_table_nkval(keys) <= 0) {
    reset_keys();
    return;
  }

  int count = toml_table_nkval(keys);

  Key *new_keys = calloc(default_keys_count + count, sizeof(Key));
  if (!new_keys) {
    config_error("out of memory parsing [keybinds]\n");
    return;
  }

  /* keybinding() is first-wins, so TOML binds must come BEFORE the defaults
   * to be able to override them: [TOML | defaults]. */
  int added = 0;
  for (int i = 0;; i++) {
    const char *keystr = toml_key_in(keys, i);
    if (!keystr)
      break;

    toml_datum_t val = toml_string_in(keys, keystr);
    if (!val.ok)
      continue;

    Key *k = &new_keys[added];

    char *kdup = strdup(keystr);
    char *token = strtok(kdup, "+");
    uint32_t mod = 0;
    while (token) {
      char *next = strtok(NULL, "+");
      if (next) {
        mod |= parse_modifiers(token);
      } else {
        k->keysym = parse_key(token);
      }
      token = next;
    }
    k->mod = mod;
    free(kdup);

    char *vdup = strdup(val.u.s);
    char *cmd = strtok(vdup, " ");
    char *argstr = strtok(NULL, "");

    if (cmd) {
      k->func = get_action_func(cmd);
      if (!k->func)
        config_error("keybind '%s': unknown action '%s' (ignored)\n", keystr,
                     cmd);
    }

    if (k->func) {
      if (strcmp(cmd, "spawn") == 0) {
        if (!argstr) {
          config_error(
              "keybind '%s': spawn requires a command (ignored)\n", keystr);
          k->func = NULL;
        } else {
          char *cmd_to_parse = strdup(argstr);

          if (strcmp(argstr, "terminal") == 0 && cfg.terminal) {
            free(cmd_to_parse);
            cmd_to_parse = strdup(cfg.terminal);
          } else if (strcmp(argstr, "menu") == 0 && cfg.menu) {
            free(cmd_to_parse);
            cmd_to_parse = strdup(cfg.menu);
          }

          int argc = 0;
          char *tmp = strdup(cmd_to_parse);
          char *t = strtok(tmp, " ");
          while (t) {
            argc++;
            t = strtok(NULL, " ");
          }
          free(tmp);

          if (argc == 0) {
            /* e.g. "spawn   " (whitespace only) — argv would be empty. */
            config_error(
                "keybind '%s': spawn requires a command (ignored)\n", keystr);
            k->func = NULL;
          } else {
            char **argv = calloc(argc + 2, sizeof(char *));
            if (!argv) {
              config_error("out of memory parsing [keybinds]\n");
              k->func = NULL;
            } else {
              int ac = 0;
              char *p = strtok(cmd_to_parse, " ");
              while (p) {
                argv[ac++] = strdup(p);
                p = strtok(NULL, " ");
              }
              k->arg.v = (const void *)argv;
            }
          }
          free(cmd_to_parse);
        }
      } else if (strcmp(cmd, "setlayout") == 0 && argstr) {
        int idx = atoi(argstr) - 1;
        if (idx >= 0 && idx < (int)cfg.layouts_count && cfg.layouts) {
          k->arg.v = (const void *)&cfg.layouts[idx];
        } else {
          config_error("keybind '%s': setlayout: invalid layout '%s' "
                       "(ignored)\n",
                       keystr, argstr);
          k->func = NULL;
        }
      } else if (strcmp(cmd, "workspace") == 0 && argstr) {
        int ws = atoi(argstr);
        if (ws >= 1 && ws <= 10)
          k->arg.ui = 1 << (ws - 1);
      } else if (strcmp(cmd, "move_to_workspace") == 0 && argstr) {
        int ws = atoi(argstr);
        if (ws >= 1 && ws <= 10)
          k->arg.ui = 1 << (ws - 1);
      } else if (strcmp(cmd, "chvt") == 0 && argstr) {
        k->arg.ui = atoi(argstr);
      } else if (strcmp(cmd, "screenshot") == 0) {
        if (argstr && strcmp(argstr, "window") == 0) {
          k->arg.i = SCREENSHOT_WINDOW;
        } else if (argstr && strcmp(argstr, "output") == 0) {
          k->arg.i = SCREENSHOT_OUTPUT;
        } else if (argstr && strcmp(argstr, "region") == 0) {
          k->arg.i = SCREENSHOT_REGION;
        } else {
          config_error("keybind '%s': screenshot requires region|window|"
                       "output (ignored)\n",
                       keystr);
          k->func = NULL;
        }
      } else if (argstr) {
        k->arg.ui = atoi(argstr);
      }
    }

    free(vdup);
    free(val.u.s); /* C2: toml_string_in returns a heap copy */
    added++;
  }

  /* Defaults trail the TOML binds; keybinding() is first-wins so TOML
   * entries shadow same-key defaults. */
  if (default_keys_count > 0)
    memcpy(new_keys + added, default_keys, default_keys_count * sizeof(Key));

  if (config_has_loaded && cfg.keys && cfg.keys != default_keys) {
    free_keys_toml(cfg.keys, cfg.keys_count);
    free(cfg.keys);
  }

  cfg.keys = new_keys;
  cfg.keys_count = added + default_keys_count;
}

static uint32_t parse_mouse_button(const char *str) {
  if (!str) return 0;
  if (strcmp(str, "Left") == 0) return BTN_LEFT;
  if (strcmp(str, "Right") == 0) return BTN_RIGHT;
  if (strcmp(str, "Middle") == 0) return BTN_MIDDLE;
  if (strcmp(str, "Side") == 0) return BTN_SIDE;
  if (strcmp(str, "Extra") == 0) return BTN_EXTRA;
  return 0;
}

static void (*get_mouse_action_func(const char *name))(const Arg *arg) {
  if (strcmp(name, "move") == 0) return moveresize;
  if (strcmp(name, "resize") == 0) return moveresize;
  if (strcmp(name, "toggle_floating") == 0) return togglefloating;
  if (strcmp(name, "togglefloating") == 0) return togglefloating;
  if (strcmp(name, "kill") == 0) return killclient;
  return NULL;
}

static void parse_mousebinds(toml_table_t *conf) {
  toml_table_t *mouse = toml_table_in(conf, "keybinds");
  if (!mouse) {
    reset_buttons();
    return;
  }
  mouse = toml_table_in(mouse, "mouse");
  if (!mouse) {
    reset_buttons();
    return;
  }

  int count = toml_table_nkval(mouse);
  if (count <= 0) {
    reset_buttons();
    return;
  }

  Button *new_buttons = calloc(default_buttons_count + count, sizeof(Button));
  if (!new_buttons) {
    config_error("out of memory parsing [keybinds.mouse]\n");
    return;
  }

  /* buttonpress() is first-wins: TOML binds come BEFORE the defaults. */
  int added = 0;
  for (int i = 0;; i++) {
    const char *keystr = toml_key_in(mouse, i);
    if (!keystr) break;

    toml_datum_t val = toml_string_in(mouse, keystr);
    if (!val.ok) continue;

    Button *b = &new_buttons[added];

    char *kdup = strdup(keystr);
    char *token = strtok(kdup, "+");
    uint32_t mod = 0;
    while (token) {
      char *next = strtok(NULL, "+");
      if (next) {
        mod |= parse_modifiers(token);
      } else {
        b->button = parse_mouse_button(token);
      }
      token = next;
    }
    b->mod = mod;
    free(kdup);

    char *action = strdup(val.u.s);
    if (action) {
      b->func = get_mouse_action_func(action);
      if (!b->func)
        config_error("mousebind '%s': unknown action '%s' (ignored)\n",
                     keystr, action);
    }
    if (b->func) {
      if (strcmp(action, "move") == 0)
        b->arg.ui = CurMove;
      else if (strcmp(action, "resize") == 0)
        b->arg.ui = CurResize;
    }
    free(action);
    free(val.u.s);

    if (b->button && b->func)
      added++;
  }

  /* Defaults trail the TOML binds so TOML entries win. */
  if (default_buttons_count > 0)
    memcpy(new_buttons + added, default_buttons,
           default_buttons_count * sizeof(Button));

  if (config_has_loaded && cfg.buttons && cfg.buttons != default_buttons)
    free(cfg.buttons);

  cfg.buttons = new_buttons;
  cfg.buttons_count = added + default_buttons_count;
}

static int parse_gesture_type(const char *str) {
  if (!str) return -1;
  if (strcmp(str, "swipe") == 0) return 0;
  if (strcmp(str, "pinch") == 0) return 1;
  return -1;
}

static int parse_gesture_direction(const char *str, int type) {
  if (!str) return -1;
  if (type == 0) {
    if (strcmp(str, "up") == 0) return GESTURE_SWIPE_UP;
    if (strcmp(str, "down") == 0) return GESTURE_SWIPE_DOWN;
    if (strcmp(str, "left") == 0) return GESTURE_SWIPE_LEFT;
    if (strcmp(str, "right") == 0) return GESTURE_SWIPE_RIGHT;
  } else if (type == 1) {
    if (strcmp(str, "in") == 0) return GESTURE_PINCH_IN;
    if (strcmp(str, "out") == 0) return GESTURE_PINCH_OUT;
  }
  return -1;
}

static void parse_gestures(toml_table_t *conf) {
  toml_table_t *gestures = toml_table_in(conf, "gestures");
  if (!gestures || toml_table_nkval(gestures) <= 0) {
    reset_gestures();
    return;
  }

  int count = toml_table_nkval(gestures);

  Gesture *new_gestures = calloc(default_gestures_count + count, sizeof(Gesture));
  if (!new_gestures) {
    config_error("out of memory parsing [gestures]\n");
    return;
  }

  /* Gestures are matched first-wins: TOML entries come BEFORE the defaults. */
  int added = 0;
  for (int i = 0;; i++) {
    const char *keystr = toml_key_in(gestures, i);
    if (!keystr) break;

    toml_datum_t val = toml_string_in(gestures, keystr);
    if (!val.ok) continue;

    Gesture *g = &new_gestures[added];

    char *kdup = strdup(keystr);
    char *token = strtok(kdup, ":");
    int type_idx = 0;
    int gesture = -1;

    int parse_ok = 1;
    while (token && parse_ok) {
      switch (type_idx) {
      case 0:
        gesture = parse_gesture_type(token);
        if (gesture < 0) { parse_ok = 0; break; }
        break;
      case 1:
        g->fingers = atoi(token);
        break;
      case 2:
        gesture = parse_gesture_direction(token, gesture >= 0 && gesture < 2 ? gesture : 0);
        break;
      }
      token = strtok(NULL, ":");
      type_idx++;
    }
    free(kdup);

    if (gesture < 0 || !parse_ok) {
      config_error("gesture '%s': malformed gesture (ignored)\n", keystr);
      free(val.u.s);
      continue;
    }
    g->gesture = gesture;

    char *vdup = strdup(val.u.s);
    char *cmd = strtok(vdup, " ");
    char *argstr = strtok(NULL, "");

    if (cmd) {
      g->func = get_action_func(cmd);
      if (!g->func)
        config_error("gesture '%s': unknown action '%s' (ignored)\n", keystr,
                     cmd);
    }

    if (g->func) {
      if (strcmp(cmd, "spawn") == 0) {
        if (!argstr) {
          config_error(
              "gesture '%s': spawn requires a command (ignored)\n", keystr);
          g->func = NULL;
        } else {
          char *cmd_to_parse = strdup(argstr);
          if (strcmp(argstr, "terminal") == 0 && cfg.terminal) {
            free(cmd_to_parse);
            cmd_to_parse = strdup(cfg.terminal);
          } else if (strcmp(argstr, "menu") == 0 && cfg.menu) {
            free(cmd_to_parse);
            cmd_to_parse = strdup(cfg.menu);
          }
          int argc = 0;
          char *tmp = strdup(cmd_to_parse);
          char *t = strtok(tmp, " ");
          while (t) { argc++; t = strtok(NULL, " "); }
          free(tmp);
          if (argc == 0) {
            /* e.g. "spawn   " (whitespace only) — argv would be empty. */
            config_error(
                "gesture '%s': spawn requires a command (ignored)\n", keystr);
            g->func = NULL;
          } else {
            char **argv = calloc(argc + 2, sizeof(char *));
            if (!argv) {
              config_error("out of memory parsing [gestures]\n");
              g->func = NULL;
            } else {
              int ac = 0;
              char *p = strtok(cmd_to_parse, " ");
              while (p) { argv[ac++] = strdup(p); p = strtok(NULL, " "); }
              g->arg.v = (const void *)argv;
            }
          }
          free(cmd_to_parse);
        }
      } else if ((strcmp(cmd, "workspace") == 0 || strcmp(cmd, "view") == 0) && argstr) {
        int ws = atoi(argstr);
        if (ws >= 1 && ws <= 10) g->arg.ui = 1 << (ws - 1);
        else if (strcmp(argstr, "all") == 0) g->arg.ui = ~0;
      } else if (argstr) {
        g->arg.ui = atoi(argstr);
      }
    }

    free(vdup);
    free(val.u.s);
    added++;
  }

  /* Defaults trail the TOML gestures so TOML entries win. */
  if (default_gestures_count > 0)
    memcpy(new_gestures + added, default_gestures,
           default_gestures_count * sizeof(Gesture));

  if (config_has_loaded && cfg.gestures && cfg.gestures != default_gestures) {
    free_gestures_toml(cfg.gestures, cfg.gestures_count);
    free(cfg.gestures);
  }

  cfg.gestures = new_gestures;
  cfg.gestures_count = added + default_gestures_count;
}

static void parse_rules(toml_table_t *conf) {
  toml_table_t *rules = toml_table_in(conf, "rules");
  if (!rules || toml_table_ntab(rules) <= 0) {
    reset_rules();
    return;
  }

  int count = toml_table_ntab(rules);

  Rule *new_rules = calloc(default_rules_count + count, sizeof(Rule));
  if (!new_rules) {
    config_error("out of memory parsing [rules]\n");
    return;
  }

  /* applyrules() stops at the first match: TOML rules come BEFORE the
   * defaults so they can override them. */
  int added = 0;
  for (int i = 0;; i++) {
    const char *key = toml_key_in(rules, i);
    if (!key) break;

    toml_table_t *rule = toml_table_in(rules, key);
    if (!rule) continue;

    Rule *r = &new_rules[added];

    toml_datum_t id_val = toml_string_in(rule, "id");
    if (id_val.ok) { r->id = id_val.u.s; }
    else { r->id = strdup(key); }

    toml_datum_t title = toml_string_in(rule, "title");
    if (title.ok) r->title = title.u.s;

    toml_datum_t floating = toml_bool_in(rule, "floating");
    if (floating.ok) r->isfloating = floating.u.b;

    toml_datum_t tags_val = toml_int_in(rule, "tags");
    if (tags_val.ok) {
      int64_t tags = tags_val.u.i;
      if (tags >= 1 && tags <= TAGCOUNT) {
        r->tags = 1u << (tags - 1);
      } else {
        config_error("rule '%s': invalid tags value %ld (ignored)\n", key,
                     (long)tags);
      }
    }

    toml_datum_t mon_idx = toml_int_in(rule, "monitor");
    if (mon_idx.ok) r->monitor = (int)mon_idx.u.i;

    added++;
  }

  /* Defaults trail the TOML rules so TOML entries win. */
  if (default_rules_count > 0)
    memcpy(new_rules + added, default_rules, default_rules_count * sizeof(Rule));

  if (config_has_loaded && cfg.rules && cfg.rules != default_rules) {
    free_rules_toml(cfg.rules, cfg.rules_count);
    free(cfg.rules);
  }

  cfg.rules = new_rules;
  cfg.rules_count = added + default_rules_count;
}

void config_apply_env(void) {
  for (size_t i = 0; i < cfg.env_count; i++) {
    setenv(cfg.env_keys[i], cfg.env_values[i], 1);
  }
}

void config_run_autostart(void) {
  for (size_t i = 0; i < cfg.autostart_count; i++) {
    if (fork() == 0) {
      setsid();
      execl("/bin/sh", "/bin/sh", "-c", cfg.autostart[i].command, NULL);
      _exit(1);
    }
  }
}

void config_reload(void) {
  if (cfg.config_path) {
    config_load(cfg.config_path);
  }
}

void config_reapply_keyboard(void) {
  struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!context) return;
  struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &cfg.xkb_rules,
                                                        XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (keymap) {
    wlr_keyboard_set_keymap(&kb_group->wlr_group->keyboard, keymap);
    wlr_keyboard_set_repeat_info(&kb_group->wlr_group->keyboard,
                                 cfg.repeat_rate, cfg.repeat_delay);
    xkb_keymap_unref(keymap);
  }
  xkb_context_unref(context);
}

void config_reapply_touchpad(struct libinput_device *device) {
  if (!device) return;

  if (libinput_device_config_tap_get_finger_count(device)) {
    libinput_device_config_tap_set_enabled(device, cfg.tap_to_click);
    libinput_device_config_tap_set_drag_enabled(device, cfg.tap_and_drag);
    libinput_device_config_tap_set_drag_lock_enabled(device, cfg.drag_lock);
    libinput_device_config_tap_set_button_map(device, cfg.button_map);
  }
  if (libinput_device_config_scroll_has_natural_scroll(device))
    libinput_device_config_scroll_set_natural_scroll_enabled(device, cfg.natural_scrolling);
  if (libinput_device_config_dwt_is_available(device))
    libinput_device_config_dwt_set_enabled(device, cfg.disable_while_typing);
  if (libinput_device_config_left_handed_is_available(device))
    libinput_device_config_left_handed_set(device, cfg.left_handed);
  if (libinput_device_config_middle_emulation_is_available(device))
    libinput_device_config_middle_emulation_set_enabled(device, cfg.middle_button_emulation);
  if (libinput_device_config_scroll_get_methods(device) != LIBINPUT_CONFIG_SCROLL_NO_SCROLL)
    libinput_device_config_scroll_set_method(device, cfg.scroll_method);
  if (libinput_device_config_click_get_methods(device) != LIBINPUT_CONFIG_CLICK_METHOD_NONE)
    libinput_device_config_click_set_method(device, cfg.click_method);
  if (libinput_device_config_send_events_get_modes(device))
    libinput_device_config_send_events_set_mode(device, cfg.send_events_mode);
  if (libinput_device_config_accel_is_available(device)) {
    libinput_device_config_accel_set_profile(device, cfg.accel_profile);
    libinput_device_config_accel_set_speed(device, cfg.accel_speed);
  }
}

void config_reapply_all(void) {
  config_reapply_keyboard();

  cfg.borderpx = cfg.appearance.border_width;
  memcpy(cfg.focuscolor, cfg.appearance.active_border_color, sizeof(cfg.focuscolor));
  memcpy(cfg.bordercolor, cfg.appearance.inactive_border_color, sizeof(cfg.bordercolor));

  ipc_invalidate_apps_cache();

  Monitor *m;
  wl_list_for_each(m, &mons, link) {
    arrange(m);
  }
}

void config_cleanup(void) {
  free(cfg.config_path);
  free(cfg.terminal);
  free(cfg.menu);

  if (config_has_loaded) {
    for (size_t i = 0; i < cfg.env_count; i++) {
      free(cfg.env_keys[i]);
      free(cfg.env_values[i]);
    }
    free(cfg.env_keys);
    free(cfg.env_values);

    for (size_t i = 0; i < cfg.autostart_count; i++) {
      free(cfg.autostart[i].command);
    }
    free(cfg.autostart);

    for (size_t i = 0; i < cfg.apps_count; i++) {
      free(cfg.apps[i].name);
      free(cfg.apps[i].command);
    }
    free(cfg.apps);

    for (size_t i = 0; i < cfg.monitor_count; i++) {
      free(cfg.monitors[i].name);
    }
    free(cfg.monitors);

    free(cfg.appearance.wallpaper_path);
    free(cfg.keyboard.layout);
    free(cfg.keyboard.variant);
    free(cfg.keyboard.options);

    free_toml_binds();
  }

  memset(&cfg, 0, sizeof(cfg));
}