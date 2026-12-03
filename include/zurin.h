/**
 * @file zurin.h
 * @brief Main header file for the Zurin Wayland compositor
 *
 * This file contains all type definitions, structure declarations,
 * global variable externs, and function prototypes used throughout
 * the Zurin compositor codebase.
 */

#ifndef ZURIN_H
#define ZURIN_H

/* ========================================================================== */
/*                              SYSTEM INCLUDES                               */
/* ========================================================================== */

#include <errno.h>
#include <getopt.h>
#include <libinput.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <regex.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_drm.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#include <xcb/shape.h>
#include <xcb/xcb.h>
#include <xcb/xcb_icccm.h>
#endif

#include "portal/portal.h"

/* ========================================================================== */
/*                            CONSTANTS AND MACROS                            */
/* ========================================================================== */

/** Maximum number of workspaces/tags */
#define TAGCOUNT 10

/** Returns the maximum of two values */
#define MAX(A, B) ((A) > (B) ? (A) : (B))

/** Returns the minimum of two values */
#define MIN(A, B) ((A) < (B) ? (A) : (B))

/** Removes Caps Lock from modifier mask for consistent keybind matching */
#define CLEANMASK(mask) (mask & ~WLR_MODIFIER_CAPS)

/** Checks if a client C is visible on monitor M (sticky spans all tags) */
#define VISIBLEON(C, M)                                                        \
  ((M) && (C)->mon == (M) &&                                                   \
   ((C)->sticky || ((C)->tags & (M)->tagset[(M)->seltags])))

/** Returns the number of elements in a static array */
#define LENGTH(X) (sizeof X / sizeof X[0])

/** Returns a pointer to the end of a static array */
#define END(A) ((A) + LENGTH(A))

/** Bitmask for all valid tags */
#define TAGMASK ((1u << TAGCOUNT) - 1)

/** Helper macro to add a signal listener */
#define LISTEN(E, L, H) wl_signal_add((E), ((L)->notify = (H), (L)))

/** Helper macro to add a dynamically allocated signal listener */
#define LISTEN_STATIC(E, H)                                                    \
  do {                                                                         \
    struct wl_listener *_l = ecalloc(1, sizeof(*_l));                          \
    _l->notify = (H);                                                          \
    wl_signal_add((E), _l);                                                    \
  } while (0)

/* ========================================================================== */
/*                                ENUMERATIONS                                */
/* ========================================================================== */

/** Cursor interaction modes */
enum {
  CurNormal,  /**< Normal cursor operation */
  CurPressed, /**< Button is pressed but not dragging */
  CurMove,    /**< Interactive window move in progress */
  CurResize   /**< Interactive window resize in progress */
};

/** Client/surface types */
enum {
  XDGShell,   /**< Native Wayland XDG shell client */
  LayerShell, /**< Layer shell surface (panels, overlays) */
  X11         /**< XWayland client (X11 application) */
};

/** Picture-in-Picture anchor corners (default is bottom-right). */
enum { PIP_CORNER_BR, PIP_CORNER_BL, PIP_CORNER_TR, PIP_CORNER_TL };

/** Scene graph layer indices (rendering order, bottom to top) */
enum {
  LyrBg,      /**< Background wallpaper layer */
  LyrBottom,  /**< Layer shell bottom surfaces */
  LyrTile,    /**< Tiled windows layer */
  LyrFloat,   /**< Floating windows layer */
  LyrTop,     /**< Layer shell top surfaces */
  LyrFS,      /**< Fullscreen windows layer */
  LyrOverlay, /**< Layer shell overlay surfaces */
  LyrBlock,   /**< Session lock blocking layer */
  NUM_LAYERS  /**< Total number of layers */
};

/* ========================================================================== */
/*                              TYPE DEFINITIONS                              */
/* ========================================================================== */

/**
 * @brief Generic argument union for keybind/button callbacks
 *
 * Used to pass various types of arguments to command functions
 * bound to keyboard shortcuts or mouse buttons.
 */
typedef union {
  int i;         /**< Signed integer (e.g., focus direction) */
  uint32_t ui;   /**< Unsigned integer (e.g., tag mask, VT number) */
  float f;       /**< Float value (e.g., opacity, mfact) */
  const void *v; /**< Pointer (e.g., command argv array) */
} Arg;

/** Payload of the `resizeactive dx dy` action. */
typedef struct {
  int dx;
  int dy;
} ResizeArg;

/** Forward declarations */
typedef struct Monitor Monitor;
typedef struct Layout Layout;
struct Node;

/**
 * @brief Represents a toplevel window/client
 *
 * Core structure for managing application windows. Contains geometry,
 * state flags, event listeners, and scene graph references.
 */

typedef struct {
  unsigned int type;            /**< Surface type (XDGShell, LayerShell, X11) */
  Monitor *mon;                 /**< Monitor this client is on */
  struct wlr_scene_tree *scene; /**< Scene graph tree for this client */
  struct wlr_scene_rect
      *border[4]; /**< Border rectangles (top, bottom, left, right) */
  struct wlr_scene_tree *scene_surface; /**< Scene surface node */
  struct wl_list link;                  /**< Link in global clients list */
  struct wl_list flink;                 /**< Link in focus stack */
  struct wlr_box geom;   /**< Current geometry (x, y, width, height) */
  struct wlr_box prev;   /**< Previous geometry (for unfullscreen) */
  struct wlr_box bounds; /**< Size bounds */
  union {
    struct wlr_xdg_surface *xdg;           /**< XDG shell surface */
    struct wlr_xwayland_surface *xwayland; /**< XWayland surface */
  } surface;
  struct wlr_xdg_toplevel_decoration_v1 *decoration;
  struct wl_listener commit;     /**< Surface commit listener */
  struct wl_listener map;        /**< Surface map listener */
  struct wl_listener maximize;   /**< Maximize request listener */
  struct wl_listener unmap;      /**< Surface unmap listener */
  struct wl_listener destroy;    /**< Surface destroy listener */
  struct wl_listener set_title;  /**< Title change listener */
  struct wl_listener fullscreen; /**< Fullscreen request listener */
  struct wl_listener set_decoration_mode;
  struct wl_listener destroy_decoration;
#ifdef XWAYLAND
  struct wl_listener activate;   /**< XWayland activate listener */
  struct wl_listener associate;  /**< XWayland associate listener */
  struct wl_listener dissociate; /**< XWayland dissociate listener */
  struct wl_listener configure;  /**< XWayland configure listener */
  struct wl_listener set_hints;  /**< XWayland hints listener */
#endif
  unsigned int bw;  /**< Border width in pixels */
  uint32_t tags;    /**< Bitmask of assigned workspace tags */
  void *dwindle_node; /**< Pointer to the client's dwindle tree node (owned by dwindle.c), NULL if not in a tree */
  int isfloating;   /**< Floating state flag */
  int isurgent;     /**< Urgency hint flag */
  int isfullscreen; /**< Fullscreen state flag */
  int no_gaps;      /**< Rule: skip inner gaps for this client */
  int border_disabled; /**< Rule: border disabled (survives fullscreen) */
  int rule_fullscreen; /**< Rule: enter fullscreen once mapped */
  int rule_fakefullscreen; /**< Rule: enter fake fullscreen once mapped */
  int has_opacity;     /**< Per-window opacity override is set */
  float opacity;       /**< Per-window opacity override (0.0-1.0) */
  int sticky;          /**< Visible on every workspace (Picture-in-Picture) */
  int pip;             /**< Detected Picture-in-Picture window */
  int pip_corner;      /**< Remembered anchor corner (PIP_CORNER_*) */
  int isfakefullscreen; /**< Fills the work area without real fullscreen */
  uint32_t resize;  /**< Pending resize serial */
} Client;

/**
 * @brief Keyboard group for managing multiple keyboards as one
 *
 * Aggregates multiple physical keyboards into a single logical unit
 * for consistent keybind handling and key repeat.
 */
#define KEY_REPEAT_MAX_SYMS 32 /**< Keysyms kept for key repeat per press */
typedef struct {
  struct wlr_keyboard_group *wlr_group; /**< wlroots keyboard group */
  int nsyms;                   /**< Number of currently pressed keysyms */
  xkb_keysym_t keysyms[KEY_REPEAT_MAX_SYMS]; /**< Copied keysyms (for repeat) */
  uint32_t mods;               /**< Currently active modifiers */
  struct wl_event_source *key_repeat_source; /**< Key repeat timer */
  struct wl_listener modifiers;              /**< Modifier change listener */
  struct wl_listener key;                    /**< Key press listener */
  struct wl_listener destroy;                /**< Destroy listener */
} KeyboardGroup;

/**
 * @brief Layer shell surface (panels, backgrounds, overlays)
 *
 * Manages surfaces from the wlr-layer-shell protocol, used for
 * status bars, wallpapers, screen lockers, and overlays.
 */
typedef struct {
  unsigned int type;                              /**< Always LayerShell */
  Monitor *mon;                                   /**< Assigned monitor */
  struct wlr_scene_tree *scene;                   /**< Scene graph tree */
  struct wlr_scene_tree *popups;                  /**< Popup surfaces tree */
  struct wlr_scene_layer_surface_v1 *scene_layer; /**< wlroots scene layer */
  struct wl_list link; /**< Link in monitor's layer list */
  int mapped;          /**< Is surface currently mapped */
  struct wlr_layer_surface_v1 *layer_surface; /**< wlroots layer surface */
  struct wl_listener destroy;                 /**< Destroy listener */
  struct wl_listener unmap;                   /**< Unmap listener */
  struct wl_listener surface_commit;          /**< Commit listener */
} LayerSurface;

/**
 * @brief Layout definition for arranging windows
 *
 * Contains a symbol for display and a function pointer for
 * arranging windows on a monitor.
 */
struct Layout {
  const char *symbol;         /**< Layout symbol for status bar */
  void (*arrange)(Monitor *); /**< Arrangement function */
};

/**
 * @brief Physical output/monitor
 *
 * Represents a connected display with its geometry, assigned tags,
 * layout settings, and layer surfaces.
 */
struct Monitor {
  struct wl_list link;                   /**< Link in global monitors list */
  struct wlr_output *wlr_output;         /**< wlroots output */
  struct wlr_scene_output *scene_output; /**< Scene graph output */
  struct wlr_scene_rect *fullscreen_bg;  /**< Fullscreen background rectangle */
  struct wl_listener frame;              /**< Frame render listener */
  struct wl_listener destroy;            /**< Destroy listener */
  struct wl_listener request_state;      /**< State request listener */
  struct wl_listener destroy_lock_surface; /**< Lock surface destroy listener */
  struct wlr_session_lock_surface_v1 *lock_surface; /**< Active lock surface */
  struct wlr_box m;         /**< Full monitor geometry */
  struct wlr_box w;         /**< Usable work area (minus panels) */
  struct wl_list layers[4]; /**< Layer surfaces by layer */
  const Layout *lt[2];      /**< Current and previous layout */
  unsigned int seltags;     /**< Selected tagset index (0 or 1) */
  unsigned int sellt;       /**< Selected layout index (0 or 1) */
  uint32_t tagset[2];       /**< Two tagsets for quick switching */
  char ltsymbol[16];        /**< Current layout symbol string */
  int asleep;
  struct Node *dwindle_roots[TAGCOUNT]; /**< Per-workspace dwindle tree roots */
};

typedef struct {
  struct wlr_pointer_constraint_v1 *constraint;
  struct wl_listener destroy;
} PointerConstraint;

typedef struct {
  struct wlr_scene_tree *scene;
  struct wlr_session_lock_v1 *lock;
  struct wl_listener new_surface;
  struct wl_listener unlock;
  struct wl_listener destroy;
} SessionLock;

/** Window rule field bitmask (only explicitly set fields are applied). */
#define RULE_FLOATING (1u << 0)
#define RULE_TAGS (1u << 1)
#define RULE_MONITOR (1u << 2)
#define RULE_OPACITY (1u << 3)
#define RULE_SIZE (1u << 4)
#define RULE_POSITION (1u << 5)
#define RULE_CENTER (1u << 6)
#define RULE_BORDER (1u << 7)
#define RULE_GAPS (1u << 8)
#define RULE_FULLSCREEN (1u << 9)
#define RULE_ID_REGEX (1u << 10)
#define RULE_TITLE_REGEX (1u << 11)
#define RULE_FAKEFULLSCREEN (1u << 12)
#define RULE_WINDOW_TYPE (1u << 13)
#define RULE_STICKY (1u << 14)

typedef struct {
  const char *id;    /**< app_id substring, or fallback for a regex match */
  const char *title; /**< title substring when not using a regex */
  uint32_t tags;
  int isfloating;
  int monitor;         /**< Monitor index, -1 when unset */
  uint32_t set;        /**< Bitmask of fields explicitly set in the rule */
  float opacity;       /**< 0.0-1.0 window opacity override */
  int x, y;            /**< Floating position relative to the monitor */
  int w, h;            /**< Floating content size in pixels */
  int center;          /**< Center floating windows */
  int border;          /**< 1 = keep border, 0 = hide it */
  int gaps;            /**< 1 = keep gaps, 0 = disable inner gaps */
  int fullscreen;      /**< Start fullscreen when mapped */
  int fakefullscreen;  /**< Start fake fullscreen (work area) when mapped */
  int window_type;     /**< X11 window type to match (X11 only) */
  int sticky;          /**< 1 = show on every workspace */
  char *monitor_name;  /**< Monitor by output name (overrides index) */
  regex_t id_re;       /**< Compiled app_id regex (RULE_ID_REGEX) */
  regex_t title_re;    /**< Compiled title regex (RULE_TITLE_REGEX) */
} Rule;

typedef struct {
  uint32_t mod;
  xkb_keysym_t keysym;
  void (*func)(const Arg *);
  Arg arg;
} Key;

typedef struct {
  unsigned int mod;
  unsigned int button;
  void (*func)(const Arg *);
  Arg arg;
} Button;

#define GESTURE_SWIPE_UP    0
#define GESTURE_SWIPE_DOWN  1
#define GESTURE_SWIPE_LEFT  2
#define GESTURE_SWIPE_RIGHT 3
#define GESTURE_PINCH_IN    4
#define GESTURE_PINCH_OUT   5

typedef struct {
  int gesture;
  uint32_t fingers;
  void (*func)(const Arg *);
  Arg arg;
} Gesture;

/** Named keybind submap ("mode"): while active, only its keys are matched. */
typedef struct {
  char *name;
  Key *keys;
  size_t keys_count;
} Submap;

typedef struct {
  const char *name;
  float scale;
  const struct Layout *lt;
  enum wl_output_transform rr;
  int x, y;
} MonitorRule;

typedef struct {
  char *name;
  int width;
  int height;
  int refresh_rate;
  float scale;
  int x, y;
  int enabled;
} MonitorConfig;

typedef struct {
  int gaps_in;
  int gaps_out;
  int gaps_in_saved;  /**< TOML values, restored by IPC `gaps reset` */
  int gaps_out_saved;
  int border_width;
  float active_border_color[4];
  float inactive_border_color[4];
  float background_color[4];
  float active_opacity;
  float inactive_opacity;
  char *wallpaper_path;
  int wallpaper_mode;
} AppearanceConfig;

typedef struct {
  char *layout;
  char *variant;
  char *options;
  int repeat_rate;
  int repeat_delay;
} KeyboardConfig;

typedef struct {
  char *name;
  char *command;
} App;

typedef struct {
  char *command;
  int once;
} AutostartCmd;

typedef struct {
  char *terminal;
  char *menu;
  char **env_keys;
  char **env_values;
  size_t env_count;
  AutostartCmd *autostart;
  size_t autostart_count;
  App *apps;
  size_t apps_count;
  MonitorConfig *monitors;
  size_t monitor_count;
  AppearanceConfig appearance;
  KeyboardConfig keyboard;
  Rule *rules;
  size_t rules_count;
  Layout *layouts;
  size_t layouts_count;
  Key *keys;
  size_t keys_count;
  Button *buttons;
  size_t buttons_count;
  Gesture *gestures;
  size_t gestures_count;
  Submap *submaps;
  size_t submaps_count;
  Submap *active_submap; /**< Non-NULL while a keybind submap is active */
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
  enum libinput_config_tap_button_map button_map;
  enum libinput_config_scroll_method scroll_method;
  enum libinput_config_click_method click_method;
  enum libinput_config_send_events_mode send_events_mode;
  enum libinput_config_accel_profile accel_profile;
  double accel_speed;
} Config;

/* ========================================================================== */
/*                            GLOBAL VARIABLES                                */
/* ========================================================================== */

extern Config cfg;                /**< Main configuration state */
extern struct wlr_seat *seat;     /**< wlroots seat (input management) */
extern struct wl_list clients;    /**< Global list of all clients */
extern struct wl_list mons;       /**< Global list of all monitors */
extern Monitor *selmon;           /**< Currently selected/focused monitor */
extern struct wlr_cursor *cursor; /**< wlroots cursor manager */
extern struct wlr_renderer *drw;  /**< wlroots renderer */
extern void *exclusive_focus;     /**< Client with exclusive keyboard focus */

/* ========================================================================== */
/*                          CONFIGURATION FUNCTIONS                           */
/* ========================================================================== */

/** Load configuration from TOML file */
int config_load(const char *path);
/** Number of semantic errors from the last config_load() */
int config_error_count(void);
/** Reload configuration at runtime */
void config_reload(void);
/** Reapply keyboard settings after reload */
void config_reapply_keyboard(void);
/** Reapply libinput settings to one device */
void config_reapply_touchpad(struct libinput_device *device);
/** Reapply [settings.input] to all tracked libinput devices */
void input_reapply_settings(void);
/** Reapply all runtime settings after config reload */
void config_reapply_all(void);
/** Free configuration resources */
void config_cleanup(void);
/** Apply environment variables from config */
void config_apply_env(void);
/** Run autostart commands from config */
void config_run_autostart(void);
/** Parse modifier string (e.g., "Super+Shift") to bitmask */
uint32_t parse_modifiers(const char *str);
/** Parse key name (e.g., "Return", "a") to XKB keysym */
uint32_t parse_key(const char *str);

/* ========================================================================== */
/*                            WALLPAPER FUNCTIONS                             */
/* ========================================================================== */

/** (Re)spawn the zbg wallpaper client; conditional on path/mode changes */
void reload_wallpaper(void);

/* ========================================================================== */
/*                           DWINDLE LAYOUT FUNCTIONS                         */
/* ========================================================================== */

/** Initialize dwindle layout system */
void dwindle_init(void);
/** Cleanup dwindle layout resources */
void dwindle_cleanup(void);
/** Add a window to the dwindle tree */
void dwindle_add_window(Client *c);
/** Remove a window from the dwindle tree */
void dwindle_remove_window(Client *c);
/** Recalculate dwindle layout for a monitor */
void dwindle_recalculate(Monitor *m);
/** Resize a window within the dwindle tree */
void dwindle_resize_window(Client *c, int dx, int dy);
/** Resize the focused tiled window from its own perspective (keyboard) */
void dwindle_resize_client(Client *c, int dx, int dy);
/** Exchange two clients inside the dwindle tree (keeps tree topology) */
void dwindle_swap_clients(Client *a, Client *b);
/** Free all dwindle trees owned by a monitor */
void dwindle_free_monitor(Monitor *m);
/** Main dwindle arrangement function */
void dwindle(Monitor *m);

/* ========================================================================== */
/*                            UTILITY FUNCTIONS                               */
/* ========================================================================== */

/** Allocate zeroed memory, die on failure */
void *ecalloc(size_t nmemb, size_t size);
/** Print error message and exit */
void die(const char *fmt, ...);
/** Set file descriptor to non-blocking mode */
int fd_set_nonblock(int fd);

/* ========================================================================== */
/*                           ACTION PARSING                                   */
/* ========================================================================== */

/**
 * Parse an action string into a function pointer plus Arg.
 *
 * Used by keybinds, gestures and the IPC `dispatch` command so all three
 * accept the same syntax. On success returns 0; payload-owning actions keep
 * their allocation in arg->v and must be released with action_free_arg().
 * On failure returns -1 and fills errbuf with a human-readable reason.
 */
int action_parse(const char *line, void (**func)(const Arg *), Arg *arg,
                 char *errbuf, size_t errbuf_size);
/** Release the heap payload owned by a parsed (func, arg) pair, if any. */
void action_free_arg(void (*func)(const Arg *), const Arg *arg);

/* ========================================================================== */
/*                       KEYBIND ACTION FUNCTIONS                             */
/* ========================================================================== */

/** Spawn a subprocess (terminal, menu, etc.) */
void spawn(const Arg *arg);
/** Focus next/previous window in stack */
void focusstack(const Arg *arg);
/** Focus the nearest window (or output) in a direction */
void focusdir(const Arg *arg);
/** Swap the focused window with its neighbour in a direction */
void swapwindow(const Arg *arg);
/** Grow/shrink the focused window by dx/dy pixels (keyboard resize) */
void resizeactive(const Arg *arg);
/** Override the focused window's opacity (arg->f, 0.0-1.0) */
void setopacity(const Arg *arg);
/** Drop the focused window's opacity override */
void resetopacity(const Arg *arg);
/** Enter a keybind submap by name ("default" leaves the current one) */
void setmode(const Arg *arg);
/** Leave any active keybind submap and stop the pending key repeat */
void input_reset_mode(void);
/** Zoom/swap focused window to master */
void zoom(const Arg *arg);
/** Switch to a workspace/tag */
void view(const Arg *arg);
/** Cycle to next workspace */
void view_next(const Arg *arg);
/** Cycle to previous workspace */
void view_prev(const Arg *arg);
/** Close the focused window */
void killclient(const Arg *arg);
/** Toggle floating state of focused window */
void togglefloating(const Arg *arg);
/** Toggle fullscreen state of focused window */
void togglefullscreen(const Arg *arg);
/** Toggle fake fullscreen (fills the work area, no real fullscreen) */
void fakefullscreen(const Arg *arg);
/** Move focused window to a tag */
void tag(const Arg *arg);
/** Toggle tag on focused window */
void toggletag(const Arg *arg);
/** Toggle viewing a tag */
void toggleview(const Arg *arg);
/** Focus next/previous monitor */
void focusmon(const Arg *arg);
/** Send focused window to another monitor */
void tagmon(const Arg *arg);
/** Quit the compositor */
void quit(const Arg *arg);
/** Begin interactive move or resize */
void moveresize(const Arg *arg);
/** Switch to a different virtual terminal */
void chvt(const Arg *arg);
/** Set or toggle the current layout */
void setlayout(const Arg *arg);

/* ========================================================================== */
/*                        WINDOW MANAGEMENT FUNCTIONS                         */
/* ========================================================================== */

/** Resize a client to the given geometry */
void resize(Client *c, struct wlr_box geo, int interact);
/** Apply the effective opacity for the given focus state. */
void client_update_opacity(Client *c, int focused);
/** Reapply the effective opacity to every mapped client (config reload). */
void clients_reapply_opacity(void);
/** Re-apply the configured border width to already-mapped windows. */
void clients_reapply_border_width(void);
/** Reapply opacity for a monitor before its scene commit (per-frame) */
void clients_reapply_opacity_on(Monitor *m);
/** Effective opacity (override or global active/inactive) */
float client_effective_opacity(Client *c, int focused);
/** Set client floating state */
void setfloating(Client *c, int floating);
/** Set client fullscreen state */
void setfullscreen(Client *c, int fullscreen);
/** Set fake-fullscreen state (fills the work area, keeps tiled/floating) */
void setfakefullscreen(Client *c, int on);
/** Anchor a Picture-in-Picture window to its remembered corner */
void pip_place(Client *c);
/** Snap a dragged Picture-in-Picture window to the nearest corner */
void pip_snap_to_corner(Client *c);
/** Move client to a different monitor */
void setmon(Client *c, Monitor *m, uint32_t newtags);
/** Focus a client and optionally raise it */
void focusclient(Client *c, int lift);
/** Rearrange windows on a monitor */
void arrange(Monitor *m);
/** Print status to stdout (for status bars) */
void printstatus(void);

/* IPC event emission (no-op when no client is subscribed). */
int ipc_has_subscribers(void);
void ipc_emit_workspace(Monitor *m);
void ipc_emit_client(const char *event, Client *c);
void ipc_emit_close(Client *c);
void ipc_emit_client_state(Client *c);
void ipc_emit_mode(const char *name);
void ipc_emit_monitor(const char *event, Monitor *m);
void ipc_emit_config_reloaded(void);
void ipc_emit_layout(Monitor *m);
void ipc_emit_gaps(void);
void ipc_emit_opacity(Client *c);
void ipc_emit_client_moved(Client *c);

int client_is_x11(Client *c);
struct wlr_surface *client_surface(Client *c);
int toplevel_from_wlr_surface(struct wlr_surface *s, Client **pc,
                              LayerSurface **pl);
void client_activate_surface(struct wlr_surface *s, int activated);
uint32_t client_set_bounds(Client *c, int32_t width, int32_t height);
const char *client_get_appid(Client *c);
void client_get_clip(Client *c, struct wlr_box *clip);
void client_get_geometry(Client *c, struct wlr_box *geom);
Client *client_get_parent(Client *c);
int client_has_children(Client *c);
const char *client_get_title(Client *c);
int client_is_float_type(Client *c);
int client_is_pip_type(Client *c);
int client_is_rendered_on_mon(Client *c, Monitor *m);
int client_is_stopped(Client *c);
int client_is_unmanaged(Client *c);
void client_notify_enter(struct wlr_surface *s, struct wlr_keyboard *kb);
void client_send_close(Client *c);
void client_set_border_color(Client *c, const float color[static 4]);
void client_set_fullscreen(Client *c, int fullscreen);
void client_set_scale(struct wlr_surface *s, float scale);
uint32_t client_set_size(Client *c, uint32_t width, uint32_t height);
void client_set_tiled(Client *c, uint32_t edges);
void client_set_suspended(Client *c, int suspended);
int client_wants_focus(Client *c);
int client_wants_fullscreen(Client *c);
void client_set_opacity(Client *c, float opacity);

void axisnotify(struct wl_listener *listener, void *data);
void buttonpress(struct wl_listener *listener, void *data);
void checkidleinhibitor(struct wlr_surface *exclude);
void cleanup(void);
void cleanupmon(struct wl_listener *listener, void *data);
void cleanuplisteners(void);
void closemon(Monitor *m);
void commitlayersurfacenotify(struct wl_listener *listener, void *data);
void commitnotify(struct wl_listener *listener, void *data);
void createdecoration(struct wl_listener *listener, void *data);
void createidleinhibitor(struct wl_listener *listener, void *data);
void createkeyboard(struct wlr_keyboard *keyboard);
void createlayersurface(struct wl_listener *listener, void *data);
void createlocksurface(struct wl_listener *listener, void *data);
void createmon(struct wl_listener *listener, void *data);
void createnotify(struct wl_listener *listener, void *data);
void createpointer(struct wlr_pointer *pointer);
void createtouch(struct wlr_touch *touch);
void createpointerconstraint(struct wl_listener *listener, void *data);
void createpopup(struct wl_listener *listener, void *data);
void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint);
void cursorframe(struct wl_listener *listener, void *data);
void cursorwarptohint(void);
void destroydecoration(struct wl_listener *listener, void *data);
void destroyidleinhibitor(struct wl_listener *listener, void *data);
void destroylayersurfacenotify(struct wl_listener *listener, void *data);
void destroylock(SessionLock *lock, int unlocked);
void destroylocksurface(struct wl_listener *listener, void *data);
void destroynotify(struct wl_listener *listener, void *data);
void destroypointerconstraint(struct wl_listener *listener, void *data);
void destroysessionlock(struct wl_listener *listener, void *data);
void destroykeyboardgroup(struct wl_listener *listener, void *data);
void fullscreennotify(struct wl_listener *listener, void *data);
void gpureset(struct wl_listener *listener, void *data);
void inputdevice(struct wl_listener *listener, void *data);
void keypress(struct wl_listener *listener, void *data);
void keypressmod(struct wl_listener *listener, void *data);
void locksession(struct wl_listener *listener, void *data);
void mapnotify(struct wl_listener *listener, void *data);
void maximizenotify(struct wl_listener *listener, void *data);
void motionabsolute(struct wl_listener *listener, void *data);
void motionnotify(uint32_t time, struct wlr_input_device *device, double sx,
                  double sy, double sx_unaccel, double sy_unaccel);
void motionrelative(struct wl_listener *listener, void *data);
void outputmgrapply(struct wl_listener *listener, void *data);
void outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test);
void outputmgrtest(struct wl_listener *listener, void *data);
void pointerfocus(Client *c, struct wlr_surface *surface, double sx, double sy,
                  uint32_t time);
void powermgrsetmode(struct wl_listener *listener, void *data);
void rendermon(struct wl_listener *listener, void *data);
void requestdecorationmode(struct wl_listener *listener, void *data);
void sessionactive(struct wl_listener *listener, void *data);
void requeststartdrag(struct wl_listener *listener, void *data);
void requestmonstate(struct wl_listener *listener, void *data);
void run(char *startup_cmd);
void setcursor(struct wl_listener *listener, void *data);
void setcursorshape(struct wl_listener *listener, void *data);
void setpsel(struct wl_listener *listener, void *data);
void setsel(struct wl_listener *listener, void *data);
void setup(void);
void startdrag(struct wl_listener *listener, void *data);
void unlocksession(struct wl_listener *listener, void *data);
void unmaplayersurfacenotify(struct wl_listener *listener, void *data);
void unmapnotify(struct wl_listener *listener, void *data);
void updatemons(struct wl_listener *listener, void *data);
void updatetitle(struct wl_listener *listener, void *data);
void urgent(struct wl_listener *listener, void *data);
void virtualkeyboard(struct wl_listener *listener, void *data);
void virtualpointer(struct wl_listener *listener, void *data);
extern struct wl_display *dpy;
extern int locked;

extern struct wlr_pointer_constraints_v1 *pointer_constraints;
extern struct wlr_relative_pointer_manager_v1 *relative_pointer_mgr;
extern struct wlr_pointer_constraint_v1 *active_constraint;
extern struct wlr_idle_notifier_v1 *idle_notifier;
extern struct wlr_scene_tree *drag_icon;
extern struct wlr_output_layout *output_layout;
extern struct wlr_xcursor_manager *cursor_mgr;
extern struct wlr_scene_tree *layers[NUM_LAYERS];
extern const int layermap[];
extern KeyboardGroup *kb_group;
extern struct wlr_box sgeom;
extern struct wlr_scene_rect *root_bg;
extern struct wlr_scene_rect *locked_bg;
extern struct wlr_output_manager_v1 *output_mgr;
extern struct wlr_allocator *alloc;
extern struct wlr_scene *scene;
extern struct wlr_backend *backend;
extern struct wlr_compositor *compositor;

extern unsigned int cursor_mode;
extern Client *grabc;
extern int grabcx, grabcy;
extern int grab_was_tiled;

void xytonode(double x, double y, struct wlr_surface **psurface, Client **pc,
              LayerSurface **pl, double *nx, double *ny);
Monitor *xytomon(double x, double y);
Monitor *dirtomon(enum wlr_direction dir);
Monitor *monitor_by_name(const char *name);
Client *focustop(Monitor *m);
void arrangelayer(Monitor *m, struct wl_list *list, struct wlr_box *usable_area,
                  int exclusive);
void arrangelayers(Monitor *m);

extern struct wlr_session *session;
extern struct wl_event_loop *event_loop;
extern struct wlr_xdg_shell *xdg_shell;
extern struct wlr_xdg_activation_v1 *activation;
extern struct wlr_xdg_decoration_manager_v1 *xdg_decoration_mgr;
extern struct wl_list fstack;
extern struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
extern struct wlr_layer_shell_v1 *layer_shell;
extern struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr;
extern struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr;
extern struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
extern struct wlr_pointer_gestures_v1 *pointer_gestures;
extern struct wlr_output_power_manager_v1 *power_mgr;
extern struct wlr_session_lock_manager_v1 *session_lock_mgr;
extern struct wlr_session_lock_v1 *cur_lock;
#ifdef XWAYLAND
extern struct wlr_xwayland *xwayland;
void x11_update_input_region(Client *c);
void x11_select_shape_events(Client *c);
bool x11_user_event_handler(struct wlr_xwayland *wlr_xwayland,
                            xcb_generic_event_t *event);
#endif

void axisnotify(struct wl_listener *listener, void *data);
void buttonpress(struct wl_listener *listener, void *data);
void createkeyboard(struct wlr_keyboard *keyboard);
KeyboardGroup *createkeyboardgroup(void);
void createpointer(struct wlr_pointer *pointer);
void createpointerconstraint(struct wl_listener *listener, void *data);
void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint);
void cursorframe(struct wl_listener *listener, void *data);
void cursorwarptohint(void);
void destroykeyboardgroup(struct wl_listener *listener, void *data);
void destroypointerconstraint(struct wl_listener *listener, void *data);
void inputdevice(struct wl_listener *listener, void *data);
void keypress(struct wl_listener *listener, void *data);
void keypressmod(struct wl_listener *listener, void *data);
int keyrepeat(void *data);
void motionabsolute(struct wl_listener *listener, void *data);
void motionnotify(uint32_t time, struct wlr_input_device *device, double dx,
                  double dy, double dx_unaccel, double dy_unaccel);
void motionrelative(struct wl_listener *listener, void *data);
void setcursor(struct wl_listener *listener, void *data);
void setcursorshape(struct wl_listener *listener, void *data);
void virtualkeyboard(struct wl_listener *listener, void *data);
void virtualpointer(struct wl_listener *listener, void *data);
void gestureswipebegin(struct wl_listener *listener, void *data);
void gestureswipeupdate(struct wl_listener *listener, void *data);
void gestureswipeend(struct wl_listener *listener, void *data);
void gesturepinchbegin(struct wl_listener *listener, void *data);
void gesturepinchupdate(struct wl_listener *listener, void *data);
void gesturepinchend(struct wl_listener *listener, void *data);

#endif
