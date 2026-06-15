#include "toml.h"
#include "zurin.h"
#include "ipc.h"
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Config cfg = {0};
static int config_has_loaded = 0;
static int config_initialized = 0;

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
  if (!str) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    return;
  }

  unsigned int hex = 0;
  if (str[0] == '0' && str[1] == 'x')
    sscanf(str + 2, "%x", &hex);
  else if (str[0] == '#')
    sscanf(str + 1, "%x", &hex);
  else
    sscanf(str, "%x", &hex);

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
  parse_color("0x222222ff", cfg.rootcolor);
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
}

static FILE *try_open_config(char *resolved_path, size_t path_size) {
  FILE *fp = NULL;
  const char *home = getenv("HOME");

  if (home) {
    snprintf(resolved_path, path_size, "%s/.config/zurin/config.toml", home);
    fp = fopen(resolved_path, "r");
    if (fp)
      return fp;
  }

  const char *xdg_config = getenv("XDG_CONFIG_HOME");
  if (xdg_config) {
    snprintf(resolved_path, path_size, "%s/zurin/config.toml", xdg_config);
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
    fprintf(stderr, "  Searched: ~/.config/zurin/config.toml, ./config.toml\n");
    return 0;
  }

  char errbuf[256];
  toml_table_t *conf = toml_parse_file(fp, errbuf, sizeof(errbuf));
  fclose(fp);

  if (!conf) {
    fprintf(stderr, "Zurin: Config parse error: %s\n", errbuf);
    return -1;
  }

  free(cfg.config_path);
  cfg.config_path = strdup(resolved_path);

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
  if (!env)
    return;

  int count = toml_table_nkval(env);
  if (count <= 0)
    return;

  cfg.env_keys = calloc(count, sizeof(char *));
  cfg.env_values = calloc(count, sizeof(char *));
  cfg.env_count = 0;

  for (int i = 0;; i++) {
    const char *key = toml_key_in(env, i);
    if (!key)
      break;

    toml_datum_t val = toml_string_in(env, key);
    if (val.ok) {
      cfg.env_keys[cfg.env_count] = strdup(key);
      cfg.env_values[cfg.env_count] = val.u.s;
      cfg.env_count++;
    }
  }
}

static void parse_apps(toml_table_t *conf) {
  // Set defaults first
  cfg.terminal = strdup("kitty --single-instance");
  cfg.menu = strdup("wmenu-run");

  toml_table_t *apps = toml_table_in(conf, "apps");
  if (!apps)
    return;

  // Count string keys in [apps] section
  int count = 0;
  for (int i = 0; toml_key_in(apps, i) != NULL; i++) {
    count++;
  }

  if (count <= 0)
    return;

  cfg.apps = calloc(count, sizeof(App));
  cfg.apps_count = 0;

  for (int i = 0;; i++) {
    const char *key = toml_key_in(apps, i);
    if (!key)
      break;

    toml_datum_t cmd = toml_string_in(apps, key);
    if (cmd.ok) {
      cfg.apps[cfg.apps_count].name = strdup(key);
      cfg.apps[cfg.apps_count].command = cmd.u.s;
      cfg.apps_count++;

      // Update legacy pointers
      if (strcmp(key, "terminal") == 0) {
        free(cfg.terminal);
        cfg.terminal = strdup(cmd.u.s);
      }
      if (strcmp(key, "menu") == 0) {
        free(cfg.menu);
        cfg.menu = strdup(cmd.u.s);
      }
    }
  }
}

static void parse_autostart(toml_table_t *conf) {
  toml_array_t *autostart = toml_array_in(conf, "autostart");
  if (!autostart)
    return;

  int count = toml_array_nelem(autostart);
  if (count <= 0)
    return;

  cfg.autostart = calloc(count, sizeof(AutostartCmd));
  cfg.autostart_count = 0;

  for (int i = 0; i < count; i++) {
    toml_datum_t cmd = toml_string_at(autostart, i);
    if (cmd.ok) {
      cfg.autostart[cfg.autostart_count].command = cmd.u.s;
      cfg.autostart[cfg.autostart_count].once = 1;
      cfg.autostart_count++;
    }
  }
}

static void parse_monitors(toml_table_t *conf) {
  toml_table_t *monitors = toml_table_in(conf, "monitors");
  if (!monitors)
    return;

  int count = toml_table_ntab(monitors);
  if (count <= 0)
    return;

  cfg.monitors = calloc(count, sizeof(MonitorConfig));
  cfg.monitor_count = 0;

  for (int i = 0;; i++) {
    const char *name = toml_key_in(monitors, i);
    if (!name)
      break;

    toml_table_t *mon = toml_table_in(monitors, name);
    if (!mon)
      continue;

    MonitorConfig *m = &cfg.monitors[cfg.monitor_count];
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

    cfg.monitor_count++;
  }
}

static void parse_appearance(toml_table_t *conf) {
  cfg.appearance.gaps_in = 5;
  cfg.appearance.gaps_out = 10;
  cfg.appearance.border_width = 2;
  parse_color("0x005577ff", cfg.appearance.active_border_color);
  parse_color("0x444444ff", cfg.appearance.inactive_border_color);
  parse_color("0x222222ff", cfg.appearance.background_color);

  toml_table_t *settings = toml_table_in(conf, "settings");
  if (!settings)
    return;

  toml_table_t *appearance = toml_table_in(settings, "appearance");
  if (!appearance)
    return;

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
    parse_color(active.u.s, cfg.focuscolor);
    free(active.u.s);
  }

  toml_datum_t inactive = toml_string_in(appearance, "inactive_border_color");
  if (inactive.ok) {
    parse_color(inactive.u.s, cfg.appearance.inactive_border_color);
    parse_color(inactive.u.s, cfg.bordercolor);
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
  } else {
    cfg.appearance.wallpaper_path = NULL;
  }

  cfg.appearance.wallpaper_mode = 0; // default fill
  toml_datum_t wpm = toml_int_in(appearance, "wallpaper_mode");
  if (wpm.ok) {
    cfg.appearance.wallpaper_mode = (int)wpm.u.i;
  }
}

static void parse_keyboard(toml_table_t *conf) {
  cfg.keyboard.layout = strdup("pt");
  cfg.keyboard.variant = strdup("");
  cfg.keyboard.options = strdup("");
  cfg.keyboard.repeat_rate = 25;
  cfg.keyboard.repeat_delay = 600;

  toml_table_t *settings = toml_table_in(conf, "settings");
  if (!settings)
    return;

  toml_table_t *keyboard = toml_table_in(settings, "keyboard");
  if (!keyboard)
    return;

  toml_datum_t layout = toml_string_in(keyboard, "layout");
  if (layout.ok) {
    free(cfg.keyboard.layout);
    cfg.keyboard.layout = layout.u.s;
    cfg.xkb_rules.layout = layout.u.s;
  }

  toml_datum_t options = toml_string_in(keyboard, "options");
  if (options.ok) {
    free(cfg.keyboard.options);
    cfg.keyboard.options = options.u.s;
    cfg.xkb_rules.options = options.u.s;
  }

  toml_datum_t rate = toml_int_in(keyboard, "repeat_rate");
  if (rate.ok) {
    cfg.keyboard.repeat_rate = (int)rate.u.i;
    cfg.repeat_rate = (int)rate.u.i;
  }

  toml_datum_t delay = toml_int_in(keyboard, "repeat_delay");
  if (delay.ok) {
    cfg.keyboard.repeat_delay = (int)delay.u.i;
    cfg.repeat_delay = (int)delay.u.i;
  }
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
  return NULL;
}

static void parse_keybinds(toml_table_t *conf) {
  toml_table_t *keys = toml_table_in(conf, "keybinds");
  if (!keys)
    return;

  int count = toml_table_nkval(keys);
  if (count <= 0)
    return;

  int old_count = cfg.keys_count;
  int new_count = old_count + count;

  Key *old_keys_data = cfg.keys;
  Key *new_keys = calloc(new_count, sizeof(Key));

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

    k->func = get_action_func(cmd);

    if (k->func) {
      if (strcmp(cmd, "spawn") == 0 && argstr) {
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

        char **argv = calloc(argc + 2, sizeof(char *));
        int ac = 0;
        char *p = strtok(cmd_to_parse, " ");
        while (p) {
          argv[ac++] = strdup(p);
          p = strtok(NULL, " ");
        }
        k->arg.v = (const void *)argv;
        free(cmd_to_parse);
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
      } else if (argstr) {
        k->arg.ui = atoi(argstr);
      }
    }

    free(vdup);
    added++;
  }

  if (old_keys_data && old_count > 0) {
    memcpy(&new_keys[added], old_keys_data, old_count * sizeof(Key));
  }
  if (config_has_loaded && old_keys_data)
    free(old_keys_data);

  cfg.keys = new_keys;
  cfg.keys_count = added + old_count;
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
  if (!mouse) return;
  mouse = toml_table_in(mouse, "mouse");
  if (!mouse) return;

  int count = toml_table_nkval(mouse);
  if (count <= 0) return;

  int old_count = cfg.buttons_count;
  int new_count = old_count + count;

  Button *old_buttons_data = cfg.buttons;
  Button *new_buttons = calloc(new_count, sizeof(Button));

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
    b->func = get_mouse_action_func(action);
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

  if (old_buttons_data && old_count > 0) {
    memcpy(&new_buttons[added], old_buttons_data, old_count * sizeof(Button));
  }
  if (config_has_loaded && old_buttons_data)
    free(old_buttons_data);

  cfg.buttons = new_buttons;
  cfg.buttons_count = added + old_count;
}

static int parse_gesture_type(const char *str) {
  if (!str) return -1;
  if (strcmp(str, "swipe") == 0) return 0;
  if (strcmp(str, "pinch") == 0) return 1;
  if (strcmp(str, "hold") == 0) return 2;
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
  if (!gestures) return;

  int count = toml_table_nkval(gestures);
  if (count <= 0) return;

  int old_count = cfg.gestures_count;
  int new_count = old_count + count;

  Gesture *old_gestures_data = cfg.gestures;
  Gesture *new_gestures = calloc(new_count, sizeof(Gesture));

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

    if (gesture < 0 || !parse_ok) { free(val.u.s); continue; }
    g->gesture = gesture;

    char *vdup = strdup(val.u.s);
    char *cmd = strtok(vdup, " ");
    char *argstr = strtok(NULL, "");
    g->func = get_action_func(cmd);

    if (g->func) {
      if (strcmp(cmd, "spawn") == 0 && argstr) {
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
        char **argv = calloc(argc + 2, sizeof(char *));
        int ac = 0;
        char *p = strtok(cmd_to_parse, " ");
        while (p) { argv[ac++] = strdup(p); p = strtok(NULL, " "); }
        g->arg.v = (const void *)argv;
        free(cmd_to_parse);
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

  if (old_gestures_data && old_count > 0) {
    memcpy(&new_gestures[added], old_gestures_data, old_count * sizeof(Gesture));
  }
  if (config_has_loaded && old_gestures_data)
    free(old_gestures_data);

  cfg.gestures = new_gestures;
  cfg.gestures_count = added + old_count;
}

static void parse_rules(toml_table_t *conf) {
  toml_table_t *rules = toml_table_in(conf, "rules");
  if (!rules) return;

  int count = toml_table_ntab(rules);
  if (count <= 0) return;

  int old_count = cfg.rules_count;
  int new_count = old_count + count;

  Rule *new_rules = calloc(new_count, sizeof(Rule));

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
    if (tags_val.ok) r->tags = 1u << ((int)tags_val.u.i - 1);

    toml_datum_t mon_idx = toml_int_in(rule, "monitor");
    if (mon_idx.ok) r->monitor = (int)mon_idx.u.i;

    added++;
  }

  if (old_count > 0) {
    memcpy(&new_rules[added], cfg.rules, old_count * sizeof(Rule));
  }
  if (config_has_loaded && cfg.rules)
    free((void *)cfg.rules);

  cfg.rules = new_rules;
  cfg.rules_count = added + old_count;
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
  free(cfg.keyboard.layout);
  free(cfg.keyboard.variant);
  free(cfg.keyboard.options);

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
  free(cfg.keys);
  free(cfg.buttons);
  free(cfg.gestures);
  if (config_has_loaded) {
    free((void *)cfg.rules);
  }

  memset(&cfg, 0, sizeof(cfg));
}
