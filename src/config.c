/*
 * Zurin - Configuration Parser
 * Loads and parses config.toml for runtime configuration
 */

#include "config.h"
#include "toml.h"
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

/* Global config instance */
Config cfg = {0};

/* Forward declarations for action functions (defined in main.c) */
extern void spawn(const Arg *arg);
extern void focusstack(const Arg *arg);
extern void zoom(const Arg *arg);
extern void view(const Arg *arg);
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

/* Dwindle layout function */
void dwindle(Monitor *m);

/* Forward declarations */
static void parse_env(toml_table_t *conf);
static void parse_apps(toml_table_t *conf);
static void parse_autostart(toml_table_t *conf);
static void parse_monitors(toml_table_t *conf);
static void parse_appearance(toml_table_t *conf);
static void parse_keyboard(toml_table_t *conf);
static void parse_keybinds(toml_table_t *conf);
static void parse_mousebinds(toml_table_t *conf);
static void setup_defaults(void);

/*
 * Parse RGBA hex color string to float array
 */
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

/*
 * Parse modifier string to bitmask
 */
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

/*
 * Parse key name to XKB keysym
 */
uint32_t parse_key(const char *str) {
  if (!str || !*str)
    return 0;
  return xkb_keysym_from_name(str, XKB_KEYSYM_CASE_INSENSITIVE);
}

/*
 * Setup default legacy configuration (for backward compatibility)
 */
static void setup_defaults(void) {
  /* Default commands */
  static const char *termcmd[] = {"kitty", "--single-instance", NULL};
  static const char *menucmd[] = {"wmenu-run", NULL};

  /* Default layout - dwindle only */
  static Layout layouts[] = {
      {"[@]", dwindle},
      {"><>", NULL}, /* floating */
  };

  /* Default rules - empty */
  static Rule rules[] = {
      {NULL, NULL, 0, 0, -1},
  };

  /* Default monitor rules */
  static MonitorRule monrules[] = {
      /* monitor, scale, layout, rotate, x, y */
      {NULL, 1.0f, &layouts[0], WL_OUTPUT_TRANSFORM_NORMAL, -1, -1},
  };

/* Default keybinds */
#define MODKEY WLR_MODIFIER_LOGO

  static Key keys[] = {
      {MODKEY, XKB_KEY_q, spawn, {.v = termcmd}},
      {MODKEY, XKB_KEY_p, spawn, {.v = menucmd}},
      {MODKEY, XKB_KEY_j, focusstack, {.i = +1}},
      {MODKEY, XKB_KEY_k, focusstack, {.i = -1}},
      {MODKEY, XKB_KEY_Return, zoom, {0}},
      {MODKEY, XKB_KEY_Tab, killclient, {0}},
      {MODKEY, XKB_KEY_t, setlayout, {.v = &layouts[0]}},
      {MODKEY, XKB_KEY_f, setlayout, {.v = &layouts[1]}},
      {MODKEY, XKB_KEY_space, setlayout, {0}},
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_space, togglefloating, {0}},
      {MODKEY, XKB_KEY_e, togglefullscreen, {0}},
      {MODKEY, XKB_KEY_0, view, {.ui = ~0}},
      /* Workspace switching (Super+1-9) */
      {MODKEY, XKB_KEY_1, view, {.ui = 1 << 0}},
      {MODKEY, XKB_KEY_2, view, {.ui = 1 << 1}},
      {MODKEY, XKB_KEY_3, view, {.ui = 1 << 2}},
      {MODKEY, XKB_KEY_4, view, {.ui = 1 << 3}},
      {MODKEY, XKB_KEY_5, view, {.ui = 1 << 4}},
      {MODKEY, XKB_KEY_6, view, {.ui = 1 << 5}},
      {MODKEY, XKB_KEY_7, view, {.ui = 1 << 6}},
      {MODKEY, XKB_KEY_8, view, {.ui = 1 << 7}},
      {MODKEY, XKB_KEY_9, view, {.ui = 1 << 8}},
      /* Move window to workspace (Super+Shift+1-9) - PT keyboard symbols */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_exclam,
       tag,
       {.ui = 1 << 0}}, /* Shift+1 = ! */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_quotedbl,
       tag,
       {.ui = 1 << 1}}, /* Shift+2 = " */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_numbersign,
       tag,
       {.ui = 1 << 2}}, /* Shift+3 = # */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_dollar,
       tag,
       {.ui = 1 << 3}}, /* Shift+4 = $ */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_percent,
       tag,
       {.ui = 1 << 4}}, /* Shift+5 = % */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_ampersand,
       tag,
       {.ui = 1 << 5}}, /* Shift+6 = & */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_slash,
       tag,
       {.ui = 1 << 6}}, /* Shift+7 = / */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_parenleft,
       tag,
       {.ui = 1 << 7}}, /* Shift+8 = ( */
      {MODKEY | WLR_MODIFIER_SHIFT,
       XKB_KEY_parenright,
       tag,
       {.ui = 1 << 8}}, /* Shift+9 = ) */
      {MODKEY | WLR_MODIFIER_SHIFT, XKB_KEY_M, quit, {0}},
  };

  static Button buttons[] = {
      {MODKEY, BTN_LEFT, moveresize, {.ui = CurMove}},
      {MODKEY, BTN_MIDDLE, togglefloating, {0}},
      {MODKEY, BTN_RIGHT, moveresize, {.ui = CurResize}},
  };

  /* Apply defaults */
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

  cfg.log_level = WLR_INFO; /* Enable INFO level logging */
}

/*
 * Try to open config from multiple locations
 */
static FILE *try_open_config(char *resolved_path, size_t path_size) {
  FILE *fp = NULL;
  const char *home = getenv("HOME");

  /* 1. Try ~/.config/zurin/config.toml */
  if (home) {
    snprintf(resolved_path, path_size, "%s/.config/zurin/config.toml", home);
    fp = fopen(resolved_path, "r");
    if (fp)
      return fp;
  }

  /* 2. Try XDG_CONFIG_HOME/zurin/config.toml */
  const char *xdg_config = getenv("XDG_CONFIG_HOME");
  if (xdg_config) {
    snprintf(resolved_path, path_size, "%s/zurin/config.toml", xdg_config);
    fp = fopen(resolved_path, "r");
    if (fp)
      return fp;
  }

  /* 3. Try ./config.toml (current directory) */
  snprintf(resolved_path, path_size, "./config.toml");
  fp = fopen(resolved_path, "r");
  if (fp)
    return fp;

  /* 4. Try /etc/zurin/config.toml (system-wide) */
  snprintf(resolved_path, path_size, "/etc/zurin/config.toml");
  fp = fopen(resolved_path, "r");
  if (fp)
    return fp;

  return NULL;
}

/*
 * Load configuration from TOML file
 */
int config_load(const char *path) {
  /* Always setup defaults first */
  setup_defaults();

  char resolved_path[512];
  FILE *fp = NULL;

  /* If a specific path is provided, try that first */
  if (path && path[0]) {
    strncpy(resolved_path, path, sizeof(resolved_path) - 1);
    resolved_path[sizeof(resolved_path) - 1] = '\0';
    fp = fopen(resolved_path, "r");
  }

  /* If not found, search standard locations */
  if (!fp) {
    fp = try_open_config(resolved_path, sizeof(resolved_path));
  }

  if (!fp) {
    fprintf(stderr, "Zurin: No config file found (using defaults)\n");
    fprintf(stderr, "  Searched: ~/.config/zurin/config.toml, ./config.toml\n");
    return 0; /* Not fatal - use defaults */
  }

  char errbuf[256];
  toml_table_t *conf = toml_parse_file(fp, errbuf, sizeof(errbuf));
  fclose(fp);

  if (!conf) {
    fprintf(stderr, "Zurin: Config parse error: %s\n", errbuf);
    return -1;
  }

  /* Store config path for reload */
  free(cfg.config_path);
  cfg.config_path = strdup(resolved_path);

  /* Parse TOML sections (these override defaults) */
  parse_env(conf);
  parse_apps(conf);
  parse_autostart(conf);
  parse_monitors(conf);
  parse_appearance(conf);
  parse_keyboard(conf);
  parse_keybinds(conf);
  parse_mousebinds(conf);

  toml_free(conf);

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
  toml_table_t *apps = toml_table_in(conf, "apps");
  if (!apps) {
    cfg.terminal = strdup("kitty --single-instance");
    cfg.menu = strdup("wmenu-run");
    return;
  }

  toml_datum_t terminal = toml_string_in(apps, "terminal");
  cfg.terminal = terminal.ok ? terminal.u.s : strdup("kitty --single-instance");

  toml_datum_t menu = toml_string_in(apps, "menu");
  cfg.menu = menu.ok ? menu.u.s : strdup("wmenu-run");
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

static void parse_keybinds(toml_table_t *conf) {
  /* Note: keybinds are parsed for future use with action dispatch
   * Currently using hardcoded defaults for compatibility */
  (void)conf;
}

static void parse_mousebinds(toml_table_t *conf) {
  /* Note: mouse binds are parsed for future use
   * Currently using hardcoded defaults for compatibility */
  (void)conf;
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
    printf("Zurin: Reloading configuration...\n");
    config_load(cfg.config_path);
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

  for (size_t i = 0; i < cfg.monitor_count; i++) {
    free(cfg.monitors[i].name);
  }
  free(cfg.monitors);

  memset(&cfg, 0, sizeof(cfg));
}
