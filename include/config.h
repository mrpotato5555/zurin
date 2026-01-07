/*
 * Zurin - Configuration Header
 * Defines runtime configuration structures loaded from config.toml
 */

#ifndef CONFIG_H
#define CONFIG_H

#include "zurin.h"
#include <stddef.h>

/*
 * Layout function pointer type (matches forward decl in zurin.h)
 */
struct Layout {
  const char *symbol;
  void (*arrange)(Monitor *);
};

/*
 * Rule for window matching
 */
typedef struct {
  const char *id;
  const char *title;
  uint32_t tags;
  int isfloating;
  int monitor;
} Rule;

/*
 * KeyInternal for keyboard shortcuts (legacy compatibility)
 */
typedef struct {
  uint32_t mod;
  xkb_keysym_t keysym;
  void (*func)(const Arg *);
  Arg arg;
} Key;

/*
 * Button for mouse binding (legacy compatibility)
 */
typedef struct {
  unsigned int mod;
  unsigned int button;
  void (*func)(const Arg *);
  Arg arg;
} Button;

/*
 * MonitorRule for output configuration (legacy)
 */
typedef struct {
  const char *name;
  float scale;
  const struct Layout *lt;
  enum wl_output_transform rr;
  int x, y;
} MonitorRule;

/*
 * Monitor configuration from [monitors] section
 */
typedef struct {
  char *name;
  int width;
  int height;
  int refresh_rate;
  float scale;
  int x, y;
  int enabled;
} MonitorConfig;

/*
 * Appearance settings from [settings.appearance]
 */
typedef struct {
  int gaps_in;
  int gaps_out;
  int border_width;
  float active_border_color[4];
  float inactive_border_color[4];
  float background_color[4];
  float active_opacity;
  float inactive_opacity;
} AppearanceConfig;

/*
 * Keyboard settings from [settings.keyboard]
 */
typedef struct {
  char *layout;
  char *variant;
  char *options;
  int repeat_rate;
  int repeat_delay;
} KeyboardConfig;

/*
 * Keybind definition
 */
typedef struct {
  uint32_t mods;
  uint32_t key;
  char *action;
  void (*func)(const Arg *);
  Arg arg;
} Keybind;

/*
 * Mouse bind definition
 */
typedef struct {
  uint32_t mods;
  uint32_t button;
  char *action;
  void (*func)(const Arg *);
  Arg arg;
} Mousebind;

/*
 * Autostart command
 */
typedef struct {
  char *command;
  int once;
} AutostartCmd;

/*
 * Main configuration structure
 */
typedef struct {
  /* Apps */
  char *terminal;
  char *menu;

  /* Environment variables */
  char **env_keys;
  char **env_values;
  size_t env_count;

  /* Autostart */
  AutostartCmd *autostart;
  size_t autostart_count;

  /* Monitors (TOML) */
  MonitorConfig *monitors;
  size_t monitor_count;

  /* Appearance */
  AppearanceConfig appearance;

  /* Keyboard */
  KeyboardConfig keyboard;

  /* Keybinds (TOML) */
  Keybind *keybinds;
  size_t keybind_count;

  /* Mouse binds (TOML) */
  Mousebind *mousebinds;
  size_t mousebind_count;

  /* Legacy compatibility fields */
  Rule *rules;
  size_t rules_count;

  struct Layout *layouts;
  size_t layouts_count;

  Key *keys;
  size_t keys_count;

  Button *buttons;
  size_t buttons_count;

  MonitorRule *monrules;
  size_t monrules_count;

  int sloppyfocus;
  int bypass_surface_visibility;
  unsigned int borderpx;
  float focuscolor[4];
  float urgentcolor[4];
  float rootcolor[4];
  float bordercolor[4];
  float fullscreen_bg[4];

  struct xkb_rule_names xkb_rules;

  /* Internal */
  char *config_path;
  int log_level;

  int repeat_rate;
  int repeat_delay;
  int tap_to_click;
  int tap_and_drag;
  int drag_lock;
  int natural_scrolling;
  int disable_while_typing;
  int left_handed;
  int middle_button_emulation;

  /* libinput settings */
  enum libinput_config_tap_button_map button_map;
  enum libinput_config_scroll_method scroll_method;
  enum libinput_config_click_method click_method;
  enum libinput_config_send_events_mode send_events_mode;
  enum libinput_config_accel_profile accel_profile;
  double accel_speed;
} Config;

/* Global config instance */
extern Config cfg;

/* Configuration functions */
int config_load(const char *path);
void config_reload(void);
void config_cleanup(void);
void config_apply_env(void);
void config_run_autostart(void);

/* Helper to parse modifier string */
uint32_t parse_modifiers(const char *str);

/* Helper to parse key string */
uint32_t parse_key(const char *str);

/* Dwindle layout function */
void dwindle(Monitor *m);

#endif
