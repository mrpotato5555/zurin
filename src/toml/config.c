#include "toml.h"
#include "zurin.h"
#include "ipc.h"
#include "screenshot.h"
#include <ctype.h>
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

static void parse_env(toml_table_t *conf);
static void parse_apps(toml_table_t *conf);
static void parse_autostart(toml_table_t *conf);
static void parse_monitors(toml_table_t *conf);
static void parse_appearance(toml_table_t *conf);
static void parse_keyboard(toml_table_t *conf);
static void parse_input(toml_table_t *conf);
static void parse_keybinds(toml_table_t *conf);
static void parse_submaps(toml_table_t *conf);
static void parse_mousebinds(toml_table_t *conf);
static void parse_gestures(toml_table_t *conf);
static void parse_rules(toml_table_t *conf);
static void validate_mode_targets(void);
static void setup_defaults(void);

/**
 * Parse a colour into premultiplied-ready RGBA floats.
 *
 * Canonical format: `#RRGGBBAA` (alpha last). `#RRGGBB`, `RRGGBB`,
 * `RRGGBBAA` and the `0x` prefix are accepted too; a missing alpha means
 * opaque. See docs/design-system.md. On invalid input `out` is left
 * untouched so the caller keeps its previous/default value.
 */
static void parse_color(const char *str, float out[4]) {
  if (!str || !*str) {
    config_error("invalid color '' (empty)\n");
    return;
  }

  const char *hex_str = str;
  if (hex_str[0] == '#')
    hex_str++;
  else if (hex_str[0] == '0' && (hex_str[1] == 'x' || hex_str[1] == 'X'))
    hex_str += 2;

  size_t len = strlen(hex_str);
  if (len != 6 && len != 8) {
    config_error("invalid color '%s' (expected RRGGBB or RRGGBBAA)\n", str);
    return;
  }
  for (size_t i = 0; i < len; i++) {
    if (!isxdigit((unsigned char)hex_str[i])) {
      config_error("invalid color '%s' (not hexadecimal)\n", str);
      return;
    }
  }

  unsigned int hex = (unsigned int)strtoul(hex_str, NULL, 16);
  unsigned int r, g, b, a;
  if (len == 8) {
    r = (hex >> 24) & 0xFF;
    g = (hex >> 16) & 0xFF;
    b = (hex >> 8) & 0xFF;
    a = hex & 0xFF;
  } else {
    r = (hex >> 16) & 0xFF;
    g = (hex >> 8) & 0xFF;
    b = hex & 0xFF;
    a = 0xFF;
  }

  out[0] = r / 255.0f;
  out[1] = g / 255.0f;
  out[2] = b / 255.0f;
  out[3] = a / 255.0f;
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
      {.monitor = -1},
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

  /* Palette: Pure Black + Blue, see docs/design-system.md. */
  parse_color("0x3b82f6ff", cfg.focuscolor);
  parse_color("0xef4444ff", cfg.urgentcolor);
  parse_color("0x000000ff", cfg.rootcolor);
  parse_color("0x1e3a5fff", cfg.bordercolor);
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
  cfg.accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
  cfg.accel_speed = 0.0;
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
  for (size_t i = 0; i < toml_count; i++)
    action_free_arg(keys[i].func, &keys[i].arg);
}

/** Free the heap-allocated parts of the TOML portion of a gestures array. */
static void free_gestures_toml(Gesture *gestures, size_t count) {
  if (!gestures)
    return;
  size_t toml_count =
      count > default_gestures_count ? count - default_gestures_count : 0;
  for (size_t i = 0; i < toml_count; i++)
    action_free_arg(gestures[i].func, &gestures[i].arg);
}

/** Free the heap parts (strings and regexes) of the TOML rules array. */
static void free_rules_toml(Rule *rules, size_t count) {
  if (!rules)
    return;
  size_t toml_count =
      count > default_rules_count ? count - default_rules_count : 0;
  for (size_t i = 0; i < toml_count; i++) {
    free((void *)rules[i].id);
    free((void *)rules[i].title);
    free(rules[i].monitor_name);
    if (rules[i].set & RULE_ID_REGEX)
      regfree(&rules[i].id_re);
    if (rules[i].set & RULE_TITLE_REGEX)
      regfree(&rules[i].title_re);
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
  parse_input(conf);
  parse_keybinds(conf);
  parse_submaps(conf);
  parse_mousebinds(conf);
  parse_gestures(conf);
  parse_rules(conf);
  validate_mode_targets();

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
  /* Palette: Pure Black + Blue, see docs/design-system.md. */
  parse_color("0x3b82f6ff", cfg.appearance.active_border_color);
  parse_color("0x1e3a5fff", cfg.appearance.inactive_border_color);
  parse_color("0x000000ff", cfg.appearance.background_color);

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
  if (!opacity_active.ok) {
    toml_datum_t oi = toml_int_in(appearance, "active_opacity");
    if (oi.ok) {
      opacity_active.ok = 1;
      opacity_active.u.d = (double)oi.u.i;
    }
  }
  if (opacity_active.ok) {
    double v = opacity_active.u.d;
    if (v < 0.0 || v > 1.0) {
      config_error("settings.appearance: active_opacity must be between 0.0 "
                   "and 1.0 (clamped)\n");
      v = v < 0.0 ? 0.0 : 1.0;
    }
    cfg.appearance.active_opacity = (float)v;
  }

  toml_datum_t opacity_inactive =
      toml_double_in(appearance, "inactive_opacity");
  if (!opacity_inactive.ok) {
    toml_datum_t oi = toml_int_in(appearance, "inactive_opacity");
    if (oi.ok) {
      opacity_inactive.ok = 1;
      opacity_inactive.u.d = (double)oi.u.i;
    }
  }
  if (opacity_inactive.ok) {
    double v = opacity_inactive.u.d;
    if (v < 0.0 || v > 1.0) {
      config_error("settings.appearance: inactive_opacity must be between 0.0 "
                   "and 1.0 (clamped)\n");
      v = v < 0.0 ? 0.0 : 1.0;
    }
    cfg.appearance.inactive_opacity = (float)v;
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

  /* Snapshot the TOML gaps so IPC `gaps reset` can restore them. */
  cfg.appearance.gaps_in_saved = cfg.appearance.gaps_in;
  cfg.appearance.gaps_out_saved = cfg.appearance.gaps_out;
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

/**
 * Parse [settings.input]. Only the options that are commonly tweaked are
 * exposed; every other libinput option keeps its built-in default.
 */
static void parse_input(toml_table_t *conf) {
  toml_table_t *settings = toml_table_in(conf, "settings");
  if (!settings)
    return;
  toml_table_t *input = toml_table_in(settings, "input");
  if (!input)
    return;

  static const char *const input_keys[] = {"natural_scroll", "accel_speed",
                                           "accel_profile", "invert_buttons"};
  warn_unknown_keys(input, "settings.input", input_keys, LENGTH(input_keys));

  toml_datum_t natural = toml_bool_in(input, "natural_scroll");
  if (natural.ok)
    cfg.natural_scrolling = natural.u.b;

  toml_datum_t speed = toml_double_in(input, "accel_speed");
  if (!speed.ok) {
    toml_datum_t si = toml_int_in(input, "accel_speed");
    if (si.ok) {
      speed.ok = 1;
      speed.u.d = (double)si.u.i;
    }
  }
  if (speed.ok) {
    double v = speed.u.d;
    if (v < -1.0 || v > 1.0) {
      config_error("settings.input: accel_speed must be between -1.0 and 1.0 "
                   "(clamped)\n");
      v = v < -1.0 ? -1.0 : 1.0;
    }
    cfg.accel_speed = v;
  }

  toml_datum_t profile = toml_string_in(input, "accel_profile");
  if (profile.ok) {
    if (strcmp(profile.u.s, "adaptive") == 0)
      cfg.accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
    else if (strcmp(profile.u.s, "flat") == 0)
      cfg.accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT;
    else
      config_error("settings.input: unknown accel_profile '%s' "
                   "(adaptive|flat expected, ignored)\n",
                   profile.u.s);
    free(profile.u.s);
  }

  toml_datum_t invert = toml_bool_in(input, "invert_buttons");
  if (invert.ok)
    cfg.left_handed = invert.u.b;
}

/**
 * Parse every string key-value pair of a keybinds table.
 *
 * `ctx` names the table in error messages ("keybind" or "submap 'resize'
 * key"). Failed actions still occupy a slot (func == NULL) so callers can
 * keep appending defaults with simple indexes.
 */
static size_t parse_keys_table(toml_table_t *tab, Key *keys, size_t cap,
                               const char *ctx) {
  size_t added = 0;
  for (int i = 0; added < cap; i++) {
    const char *keystr = toml_key_in(tab, i);
    if (!keystr)
      break;

    toml_datum_t val = toml_string_in(tab, keystr);
    if (!val.ok)
      continue;

    Key *k = &keys[added];

    char *kdup = strdup(keystr);
    char *token = strtok(kdup, "+");
    uint32_t mod = 0;
    while (token) {
      char *next = strtok(NULL, "+");
      if (next)
        mod |= parse_modifiers(token);
      else
        k->keysym = parse_key(token);
      token = next;
    }
    k->mod = mod;
    free(kdup);

    char errbuf[256];
    if (action_parse(val.u.s, &k->func, &k->arg, errbuf, sizeof(errbuf)) < 0)
      config_error("%s '%s': %s (ignored)\n", ctx, keystr, errbuf);

    free(val.u.s); /* toml_string_in returns a heap copy */
    added++;
  }
  return added;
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
  size_t added = parse_keys_table(keys, new_keys, (size_t)count, "keybind");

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

/** Free every submap and its binds (submap keys are TOML-only arrays). */
static void free_submaps(void) {
  if (!cfg.submaps)
    return;
  for (size_t i = 0; i < cfg.submaps_count; i++) {
    for (size_t k = 0; k < cfg.submaps[i].keys_count; k++)
      action_free_arg(cfg.submaps[i].keys[k].func,
                      &cfg.submaps[i].keys[k].arg);
    free(cfg.submaps[i].keys);
    free(cfg.submaps[i].name);
  }
  free(cfg.submaps);
  cfg.submaps = NULL;
  cfg.submaps_count = 0;
}

/**
 * Parse [keybinds.<name>] submaps. `mouse` stays reserved for mousebinds.
 *
 * The active submap is preserved across reloads when its name still exists.
 */
static void parse_submaps(toml_table_t *conf) {
  char *active_name =
      cfg.active_submap ? strdup(cfg.active_submap->name) : NULL;
  cfg.active_submap = NULL;
  free_submaps();

  toml_table_t *keys = toml_table_in(conf, "keybinds");
  if (keys && toml_table_ntab(keys) > 0) {
    int ntab = toml_table_ntab(keys);
    Submap *subs = calloc((size_t)ntab, sizeof(Submap));
    if (!subs) {
      config_error("out of memory parsing [keybinds] submaps\n");
    } else {
      size_t added = 0;
      for (int i = 0;; i++) {
        const char *name = toml_key_in(keys, i);
        if (!name)
          break;
        toml_table_t *tab = toml_table_in(keys, name);
        if (!tab || strcmp(name, "mouse") == 0)
          continue;

        int count = toml_table_nkval(tab);
        Submap *s = &subs[added];
        s->name = strdup(name);
        s->keys = calloc(count > 0 ? (size_t)count : 1, sizeof(Key));
        if (!s->name || !s->keys) {
          config_error("out of memory parsing submap '%s'\n", name);
          free(s->name);
          free(s->keys);
          continue;
        }
        char ctx[128];
        snprintf(ctx, sizeof(ctx), "submap '%s' key", name);
        s->keys_count = parse_keys_table(tab, s->keys, (size_t)count, ctx);
        added++;
      }
      cfg.submaps = subs;
      cfg.submaps_count = added;
    }
  }

  if (active_name) {
    if (strcmp(active_name, "default") != 0) {
      for (size_t i = 0; i < cfg.submaps_count; i++) {
        if (strcmp(cfg.submaps[i].name, active_name) == 0) {
          cfg.active_submap = &cfg.submaps[i];
          break;
        }
      }
    }
    free(active_name);
  }
}

/** Report `mode <name>` actions that point at a submap that does not exist. */
static void validate_mode_key(const Key *k) {
  if (k->func != setmode || !k->arg.v)
    return;
  const char *name = k->arg.v;
  if (strcmp(name, "default") == 0)
    return;
  for (size_t i = 0; i < cfg.submaps_count; i++) {
    if (strcmp(cfg.submaps[i].name, name) == 0)
      return;
  }
  config_error("keybind: unknown submap '%s' (mode action ignored)\n", name);
}

static void validate_mode_targets(void) {
  size_t toml_keys = cfg.keys_count > default_keys_count
                         ? cfg.keys_count - default_keys_count
                         : 0;
  for (size_t i = 0; i < toml_keys; i++)
    validate_mode_key(&cfg.keys[i]);
  for (size_t s = 0; s < cfg.submaps_count; s++) {
    for (size_t i = 0; i < cfg.submaps[s].keys_count; i++)
      validate_mode_key(&cfg.submaps[s].keys[i]);
  }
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

    char errbuf[256];
    if (action_parse(val.u.s, &g->func, &g->arg, errbuf, sizeof(errbuf)) < 0)
      config_error("gesture '%s': %s (ignored)\n", keystr, errbuf);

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

/** Compile a rule regex. Returns 0 on success, -1 on invalid pattern. */
static int compile_rule_regex(regex_t *re, const char *pattern) {
  return regcomp(re, pattern, REG_EXTENDED | REG_NOSUB) == 0 ? 0 : -1;
}

#ifdef XWAYLAND
/** Parse an X11 window type name used by a rule. */
static int parse_window_type(const char *name) {
  static const struct {
    const char *name;
    enum wlr_xwayland_net_wm_window_type type;
  } types[] = {
      {"desktop", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DESKTOP},
      {"dock", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DOCK},
      {"toolbar", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLBAR},
      {"menu", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_MENU},
      {"utility", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY},
      {"splash", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH},
      {"dialog", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG},
      {"dropdown_menu", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DROPDOWN_MENU},
      {"popup_menu", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_POPUP_MENU},
      {"tooltip", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLTIP},
      {"notification", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NOTIFICATION},
      {"combo", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_COMBO},
      {"dnd", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DND},
      {"normal", WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NORMAL},
  };

  for (size_t i = 0; i < LENGTH(types); i++) {
    if (strcmp(name, types[i].name) == 0)
      return (int)types[i].type;
  }
  return -1;
}
#endif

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

  static const char *const rule_fields[] = {
      "id",     "app_id", "title",  "floating", "tags",  "workspace",
      "monitor", "size",  "position", "center",  "opacity", "border",
      "gaps",   "fullscreen", "fakefullscreen", "window_type", "sticky"};

  /* applyrules() applies every matching rule in order: TOML rules come
   * BEFORE the defaults so they win. */
  int added = 0;
  for (int i = 0;; i++) {
    const char *key = toml_key_in(rules, i);
    if (!key) break;

    toml_table_t *rule = toml_table_in(rules, key);
    if (!rule) continue;

    for (int k = 0;; k++) {
      const char *field = toml_key_in(rule, k);
      if (!field) break;
      int known = 0;
      for (size_t f = 0; f < LENGTH(rule_fields); f++) {
        if (strcmp(field, rule_fields[f]) == 0) {
          known = 1;
          break;
        }
      }
      if (!known)
        config_error("rule '%s': unknown field '%s' (ignored)\n", key, field);
    }

    Rule *r = &new_rules[added];
    r->monitor = -1;
    r->border = 1;
    r->gaps = 1;
    r->id = strdup(key);
    int bad = 0;

    /* app_id: regex match; legacy `id` keeps substring semantics. */
    toml_datum_t app = toml_string_in(rule, "app_id");
    if (app.ok) {
      if (compile_rule_regex(&r->id_re, app.u.s) < 0) {
        config_error("rule '%s': invalid app_id regex '%s' (rule ignored)\n",
                     key, app.u.s);
        bad = 1;
      } else {
        r->set |= RULE_ID_REGEX;
      }
      free(app.u.s);
    } else {
      toml_datum_t id_val = toml_string_in(rule, "id");
      if (id_val.ok) {
        free((void *)r->id);
        r->id = id_val.u.s; /* takes ownership */
      }
    }

    toml_datum_t title = toml_string_in(rule, "title");
    if (title.ok) {
      if (compile_rule_regex(&r->title_re, title.u.s) < 0) {
        config_error("rule '%s': invalid title regex '%s' (rule ignored)\n",
                     key, title.u.s);
        bad = 1;
      } else {
        r->set |= RULE_TITLE_REGEX;
      }
      r->title = strdup(title.u.s);
      free(title.u.s);
    }

    toml_datum_t floating = toml_bool_in(rule, "floating");
    if (floating.ok) {
      r->isfloating = floating.u.b;
      r->set |= RULE_FLOATING;
    }

    toml_datum_t tags_val = toml_int_in(rule, "tags");
    if (!tags_val.ok)
      tags_val = toml_int_in(rule, "workspace");
    if (tags_val.ok) {
      int64_t tags = tags_val.u.i;
      if (tags >= 1 && tags <= TAGCOUNT) {
        r->tags = 1u << (tags - 1);
        r->set |= RULE_TAGS;
      } else {
        config_error("rule '%s': invalid workspace value %ld (ignored)\n", key,
                     (long)tags);
      }
    }

    toml_datum_t mon_name = toml_string_in(rule, "monitor");
    if (mon_name.ok) {
      r->monitor_name = mon_name.u.s; /* takes ownership */
      r->set |= RULE_MONITOR;
    } else {
      toml_datum_t mon_idx = toml_int_in(rule, "monitor");
      if (mon_idx.ok) {
        r->monitor = (int)mon_idx.u.i;
        r->set |= RULE_MONITOR;
      }
    }

    toml_array_t *size = toml_array_in(rule, "size");
    if (size) {
      toml_datum_t w = toml_int_at(size, 0);
      toml_datum_t h = toml_int_at(size, 1);
      if (toml_array_nelem(size) == 2 && w.ok && h.ok && w.u.i > 0 &&
          h.u.i > 0) {
        r->w = (int)w.u.i;
        r->h = (int)h.u.i;
        r->set |= RULE_SIZE;
      } else {
        config_error(
            "rule '%s': size must be [width, height] with positive ints "
            "(ignored)\n",
            key);
      }
    }

    toml_array_t *position = toml_array_in(rule, "position");
    if (position) {
      toml_datum_t x = toml_int_at(position, 0);
      toml_datum_t y = toml_int_at(position, 1);
      if (toml_array_nelem(position) == 2 && x.ok && y.ok) {
        r->x = (int)x.u.i;
        r->y = (int)y.u.i;
        r->set |= RULE_POSITION;
      } else {
        config_error("rule '%s': position must be [x, y] (ignored)\n", key);
      }
    }

    toml_datum_t center = toml_bool_in(rule, "center");
    if (center.ok) {
      r->center = center.u.b;
      r->set |= RULE_CENTER;
    }

    toml_datum_t opacity = toml_double_in(rule, "opacity");
    if (!opacity.ok) {
      toml_datum_t oi = toml_int_in(rule, "opacity");
      if (oi.ok) {
        opacity.ok = 1;
        opacity.u.d = (double)oi.u.i;
      }
    }
    if (opacity.ok) {
      if (opacity.u.d >= 0.0 && opacity.u.d <= 1.0) {
        r->opacity = (float)opacity.u.d;
        r->set |= RULE_OPACITY;
      } else {
        config_error(
            "rule '%s': opacity must be between 0.0 and 1.0 (ignored)\n", key);
      }
    }

    toml_datum_t border = toml_bool_in(rule, "border");
    if (border.ok) {
      r->border = border.u.b;
      r->set |= RULE_BORDER;
    }

    toml_datum_t gaps = toml_bool_in(rule, "gaps");
    if (gaps.ok) {
      r->gaps = gaps.u.b;
      r->set |= RULE_GAPS;
    }

    toml_datum_t fs = toml_bool_in(rule, "fullscreen");
    if (fs.ok) {
      r->fullscreen = fs.u.b;
      r->set |= RULE_FULLSCREEN;
    }

    toml_datum_t ffs = toml_bool_in(rule, "fakefullscreen");
    if (ffs.ok) {
      r->fakefullscreen = ffs.u.b;
      r->set |= RULE_FAKEFULLSCREEN;
    }

    toml_datum_t sticky = toml_bool_in(rule, "sticky");
    if (sticky.ok) {
      r->sticky = sticky.u.b;
      r->set |= RULE_STICKY;
    }

    toml_datum_t wtype = toml_string_in(rule, "window_type");
    if (wtype.ok) {
#ifdef XWAYLAND
      int type = parse_window_type(wtype.u.s);
      if (type < 0) {
        config_error("rule '%s': unknown window_type '%s' (ignored)\n", key,
                     wtype.u.s);
      } else {
        r->window_type = type;
        r->set |= RULE_WINDOW_TYPE;
      }
#else
      config_error("rule '%s': window_type requires XWayland support "
                   "(ignored)\n",
                   key);
#endif
      free(wtype.u.s);
    }

    if (bad) {
      /* Roll back the partially built rule (slot is reused by the next). */
      free((void *)r->id);
      free((void *)r->title);
      free(r->monitor_name);
      if (r->set & RULE_ID_REGEX)
        regfree(&r->id_re);
      if (r->set & RULE_TITLE_REGEX)
        regfree(&r->title_re);
      memset(r, 0, sizeof(*r));
      continue;
    }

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
    if (!cfg.env_keys[i] || !cfg.env_values[i])
      continue;
    if (setenv(cfg.env_keys[i], cfg.env_values[i], 1) != 0)
      fprintf(stderr, "Zurin: [env] cannot set '%s': %s\n", cfg.env_keys[i],
              strerror(errno));
  }
}

void config_run_autostart(void) {
  for (size_t i = 0; i < cfg.autostart_count; i++) {
    pid_t pid = fork();
    if (pid < 0) {
      fprintf(stderr, "Zurin: [autostart] fork failed for '%s': %s\n",
              cfg.autostart[i].command, strerror(errno));
      continue;
    }
    if (pid == 0) {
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
  input_reapply_settings();

  cfg.borderpx = cfg.appearance.border_width;
  memcpy(cfg.focuscolor, cfg.appearance.active_border_color, sizeof(cfg.focuscolor));
  memcpy(cfg.bordercolor, cfg.appearance.inactive_border_color, sizeof(cfg.bordercolor));
  clients_reapply_border_width();

  ipc_invalidate_apps_cache();

  Monitor *m;
  wl_list_for_each(m, &mons, link) {
    arrange(m);
  }

  /* Global opacity changes must reach windows without waiting for a focus
   * change (wlroots rewrites buffer opacity on commits; see
   * clients_reapply_opacity_on). */
  clients_reapply_opacity();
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

    cfg.active_submap = NULL;
    free_submaps();
    free_toml_binds();
  }

  memset(&cfg, 0, sizeof(cfg));
}