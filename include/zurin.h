/*
 * Zurin - Core Types and Macros
 * Main header file for the Zurin Wayland compositor
 */

#ifndef ZURIN_H
#define ZURIN_H

#include <libinput.h>
#include <linux/input-event-codes.h>
#include <wayland-server.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_drm.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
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
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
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
#include <xkbcommon/xkbcommon.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#endif

/* ============================================================================
 * Constants
 * ============================================================================
 */

#define TAGCOUNT 10

/* ============================================================================
 * Utility Macros
 * ============================================================================
 */

#define MAX(A, B) ((A) > (B) ? (A) : (B))
#define MIN(A, B) ((A) < (B) ? (A) : (B))
#define CLEANMASK(mask) (mask & ~WLR_MODIFIER_CAPS)
#define VISIBLEON(C, M)                                                        \
  ((M) && (C)->mon == (M) && ((C)->tags & (M)->tagset[(M)->seltags]))
#define LENGTH(X) (sizeof X / sizeof X[0])
#define END(A) ((A) + LENGTH(A))
#define TAGMASK ((1u << TAGCOUNT) - 1)
#define LISTEN(E, L, H) wl_signal_add((E), ((L)->notify = (H), (L)))
#define LISTEN_STATIC(E, H)                                                    \
  do {                                                                         \
    struct wl_listener *_l = ecalloc(1, sizeof(*_l));                          \
    _l->notify = (H);                                                          \
    wl_signal_add((E), _l);                                                    \
  } while (0)

/* ============================================================================
 * Enums
 * ============================================================================
 */

/* Cursor modes */
enum { CurNormal, CurPressed, CurMove, CurResize };

/* Client types */
enum { XDGShell, LayerShell, X11 };

/* Scene layers */
enum {
  LyrBg,
  LyrBottom,
  LyrTile,
  LyrFloat,
  LyrTop,
  LyrFS,
  LyrOverlay,
  LyrBlock,
  NUM_LAYERS
};

/* ============================================================================
 * Type Definitions
 * ============================================================================
 */

/*
 * Argument union for keybind callbacks
 */
typedef union {
  int i;
  uint32_t ui;
  float f;
  const void *v;
} Arg;

/*
 * Forward declarations
 */
typedef struct Monitor Monitor;

/*
 * Client - Represents a window/surface
 */
typedef struct {
  unsigned int type; /* XDGShell, LayerShell, or X11 */

  Monitor *mon;                     /* Assigned monitor */
  struct wlr_scene_tree *scene;     /* Scene graph node */
  struct wlr_scene_rect *border[4]; /* Border rects: top, bottom, left, right */
  struct wlr_scene_tree *scene_surface; /* Surface scene node */
  struct wl_list link;                  /* Tiling order list */
  struct wl_list flink;                 /* Focus order list */
  struct wlr_box geom;                  /* Geometry including border */
  struct wlr_box prev;                  /* Previous geometry */
  struct wlr_box bounds;                /* Size bounds */

  union {
    struct wlr_xdg_surface *xdg;
    struct wlr_xwayland_surface *xwayland;
  } surface;

  struct wlr_xdg_toplevel_decoration_v1 *decoration;

  /* Event listeners */
  struct wl_listener commit;
  struct wl_listener map;
  struct wl_listener maximize;
  struct wl_listener unmap;
  struct wl_listener destroy;
  struct wl_listener set_title;
  struct wl_listener fullscreen;
  struct wl_listener set_decoration_mode;
  struct wl_listener destroy_decoration;
#ifdef XWAYLAND
  struct wl_listener activate;
  struct wl_listener associate;
  struct wl_listener dissociate;
  struct wl_listener configure;
  struct wl_listener set_hints;
#endif

  unsigned int bw;  /* Border width */
  uint32_t tags;    /* Tag bitmask */
  int isfloating;   /* Floating state */
  int isurgent;     /* Urgency hint */
  int isfullscreen; /* Fullscreen state */
  uint32_t resize;  /* Pending resize serial */
} Client;

/*
 * KeyboardGroup - Grouped keyboards for unified handling
 */
typedef struct {
  struct wlr_keyboard_group *wlr_group;

  int nsyms;
  const xkb_keysym_t *keysyms;
  uint32_t mods;
  struct wl_event_source *key_repeat_source;

  struct wl_listener modifiers;
  struct wl_listener key;
  struct wl_listener destroy;
} KeyboardGroup;

/*
 * LayerSurface - Layer shell surfaces (panels, overlays)
 */
typedef struct {
  unsigned int type; /* LayerShell */

  Monitor *mon;
  struct wlr_scene_tree *scene;
  struct wlr_scene_tree *popups;
  struct wlr_scene_layer_surface_v1 *scene_layer;
  struct wl_list link;
  int mapped;
  struct wlr_layer_surface_v1 *layer_surface;

  struct wl_listener destroy;
  struct wl_listener unmap;
  struct wl_listener surface_commit;
} LayerSurface;

/*
 * Monitor - Output/display
 */
typedef struct Layout Layout; /* Forward declaration */

struct Monitor {
  struct wl_list link;
  struct wlr_output *wlr_output;
  struct wlr_scene_output *scene_output;
  struct wlr_scene_rect *fullscreen_bg;

  struct wl_listener frame;
  struct wl_listener destroy;
  struct wl_listener request_state;
  struct wl_listener destroy_lock_surface;

  struct wlr_session_lock_surface_v1 *lock_surface;
  struct wlr_box m;         /* Monitor area */
  struct wlr_box w;         /* Work area (minus panels) */
  struct wl_list layers[4]; /* Layer surfaces */

  const Layout *lt[2]; /* Current and previous layout */
  unsigned int seltags;
  unsigned int sellt;
  uint32_t tagset[2];
  int gamma_lut_changed;
  char ltsymbol[16];
  int asleep;
};

/*
 * PointerConstraint - Pointer lock/confine
 */
typedef struct {
  struct wlr_pointer_constraint_v1 *constraint;
  struct wl_listener destroy;
} PointerConstraint;

/*
 * SessionLock - Screen lock state
 */
typedef struct {
  struct wlr_scene_tree *scene;
  struct wlr_session_lock_v1 *lock;
  struct wl_listener new_surface;
  struct wl_listener unlock;
  struct wl_listener destroy;
} SessionLock;

/* ============================================================================
 * Global Variables
 * ============================================================================
 */

extern struct wlr_seat *seat;
extern struct wl_list clients;
extern struct wl_list mons;
extern Monitor *selmon;

/* ============================================================================
 * Action Functions
 * ============================================================================
 */

void spawn(const Arg *arg);
void focusstack(const Arg *arg);
void incnmaster(const Arg *arg);
void setmfact(const Arg *arg);
void zoom(const Arg *arg);
void view(const Arg *arg);
void killclient(const Arg *arg);
void togglefloating(const Arg *arg);
void togglefullscreen(const Arg *arg);
void tag(const Arg *arg);
void toggletag(const Arg *arg);
void toggleview(const Arg *arg);
void focusmon(const Arg *arg);
void tagmon(const Arg *arg);
void quit(const Arg *arg);
void moveresize(const Arg *arg);
void resize(Client *c, struct wlr_box geo, int interact);

/* ============================================================================
 * Utility Functions
 * ============================================================================
 */

void *ecalloc(size_t nmemb, size_t size);
void die(const char *fmt, ...);

#endif
