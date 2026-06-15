/**
 * @file globals.c
 * @brief Global variable definitions
 *
 * Contains all global state shared across modules.
 * Corresponding extern declarations are in zurin.h.
 */

#include "zurin.h"

/* ========================================================================== */
/*                          CORE COMPOSITOR STATE                             */
/* ========================================================================== */

void *exclusive_focus;            /**< Surface with exclusive keyboard focus */
struct wl_display *dpy;           /**< Wayland display (event loop core) */
struct wl_event_loop *event_loop; /**< Main event loop */

/* ========================================================================== */
/*                           WLROOTS COMPONENTS                               */
/* ========================================================================== */

struct wlr_backend *backend; /**< wlroots backend (DRM, libinput, etc.) */
struct wlr_scene *scene;     /**< Scene graph root */
struct wlr_scene_tree *layers[NUM_LAYERS]; /**< Scene trees for each layer */
struct wlr_scene_tree *drag_icon; /**< Scene tree for drag-and-drop icons */

/** Mapping from layer-shell layer enum to internal layer index */
const int layermap[] = {LyrBg, LyrBottom, LyrTop, LyrOverlay};

/* ========================================================================== */
/*                              RENDERING                                     */
/* ========================================================================== */

struct wlr_renderer *drw;          /**< wlroots renderer */
struct wlr_allocator *alloc;       /**< Buffer allocator */
struct wlr_compositor *compositor; /**< Wayland compositor global */
struct wlr_session *session;       /**< Login session (for VT switching) */

/* ========================================================================== */
/*                           SHELL PROTOCOLS                                  */
/* ========================================================================== */

struct wlr_xdg_shell *xdg_shell;          /**< XDG shell (desktop apps) */
struct wlr_xdg_activation_v1 *activation; /**< XDG activation (urgency) */
struct wlr_xdg_decoration_manager_v1
    *xdg_decoration_mgr; /**< SSD/CSD manager */

/* ========================================================================== */
/*                              CLIENT LISTS                                  */
/* ========================================================================== */

struct wl_list clients; /**< All managed clients */
struct wl_list fstack;  /**< Focus stack (MRU order) */

/* ========================================================================== */
/*                         ADDITIONAL PROTOCOLS                               */
/* ========================================================================== */

struct wlr_idle_notifier_v1 *idle_notifier;           /**< Idle notification */
struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr; /**< Idle inhibitor */
struct wlr_layer_shell_v1 *layer_shell;   /**< Layer shell (panels) */
struct wlr_output_manager_v1 *output_mgr; /**< Output config manager */

struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr; /**< Virtual KB */
struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr; /**< Virtual ptr */
struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;       /**< Cursor shape */
struct wlr_output_power_manager_v1 *power_mgr; /**< Output power (DPMS) */

struct wlr_pointer_constraints_v1
    *pointer_constraints; /**< Pointer constraints */
struct wlr_relative_pointer_manager_v1
    *relative_pointer_mgr;                           /**< Relative ptr */
struct wlr_pointer_constraint_v1 *active_constraint; /**< Active constraint */
struct wlr_pointer_gestures_v1 *pointer_gestures; /**< Gesture forwarding */

/* ========================================================================== */
/*                            CURSOR STATE                                    */
/* ========================================================================== */

struct wlr_cursor *cursor;              /**< Cursor manager */
struct wlr_xcursor_manager *cursor_mgr; /**< Xcursor theme manager */

/* ========================================================================== */
/*                          SESSION LOCK                                      */
/* ========================================================================== */

struct wlr_scene_rect *root_bg; /**< Root background rectangle */
struct wlr_session_lock_manager_v1 *session_lock_mgr; /**< Session lock */
struct wlr_scene_rect *locked_bg;     /**< Lock screen background */
struct wlr_session_lock_v1 *cur_lock; /**< Current active lock */

/* ========================================================================== */
/*                            INPUT STATE                                     */
/* ========================================================================== */

struct wlr_seat *seat;    /**< Wayland seat (input management) */
KeyboardGroup *kb_group;  /**< Keyboard group for key handling */
unsigned int cursor_mode; /**< Current cursor mode (normal/move/resize) */
Client *grabc;            /**< Client being grabbed (moved/resized) */
int grab_was_tiled;       /**< Was grabbed client tiled before move? */
int grabcx, grabcy;       /**< Grab starting cursor position */

/* ========================================================================== */
/*                            MONITOR STATE                                   */
/* ========================================================================== */

struct wlr_output_layout *output_layout; /**< Output layout configuration */
struct wlr_box sgeom; /**< Total screen geometry (all monitors) */
struct wl_list mons;  /**< List of all monitors */
Monitor *selmon;      /**< Currently selected monitor */
int locked;           /**< Is session locked? */

/* ========================================================================== */
/*                              XWAYLAND                                      */
/* ========================================================================== */

#ifdef XWAYLAND
struct wlr_xwayland *xwayland; /**< XWayland server instance */
#endif
