/**
 * @file window.c
 * @brief Window management and client operations
 *
 * Core window management functionality including:
 * - Client geometry (resize, arrange, applybounds)
 * - Window state (floating, fullscreen, tags)
 * - Focus management (focusclient, focusstack)
 * - Keybind actions (spawn, killclient, toggle*, tag, view)
 * - Session lock handling
 */

#include "zurin.h"
#include <wlr/types/wlr_xdg_shell.h>

/** Constrain client geometry to stay within bounds */
void applybounds(Client *c, struct wlr_box *bbox) {

  c->geom.width = MAX(1 + 2 * (int)c->bw, c->geom.width);
  c->geom.height = MAX(1 + 2 * (int)c->bw, c->geom.height);

  if (c->geom.x >= bbox->x + bbox->width)
    c->geom.x = bbox->x + bbox->width - c->geom.width;
  if (c->geom.y >= bbox->y + bbox->height)
    c->geom.y = bbox->y + bbox->height - c->geom.height;
  if (c->geom.x + c->geom.width <= bbox->x)
    c->geom.x = bbox->x;
  if (c->geom.y + c->geom.height <= bbox->y)
    c->geom.y = bbox->y;
}

/** Find a monitor by output name (rules may use monitor = "DP-1"). */
Monitor *monitor_by_name(const char *name) {
  Monitor *m;
  wl_list_for_each(m, &mons, link) {
    if (strcmp(m->wlr_output->name, name) == 0)
      return m;
  }
  return NULL;
}

/** Does the client match this rule's app_id/title/window_type conditions? */
static int rule_matches(const Rule *r, Client *c, const char *appid,
                        const char *title) {
  if (r->set & RULE_WINDOW_TYPE) {
#ifdef XWAYLAND
    if (!client_is_x11(c) ||
        !wlr_xwayland_surface_has_window_type(
            c->surface.xwayland,
            (enum wlr_xwayland_net_wm_window_type)r->window_type))
      return 0;
#else
    return 0;
#endif
  }

  if (r->set & RULE_ID_REGEX) {
    if (!appid || regexec(&r->id_re, appid, 0, NULL, 0) != 0)
      return 0;
  } else if (r->id && (!appid || !strstr(appid, r->id))) {
    return 0;
  }

  if (r->set & RULE_TITLE_REGEX) {
    if (!title || regexec(&r->title_re, title, 0, NULL, 0) != 0)
      return 0;
  } else if (r->title && (!title || !strstr(title, r->title))) {
    return 0;
  }
  return 1;
}

/**
 * @brief Apply window rules based on app_id/title.
 *
 * Rules are evaluated in order and only fields explicitly present in the
 * TOML entry are applied (Rule.set bitmask), so a rule that only sets
 * `opacity` cannot accidentally reset `floating`. `tags` from matching
 * rules accumulate.
 */
void applyrules(Client *c) {

  const char *appid = client_get_appid(c);
  const char *title = client_get_title(c);
  Monitor *mon = selmon;
  uint32_t newtags = 0;
  int floating = c->isfloating;
  int has_opacity = 0, has_size = 0, has_position = 0;
  int has_center = 0, has_border = 0, has_gaps = 0, has_fullscreen = 0;
  int has_fakefullscreen = 0, has_sticky = 0;
  float opacity = 1.0f;
  int pos_x = 0, pos_y = 0, size_w = 0, size_h = 0;
  int center = 0, border = 1, gaps = 1, fullscreen = 0;
  int fakefullscreen = 0, sticky = 0;

  const Rule *r;
  for (r = cfg.rules; r < (cfg.rules + cfg.rules_count); r++) {
    if (!rule_matches(r, c, appid, title))
      continue;

    if (r->set & RULE_FLOATING)
      floating = r->isfloating;
    if (r->set & RULE_TAGS)
      newtags |= r->tags;
    if (r->set & RULE_MONITOR) {
      Monitor *m = NULL;
      if (r->monitor_name)
        m = monitor_by_name(r->monitor_name);
      else {
        int i = 0;
        Monitor *it;
        wl_list_for_each(it, &mons, link) {
          if (r->monitor == i++) {
            m = it;
            break;
          }
        }
      }
      if (m)
        mon = m;
    }
    if (r->set & RULE_OPACITY) {
      has_opacity = 1;
      opacity = r->opacity;
    }
    if (r->set & RULE_SIZE) {
      has_size = 1;
      size_w = r->w;
      size_h = r->h;
    }
    if (r->set & RULE_POSITION) {
      has_position = 1;
      pos_x = r->x;
      pos_y = r->y;
    }
    if (r->set & RULE_CENTER) {
      has_center = 1;
      center = r->center;
    }
    if (r->set & RULE_BORDER) {
      has_border = 1;
      border = r->border;
    }
    if (r->set & RULE_GAPS) {
      has_gaps = 1;
      gaps = r->gaps;
    }
    if (r->set & RULE_FULLSCREEN) {
      has_fullscreen = 1;
      fullscreen = r->fullscreen;
    }
    if (r->set & RULE_FAKEFULLSCREEN) {
      has_fakefullscreen = 1;
      fakefullscreen = r->fakefullscreen;
    }
    if (r->set & RULE_STICKY) {
      has_sticky = 1;
      sticky = r->sticky;
    }
  }

  if (has_sticky)
    c->sticky = sticky;

  floating |= client_is_float_type(c);

  /* Picture-in-Picture: hardcoded detection, always floating and visible on
   * every workspace (see pip_place() for the corner anchoring). */
  if (client_is_pip_type(c)) {
    c->pip = 1;
    c->sticky = 1;
    floating = 1;
  }

  c->isfloating = floating;
  setmon(c, mon, newtags);

  /* Apply styling/geometry after the monitor is final. */
  c->rule_fullscreen = has_fullscreen ? fullscreen : 0;
  c->rule_fakefullscreen =
      (has_fakefullscreen ? fakefullscreen : 0) && !c->pip;

  if (has_border) {
    int new_bw = border ? (int)cfg.borderpx : 0;
    if (c->geom.width > 0 && new_bw != (int)c->bw) {
      /* Keep the content size: adjust for the border change. */
      c->geom.width += 2 * (new_bw - (int)c->bw);
      c->geom.height += 2 * (new_bw - (int)c->bw);
    }
    c->bw = new_bw;
    c->border_disabled = !border;
    /* Floating clients are not resized again after map, so refresh the border
     * rectangles here or a rule that hides the border would still render it. */
    if (c->mon && client_surface(c)->mapped)
      resize(c, c->geom, 0);
  }

  if (has_gaps)
    c->no_gaps = !gaps;

  if (has_opacity) {
    c->has_opacity = 1;
    c->opacity = opacity;
  }

  if (c->isfloating && c->mon) {
    if (has_size) {
      c->geom.width = size_w + 2 * (int)c->bw;
      c->geom.height = size_h + 2 * (int)c->bw;
    }
    if (has_position) {
      c->geom.x = c->mon->m.x + pos_x;
      c->geom.y = c->mon->m.y + pos_y;
    } else if (has_center && center) {
      c->geom.x = c->mon->w.x + (c->mon->w.width - c->geom.width) / 2;
      c->geom.y = c->mon->w.y + (c->mon->w.height - c->geom.height) / 2;
    }
    applybounds(c, &c->mon->w);
  }

  /* Picture-in-Picture default size (hardcoded, no config): 16:9 capped at
   * 40% of the work area. An explicit rule size still wins. */
  if (c->pip && c->mon && !has_size) {
    int bw = 2 * (int)c->bw;
    int w = MIN(480, c->mon->w.width * 2 / 5);
    int h = w * 9 / 16;
    if (h > c->mon->w.height * 2 / 5) {
      h = c->mon->w.height * 2 / 5;
      w = h * 16 / 9;
    }
    c->geom.width = w + bw;
    c->geom.height = h + bw;
  }
}

/** Rearrange windows on a monitor using the current layout */
void arrange(Monitor *m) {
  Client *c;

  if (!m)
    return;
  if (!m->wlr_output->enabled)
    return;

  wl_list_for_each(c, &clients, link) {
    if (c->mon != m)
      continue;

    wlr_scene_node_set_enabled(&c->scene->node, VISIBLEON(c, m));
    client_set_suspended(c, !VISIBLEON(c, m));

    if (c->scene->node.parent == layers[LyrFS] ||
        c->scene->node.parent == layers[LyrOverlay])
      continue;

    if (!m->lt[m->sellt]->arrange) {
      wlr_scene_node_reparent(&c->scene->node, layers[LyrTile]);
    } else if (c->isfloating) {
      wlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);
    }
  }

  wlr_scene_node_set_enabled(&m->fullscreen_bg->node,
                             (c = focustop(m)) && c->isfullscreen);

  snprintf(m->ltsymbol, sizeof(m->ltsymbol), "%s", m->lt[m->sellt]->symbol);

  if (m->lt[m->sellt]->arrange)
    m->lt[m->sellt]->arrange(m);

  /* PiP windows are re-anchored after every layout pass so monitor, gap and
   * reload changes keep them in place. */
  wl_list_for_each(c, &clients, link) {
    if (c->mon == m && c->pip)
      pip_place(c);
  }

  motionnotify(0, NULL, 0, 0, 0, 0);
  checkidleinhibitor(NULL);
}

/** Switch to a different virtual terminal */
void chvt(const Arg *arg) {
  if (!session)
    return;
  wlr_session_change_vt(session, arg->ui);
}

/** Recursively set opacity on a scene node tree */
void set_opacity(struct wlr_scene_node *node, float opacity) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree *tree = wl_container_of(node, tree, node);
    struct wlr_scene_node *child;
    wl_list_for_each(child, &tree->children, link) {
      set_opacity(child, opacity);
    }
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer *buffer = wl_container_of(node, buffer, node);
    wlr_scene_buffer_set_opacity(buffer, opacity);
  }
}

/** Set opacity for a client's scene tree */
void client_set_opacity(Client *c, float opacity) {
  if (c && c->scene) {
    set_opacity(&c->scene->node, opacity);
  }
}

/**
 * @brief Effective opacity of a client.
 *
 * A per-window override (rule or runtime action) wins over the global
 * active/inactive values from [settings.appearance].
 */
float client_effective_opacity(Client *c, int focused) {
  if (!c)
    return 1.0f;
  if (c->has_opacity)
    return c->opacity;
  return focused ? cfg.appearance.active_opacity
                 : cfg.appearance.inactive_opacity;
}

/** Apply the effective opacity for the given focus state. */
void client_update_opacity(Client *c, int focused) {
  client_set_opacity(c, client_effective_opacity(c, focused));
}

/** Reapply the effective opacity to every mapped client (config reload). */
void clients_reapply_opacity(void) {
  Client *c;
  wl_list_for_each(c, &clients, link) {
    if (c->scene)
      client_update_opacity(c, c == focustop(c->mon));
  }
}

/**
 * @brief Re-apply border_width to every mapped window after a reload.
 *
 * Windows keep their `c->bw` from map time, so a changed `border_width` in
 * the config only reached windows mapped afterwards. Adjust the geometry to
 * keep the content size, then let the caller arrange the monitors.
 */
void clients_reapply_border_width(void) {
  Client *c;
  wl_list_for_each(c, &clients, link) {
    if (!c->mon || !c->scene || !client_surface(c)->mapped)
      continue;
    unsigned int target = (c->isfullscreen || c->border_disabled)
                              ? 0
                              : cfg.borderpx;
    if (target == c->bw)
      continue;
    int delta = (int)target - (int)c->bw;
    if (c->geom.width > 0 && !c->isfullscreen) {
      c->geom.width += 2 * delta;
      c->geom.height += 2 * delta;
    }
    c->bw = target;
    resize(c, c->geom, 0);
  }
}

/**
 * @brief Anchor a Picture-in-Picture window to its remembered corner.
 *
 * Keeps the current size (the user may resize it) clamped to 40% of the work
 * area; the margin follows [settings.appearance] gaps_out and borders are the
 * normal ones. Called on map, on every arrange() and after drags.
 */
void pip_place(Client *c) {
  if (!c || !c->pip || !c->mon || !client_surface(c)->mapped)
    return;

  struct wlr_box wa = c->mon->w;
  int bw = 2 * (int)c->bw;
  int margin = cfg.appearance.gaps_out;
  int w = c->geom.width > 0 ? c->geom.width : 480 + bw;
  int h = c->geom.height > 0 ? c->geom.height : 270 + bw;
  int maxw = wa.width * 2 / 5 + bw;
  int maxh = wa.height * 2 / 5 + bw;
  if (w > maxw)
    w = maxw;
  if (h > maxh)
    h = maxh;
  if (w < 160 + bw)
    w = 160 + bw;
  if (h < 90 + bw)
    h = 90 + bw;

  int x, y;
  switch (c->pip_corner) {
  case PIP_CORNER_BL:
    x = wa.x + margin;
    y = wa.y + wa.height - h - margin;
    break;
  case PIP_CORNER_TR:
    x = wa.x + wa.width - w - margin;
    y = wa.y + margin;
    break;
  case PIP_CORNER_TL:
    x = wa.x + margin;
    y = wa.y + margin;
    break;
  case PIP_CORNER_BR:
  default:
    x = wa.x + wa.width - w - margin;
    y = wa.y + wa.height - h - margin;
    break;
  }
  resize(c, (struct wlr_box){.x = x, .y = y, .width = w, .height = h}, 0);
}

/** Snap a dragged Picture-in-Picture window to the nearest monitor corner. */
void pip_snap_to_corner(Client *c) {
  if (!c || !c->pip || !c->mon)
    return;
  int cx = c->geom.x + c->geom.width / 2;
  int cy = c->geom.y + c->geom.height / 2;
  int mx = c->mon->w.x + c->mon->w.width / 2;
  int my = c->mon->w.y + c->mon->w.height / 2;
  c->pip_corner = (cy < my) ? ((cx < mx) ? PIP_CORNER_TL : PIP_CORNER_TR)
                            : ((cx < mx) ? PIP_CORNER_BL : PIP_CORNER_BR);
  pip_place(c);
}

/** Keybind action: override the focused window's opacity. */
void setopacity(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (!sel)
    return;
  sel->has_opacity = 1;
  sel->opacity = arg->f;
  client_set_opacity(sel, sel->opacity);
  ipc_emit_opacity(sel);
}

/** Keybind action: drop the focused window's opacity override. */
void resetopacity(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (!sel)
    return;
  sel->has_opacity = 0;
  client_update_opacity(sel, 1);
  ipc_emit_opacity(sel);
}

/** Check for active idle inhibitors and update idle state */
void checkidleinhibitor(struct wlr_surface *exclude) {
  int inhibited = 0, unused_lx, unused_ly;
  struct wlr_idle_inhibitor_v1 *inhibitor;
  wl_list_for_each(inhibitor, &idle_inhibit_mgr->inhibitors, link) {
    struct wlr_surface *surface =
        wlr_surface_get_root_surface(inhibitor->surface);
    struct wlr_scene_tree *tree = surface->data;
    if (exclude != surface &&
        (cfg.bypass_surface_visibility ||
         (!tree ||
          wlr_scene_node_coords(&tree->node, &unused_lx, &unused_ly)))) {
      inhibited = 1;
      break;
    }
  }

  wlr_idle_notifier_v1_set_inhibited(idle_notifier, inhibited);
}

/** Handle XDG surface commit - applies initial rules and resizes */
void commitnotify(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, commit);

  if (c->surface.xdg->initial_commit) {

    applyrules(c);
    if (c->mon) {
      client_set_scale(client_surface(c), c->mon->wlr_output->scale);
    }

    wlr_xdg_toplevel_set_wm_capabilities(
        c->surface.xdg->toplevel, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
    if (c->decoration)
      requestdecorationmode(&c->set_decoration_mode, c->decoration);
    wlr_xdg_toplevel_set_size(c->surface.xdg->toplevel, 0, 0);
    return;
  }

  resize(c, c->geom, (c->isfloating && !c->isfullscreen));

  if (c->resize && c->resize <= c->surface.xdg->current.configure_serial)
    c->resize = 0;
}

/** Handle popup surface commit for positioning */
void commitpopup(struct wl_listener *listener, void *data) {
  struct wlr_surface *surface = data;
  struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);
  LayerSurface *l = NULL;
  Client *c = NULL;
  struct wlr_box box;
  int type = -1;

  if (!popup->base->initial_commit)
    return;

  type = toplevel_from_wlr_surface(popup->base->surface, &c, &l);
  if (!popup->parent || type < 0)
    return;

  if ((l && !l->mon) || (c && !c->mon)) {
    wlr_xdg_popup_destroy(popup);
    return;
  }

  struct wlr_scene_tree *parent_tree;
  if (type == LayerShell && l)
    parent_tree = l->popups;
  else if (type == XDGShell && c)
    parent_tree = c->scene_surface;
  else
    return;

  if (!parent_tree)
    return;

  struct wlr_scene_tree *popup_tree =
      wlr_scene_xdg_surface_create(parent_tree, popup->base);
  popup->base->surface->data = popup_tree;

  box = type == LayerShell ? l->mon->m : c->mon->m;
  box.x -= (type == LayerShell ? l->scene->node.x : c->geom.x);
  box.y -= (type == LayerShell ? l->scene->node.y : c->geom.y);
  wlr_xdg_popup_unconstrain_from_box(popup, &box);

  wlr_scene_node_raise_to_top(&popup_tree->node);

  wl_list_remove(&listener->link);
  free(listener);
}

/** Handle new XDG decoration request */
void createdecoration(struct wl_listener *listener, void *data) {
  struct wlr_xdg_toplevel_decoration_v1 *deco = data;
  Client *c = deco->toplevel->base->data;
  c->decoration = deco;

  LISTEN(&deco->events.request_mode, &c->set_decoration_mode,
         requestdecorationmode);
  LISTEN(&deco->events.destroy, &c->destroy_decoration, destroydecoration);

  requestdecorationmode(&c->set_decoration_mode, deco);
}

/** Handle new idle inhibitor creation */
void createidleinhibitor(struct wl_listener *listener, void *data) {
  struct wlr_idle_inhibitor_v1 *idle_inhibitor = data;
  LISTEN_STATIC(&idle_inhibitor->events.destroy, destroyidleinhibitor);

  checkidleinhibitor(NULL);
}

/** Create lock surface for session lock */
void createlocksurface(struct wl_listener *listener, void *data) {
  SessionLock *lock = wl_container_of(listener, lock, new_surface);
  struct wlr_session_lock_surface_v1 *lock_surface = data;
  Monitor *m = lock_surface->output->data;
  struct wlr_scene_tree *scene_tree = lock_surface->surface->data =
      wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);
  m->lock_surface = lock_surface;

  wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
  wlr_session_lock_surface_v1_configure(lock_surface, m->m.width, m->m.height);

  LISTEN(&lock_surface->events.destroy, &m->destroy_lock_surface,
         destroylocksurface);

  if (m == selmon)
    client_notify_enter(lock_surface->surface, wlr_seat_get_keyboard(seat));
}

/** Handle new XDG toplevel (window) creation */
void createnotify(struct wl_listener *listener, void *data) {

  struct wlr_xdg_toplevel *toplevel = data;
  Client *c = NULL;

  c = toplevel->base->data = ecalloc(1, sizeof(*c));
  c->surface.xdg = toplevel->base;
  c->bw = cfg.borderpx;

  LISTEN(&toplevel->base->surface->events.commit, &c->commit, commitnotify);
  LISTEN(&toplevel->base->surface->events.map, &c->map, mapnotify);
  LISTEN(&toplevel->base->surface->events.unmap, &c->unmap, unmapnotify);
  LISTEN(&toplevel->events.destroy, &c->destroy, destroynotify);
  LISTEN(&toplevel->events.request_fullscreen, &c->fullscreen,
         fullscreennotify);
  LISTEN(&toplevel->events.request_maximize, &c->maximize, maximizenotify);
  LISTEN(&toplevel->events.set_title, &c->set_title, updatetitle);
}

void createpopup(struct wl_listener *listener, void *data) {

  struct wlr_xdg_popup *popup = data;
  LISTEN_STATIC(&popup->base->surface->events.commit, commitpopup);
}

void destroydecoration(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, destroy_decoration);

  wl_list_remove(&c->destroy_decoration.link);
  wl_list_remove(&c->set_decoration_mode.link);
  c->decoration = NULL;
}

/** Handle drag icon destruction */
void destroydragicon(struct wl_listener *listener, void *data) {

  focusclient(focustop(selmon), 1);
  motionnotify(0, NULL, 0, 0, 0, 0);
  wl_list_remove(&listener->link);
  free(listener);
}

/** Handle idle inhibitor destruction */
void destroyidleinhibitor(struct wl_listener *listener, void *data) {

  checkidleinhibitor(wlr_surface_get_root_surface(data));
  wl_list_remove(&listener->link);
  free(listener);
}

/** Destroy session lock and restore normal state */
void destroylock(SessionLock *lock, int unlock) {
  wlr_seat_keyboard_notify_clear_focus(seat);
  if ((locked = !unlock))
    goto destroy;

  wlr_scene_node_set_enabled(&locked_bg->node, 0);

  focusclient(focustop(selmon), 0);
  motionnotify(0, NULL, 0, 0, 0, 0);

destroy:
  wl_list_remove(&lock->new_surface.link);
  wl_list_remove(&lock->unlock.link);
  wl_list_remove(&lock->destroy.link);

  wlr_scene_node_destroy(&lock->scene->node);
  cur_lock = NULL;
  free(lock);
}

/** Handle lock surface destruction */
void destroylocksurface(struct wl_listener *listener, void *data) {
  Monitor *m = wl_container_of(listener, m, destroy_lock_surface);
  struct wlr_session_lock_surface_v1 *surface, *lock_surface = m->lock_surface;

  m->lock_surface = NULL;
  wl_list_remove(&m->destroy_lock_surface.link);

  if (lock_surface->surface != seat->keyboard_state.focused_surface)
    return;

  if (locked && cur_lock && !wl_list_empty(&cur_lock->surfaces)) {
    surface = wl_container_of(cur_lock->surfaces.next, surface, link);
    client_notify_enter(surface->surface, wlr_seat_get_keyboard(seat));
  } else if (!locked) {
    focusclient(focustop(selmon), 1);
  } else {
    wlr_seat_keyboard_clear_focus(seat);
  }
}

/** Handle client/window destruction - cleanup listeners */
void destroynotify(struct wl_listener *listener, void *data) {

  Client *c = wl_container_of(listener, c, destroy);
  ipc_emit_close(c);
  wl_list_remove(&c->destroy.link);
  wl_list_remove(&c->set_title.link);
  wl_list_remove(&c->fullscreen.link);
#ifdef XWAYLAND
  if (c->type != XDGShell) {
    wl_list_remove(&c->activate.link);
    wl_list_remove(&c->associate.link);
    wl_list_remove(&c->configure.link);
    wl_list_remove(&c->dissociate.link);
    wl_list_remove(&c->set_hints.link);
  } else
#endif
  {
    wl_list_remove(&c->commit.link);
    wl_list_remove(&c->map.link);
    wl_list_remove(&c->unmap.link);
    wl_list_remove(&c->maximize.link);
  }
  if (c->dwindle_node)
    dwindle_remove_window(c);
  free(c);
}

/** Handle session lock manager destruction */
void destroysessionlock(struct wl_listener *listener, void *data) {
  SessionLock *lock = wl_container_of(listener, lock, destroy);
  destroylock(lock, 0);
}

/** Focus a client - update keyboard focus, borders, and opacity */
void focusclient(Client *c, int lift) {
  struct wlr_surface *old = seat->keyboard_state.focused_surface;
  int unused_lx, unused_ly, old_client_type;
  Client *old_c = NULL;
  LayerSurface *old_l = NULL;

  if (locked)
    return;

  if (c && lift)
    wlr_scene_node_raise_to_top(&c->scene->node);

  if (c && client_surface(c) == old)
    return;

  if ((old_client_type = toplevel_from_wlr_surface(old, &old_c, &old_l)) ==
      XDGShell) {
    struct wlr_xdg_popup *popup, *tmp;
    wl_list_for_each_safe(popup, tmp, &old_c->surface.xdg->popups, link)
        wlr_xdg_popup_destroy(popup);
  }

  if (c && !client_is_unmanaged(c)) {
    wl_list_remove(&c->flink);
    wl_list_insert(&fstack, &c->flink);
    selmon = c->mon;
    c->isurgent = 0;

    if (!exclusive_focus && !seat->drag) {
      client_set_border_color(c, cfg.focuscolor);
      client_update_opacity(c, 1);
    }
  }

  if (old && (!c || client_surface(c) != old)) {

    if (old_client_type == LayerShell &&
        wlr_scene_node_coords(&old_l->scene->node, &unused_lx, &unused_ly) &&
        old_l->layer_surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
      return;
    } else if (old_c && old_c == exclusive_focus && client_wants_focus(old_c)) {
      return;

    } else if (old_c && !client_is_unmanaged(old_c) &&
               (!c || !client_wants_focus(c))) {
      client_set_border_color(old_c, cfg.bordercolor);
      client_update_opacity(old_c, 0);

      client_activate_surface(old, 0);
    }
  }
  printstatus();

  if (!c) {

    wlr_seat_keyboard_notify_clear_focus(seat);
    return;
  }

  motionnotify(0, NULL, 0, 0, 0, 0);

  client_notify_enter(client_surface(c), wlr_seat_get_keyboard(seat));

  client_activate_surface(client_surface(c), 1);
  ipc_emit_client("client_focused", c);
}

/** Focus a different monitor (keybind action) */
void focusmon(const Arg *arg) {
  int i = 0, nmons = wl_list_length(&mons);
  if (nmons) {
    do
      selmon = dirtomon(arg->i);
    while (!selmon->wlr_output->enabled && i++ < nmons);
  }
  focusclient(focustop(selmon), 1);
}

/** Focus next/previous window in stack (keybind action) */
void focusstack(const Arg *arg) {

  Client *c, *sel = focustop(selmon);
  if (!sel || (sel->isfullscreen && !client_has_children(sel)))
    return;
  if (arg->i > 0) {
    wl_list_for_each(c, &sel->link, link) {
      if (&c->link == &clients)
        continue;
      if (VISIBLEON(c, selmon))
        break;
    }
  } else {
    wl_list_for_each_reverse(c, &sel->link, link) {
      if (&c->link == &clients)
        continue;
      if (VISIBLEON(c, selmon))
        break;
    }
  }

  focusclient(c, 1);
}

/** Get the top visible client on a monitor */
Client *focustop(Monitor *m) {
  Client *c;
  wl_list_for_each(c, &fstack, flink) {
    if (VISIBLEON(c, m))
      return c;
  }
  return NULL;
}

/** True when two 1-D intervals share more than a point. */
static int interval_overlap(int a0, int a1, int b0, int b1) {
  return a0 < b1 && b0 < a1;
}

/**
 * @brief Find the closest client on monitor m in the given direction.
 *
 * Geometrically based: a candidate must be on the requested side of the
 * focused window (by center point) and overlap it on the orthogonal axis,
 * so windows that are merely diagonal are ignored. The score penalizes
 * orthogonal misalignment to prefer the "same row/column" neighbour.
 */
static Client *client_directional(Monitor *m, Client *from, int dir) {
  if (!m || !from)
    return NULL;

  struct wlr_box f = from->geom;
  int fx = f.x + f.width / 2;
  int fy = f.y + f.height / 2;
  Client *best = NULL;
  long best_score = 0;

  Client *c;
  wl_list_for_each(c, &clients, link) {
    if (c == from || !VISIBLEON(c, m) || c->isfullscreen)
      continue;

    struct wlr_box g = c->geom;
    int cx = g.x + g.width / 2;
    int cy = g.y + g.height / 2;
    long score = 0;
    int ok = 0;

    switch (dir) {
    case WLR_DIRECTION_LEFT:
      ok = cx < fx && interval_overlap(f.y, f.y + f.height, g.y, g.y + g.height);
      score = (fx - cx) + 2L * labs((long)fy - cy);
      break;
    case WLR_DIRECTION_RIGHT:
      ok = cx > fx && interval_overlap(f.y, f.y + f.height, g.y, g.y + g.height);
      score = (cx - fx) + 2L * labs((long)fy - cy);
      break;
    case WLR_DIRECTION_UP:
      ok = cy < fy && interval_overlap(f.x, f.x + f.width, g.x, g.x + g.width);
      score = (fy - cy) + 2L * labs((long)fx - cx);
      break;
    case WLR_DIRECTION_DOWN:
      ok = cy > fy && interval_overlap(f.x, f.x + f.width, g.x, g.x + g.width);
      score = (cy - fy) + 2L * labs((long)fx - cx);
      break;
    default:
      return NULL;
    }

    if (ok && (!best || score < best_score)) {
      best = c;
      best_score = score;
    }
  }
  return best;
}

/**
 * @brief Focus the nearest window in the given direction.
 *
 * Falls back to the adjacent output when the current monitor has no window
 * on that side (mirrors focusmon's monitor switching).
 */
void focusdir(const Arg *arg) {
  if (!selmon)
    return;
  Client *sel = focustop(selmon);
  Client *target = sel ? client_directional(selmon, sel, arg->i) : NULL;
  if (target) {
    focusclient(target, 1);
    return;
  }

  Monitor *m = dirtomon((enum wlr_direction)arg->i);
  if (m && m != selmon) {
    selmon = m;
    focusclient(focustop(m), 1);
  }
}

/**
 * @brief Swap the focused window with its neighbour in the given direction.
 *
 * Tiled windows exchange their dwindle nodes (topology and ratios intact);
 * floating windows exchange positions. Mixed pairs are ignored in v1.
 */
void swapwindow(const Arg *arg) {
  if (!selmon)
    return;
  Client *sel = focustop(selmon);
  if (!sel || sel->isfullscreen)
    return;

  Client *target = client_directional(selmon, sel, arg->i);
  if (!target || target->isfullscreen)
    return;

  if (!sel->isfloating && !target->isfloating) {
    dwindle_swap_clients(sel, target);
    arrange(selmon);
  } else if (sel->isfloating && target->isfloating) {
    struct wlr_box tmp = sel->geom;
    resize(sel, target->geom, 0);
    resize(target, tmp, 0);
  }
  focusclient(sel, 1);
}

/**
 * @brief Keyboard resize of the focused window.
 *
 * Floating windows grow/shrink by dx/dy pixels; tiled windows adjust the
 * dwindle split ratio through dwindle_resize_client().
 */
void resizeactive(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (!sel || !arg || !arg->v || sel->isfullscreen)
    return;
  const ResizeArg *r = arg->v;

  if (sel->isfloating) {
    struct wlr_box geo = sel->geom;
    geo.width = MAX(50 + 2 * (int)sel->bw, geo.width + r->dx);
    geo.height = MAX(50 + 2 * (int)sel->bw, geo.height + r->dy);
    resize(sel, geo, 1);
  } else {
    dwindle_resize_client(sel, r->dx, r->dy);
  }
}

/** Handle fullscreen request from client */
void fullscreennotify(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, fullscreen);
  setfullscreen(c, client_wants_fullscreen(c));
}

/** Close the focused window (keybind action) */
void killclient(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (sel)
    client_send_close(sel);
}

/** Lock the session (screen locker protocol) */
void locksession(struct wl_listener *listener, void *data) {
  struct wlr_session_lock_v1 *session_lock = data;
  SessionLock *lock;
  wlr_scene_node_set_enabled(&locked_bg->node, 1);
  if (cur_lock) {
    wlr_session_lock_v1_destroy(session_lock);
    return;
  }
  lock = session_lock->data = ecalloc(1, sizeof(*lock));
  focusclient(NULL, 0);
  input_reset_mode();

  lock->scene = wlr_scene_tree_create(layers[LyrBlock]);
  cur_lock = lock->lock = session_lock;
  locked = 1;

  LISTEN(&session_lock->events.new_surface, &lock->new_surface,
         createlocksurface);
  LISTEN(&session_lock->events.destroy, &lock->destroy, destroysessionlock);
  LISTEN(&session_lock->events.unlock, &lock->unlock, unlocksession);

  wlr_session_lock_v1_send_locked(session_lock);
}

/**
 * @brief Reapply the effective opacity before a monitor frame is committed.
 *
 * wlr_scene_surface rewrites the scene buffer opacity from the client's
 * alpha-modifier state (1.0 when unused) on every surface commit — including
 * subsurfaces and popups, which a per-client commit listener cannot cover.
 * Reapplying right before the scene commit is the single place that catches
 * every surface. Opaque windows are skipped, so the default configuration
 * pays nothing.
 */
void clients_reapply_opacity_on(Monitor *m) {
  if (!m)
    return;
  Client *c;
  wl_list_for_each(c, &clients, link) {
    if (c->mon != m || !c->scene)
      continue;
    float target = client_effective_opacity(c, c == focustop(m));
    if (target == 1.0f && !c->has_opacity)
      continue;
    client_set_opacity(c, target);
  }
}

/** Handle XDG surface map - add to scene graph and arrange */
void mapnotify(struct wl_listener *listener, void *data) {

  Client *p = NULL;
  Client *w, *c = wl_container_of(listener, c, map);
  Monitor *m;
  int i;

  c->scene = client_surface(c)->data = wlr_scene_tree_create(layers[LyrTile]);

  wlr_scene_node_set_enabled(&c->scene->node, client_is_unmanaged(c));
  c->scene_surface =
      c->type == XDGShell
          ? wlr_scene_xdg_surface_create(c->scene, c->surface.xdg)
          : wlr_scene_subsurface_tree_create(c->scene, client_surface(c));
  c->scene->node.data = c->scene_surface->node.data = c;

  client_get_geometry(c, &c->geom);

  if (client_is_unmanaged(c)) {

    wlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);
    m = c->mon ? c->mon
               : (selmon ? selmon : wl_container_of(mons.next, m, link));
    c->geom.x = m->m.x + (m->m.width - c->geom.width) / 2;
    c->geom.y = m->m.y + (m->m.height - c->geom.height) / 2;
    wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
    client_set_size(c, c->geom.width, c->geom.height);
    if (client_wants_focus(c)) {
      focusclient(c, 1);
      exclusive_focus = c;
    }
    goto unset_fullscreen;
  }

  for (i = 0; i < 4; i++) {
    c->border[i] = wlr_scene_rect_create(
        c->scene, 0, 0, c->isurgent ? cfg.urgentcolor : cfg.bordercolor);
    c->border[i]->node.data = c;
  }

  client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT |
                          WLR_EDGE_RIGHT);
  c->geom.width += 2 * c->bw;
  c->geom.height += 2 * c->bw;

  wl_list_insert(&clients, &c->link);
  wl_list_insert(&fstack, &c->flink);

  if ((p = client_get_parent(c))) {
    c->isfloating = 1;
    setmon(c, p->mon, p->tags);
    c->geom.x = p->geom.x + (p->geom.width - c->geom.width) / 2;
    c->geom.y = p->geom.y + (p->geom.height - c->geom.height) / 2;
    resize(c, c->geom, 0);
    wlr_scene_node_reparent(&c->scene->node, layers[LyrOverlay]);
    wlr_scene_node_set_enabled(&c->scene->node, 1);
    wlr_scene_node_raise_to_top(&c->scene->node);
  } else {
    applyrules(c);
    client_update_opacity(c, 0);

    /* Picture-in-Picture: anchored floating window, above tiles. */
    if (c->pip) {
      wlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);
      wlr_scene_node_raise_to_top(&c->scene->node);
      pip_place(c);
    }

    /* Always arrange tiled clients on map; only add to the dwindle tree when
     * not already inserted (e.g. by rules at initial commit). */
    if (!c->isfloating && c->mon) {
      if (!c->dwindle_node)
        dwindle_add_window(c);
      arrange(c->mon);
    }
  }
#ifdef XWAYLAND
  if (client_is_x11(c))
    x11_update_input_region(c);
#endif
  if (c->mon && (c->tags & c->mon->tagset[c->mon->seltags]))
    focusclient(c, 1);

  /* Rule-driven fullscreen: applied after the client is mapped and focused
   * so setfullscreen() can configure and reparent it normally. */
  if (c->rule_fullscreen && c->mon && !c->isfullscreen)
    setfullscreen(c, 1);

  /* Rule-driven fake fullscreen: fills the work area while keeping the
   * window tiled/floating (ignored for PiP, see applyrules). */
  if (c->rule_fakefullscreen && c->mon && !c->isfullscreen &&
      !c->isfakefullscreen)
    setfakefullscreen(c, 1);

  printstatus();
  ipc_emit_client("client_opened", c);

unset_fullscreen:
  m = c->mon ? c->mon : xytomon(c->geom.x, c->geom.y);
  wl_list_for_each(w, &clients, link) {
    if (w != c && w != p && w->isfullscreen && m == w->mon &&
        (w->tags & c->tags))
      setfullscreen(w, 0);
  }
}

void maximizenotify(struct wl_listener *listener, void *data) {

  Client *c = wl_container_of(listener, c, maximize);
  if (c->surface.xdg->initialized &&
      wl_resource_get_version(c->surface.xdg->toplevel->resource) <
          XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION)
    wlr_xdg_surface_schedule_configure(c->surface.xdg);
}

void moveresize(const Arg *arg) {
  if (cursor_mode != CurNormal && cursor_mode != CurPressed)
    return;
  xytonode(cursor->x, cursor->y, NULL, &grabc, NULL, NULL, NULL);
  if (!grabc || client_is_unmanaged(grabc) || grabc->isfullscreen)
    return;

  switch (cursor_mode = arg->ui) {
  case CurMove:

    grab_was_tiled = !grabc->isfloating;
    if (grab_was_tiled) {

      dwindle_remove_window(grabc);

      arrange(grabc->mon);
    }

    setfloating(grabc, 1);

    grabcx = grabc->geom.width / 2;
    grabcy = grabc->geom.height / 2;
    wlr_cursor_set_xcursor(cursor, cursor_mgr, "all-scroll");
    break;
  case CurResize:

    if (!grabc->isfloating) {

      grabcx = (int)round(cursor->x);
      grabcy = (int)round(cursor->y);
      wlr_cursor_set_xcursor(cursor, cursor_mgr, "se-resize");
    } else {

      wlr_cursor_warp_closest(cursor, NULL, grabc->geom.x + grabc->geom.width,
                              grabc->geom.y + grabc->geom.height);
      wlr_cursor_set_xcursor(cursor, cursor_mgr, "se-resize");
    }
    break;
  }
}

/** Handle pointer focus - manage sloppy focus and notify clients */
void pointerfocus(Client *c, struct wlr_surface *surface, double sx, double sy,
                  uint32_t time) {
  struct timespec now;

  if (surface != seat->pointer_state.focused_surface && cfg.sloppyfocus &&
      time && c && !client_is_unmanaged(c))
    focusclient(c, 0);

  if (!surface) {
    wlr_seat_pointer_notify_clear_focus(seat);
    return;
  }

  if (!time) {
    clock_gettime(CLOCK_MONOTONIC, &now);
    time = now.tv_sec * 1000 + now.tv_nsec / 1000000;
  }

  wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
  wlr_seat_pointer_notify_motion(seat, time, sx, sy);
}

/** Print status information to stdout (for status bars in DEBUG mode) */
void printstatus(void) {
#ifdef DEBUG
  Monitor *m = NULL;
  Client *c;
  uint32_t occ, urg, sel;

  wl_list_for_each(m, &mons, link) {
    occ = urg = 0;
    wl_list_for_each(c, &clients, link) {
      if (c->mon != m)
        continue;
      occ |= c->tags;
      if (c->isurgent)
        urg |= c->tags;
    }
    if ((c = focustop(m))) {
      printf("%s title %s\n", m->wlr_output->name, client_get_title(c));
      printf("%s appid %s\n", m->wlr_output->name, client_get_appid(c));
      printf("%s fullscreen %d\n", m->wlr_output->name, c->isfullscreen);
      printf("%s floating %d\n", m->wlr_output->name, c->isfloating);
      sel = c->tags;
    } else {
      printf("%s title \n", m->wlr_output->name);
      printf("%s appid \n", m->wlr_output->name);
      printf("%s fullscreen \n", m->wlr_output->name);
      printf("%s floating \n", m->wlr_output->name);
      sel = 0;
    }

    printf("%s selmon %u\n", m->wlr_output->name, m == selmon);
    printf("%s tags %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32 "\n",
           m->wlr_output->name, occ, m->tagset[m->seltags], sel, urg);
    printf("%s layout %s\n", m->wlr_output->name, m->ltsymbol);
  }
  fflush(stdout);
#endif
}

/** Handle decoration mode request - force server-side decorations */
void requestdecorationmode(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, set_decoration_mode);
  if (c->surface.xdg->initialized)
    wlr_xdg_toplevel_decoration_v1_set_mode(
        c->decoration, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

/** Handle drag-and-drop start request */
void requeststartdrag(struct wl_listener *listener, void *data) {
  struct wlr_seat_request_start_drag_event *event = data;

  if (wlr_seat_validate_pointer_grab_serial(seat, event->origin, event->serial))
    wlr_seat_start_pointer_drag(seat, event->drag, event->serial);
  else
    wlr_data_source_destroy(event->drag->source);
}

/** Resize client to given geometry, update borders and scene graph */
void resize(Client *c, struct wlr_box geo, int interact) {
  struct wlr_box *bbox;
  struct wlr_box clip;

  if (!c->mon || !client_surface(c)->mapped)
    return;

  int geom_changed = (c->geom.x != geo.x || c->geom.y != geo.y ||
                      c->geom.width != geo.width || c->geom.height != geo.height);

  if (c->isfullscreen)
    bbox = &c->mon->m;
  else
    bbox = interact ? &sgeom : &c->mon->w;

  if (geom_changed) {
    client_set_bounds(c, geo.width, geo.height);
    c->geom = geo;
    applybounds(c, bbox);
    c->resize = client_set_size(c, c->geom.width - 2 * c->bw, c->geom.height - 2 * c->bw);
  }

  int nx = c->geom.x;
  int ny = c->geom.y;
  int nwidth = c->geom.width;
  int nheight = c->geom.height;

#ifdef XWAYLAND
  if (!client_is_x11(c))
#endif
  {
    if (c->surface.xdg->geometry.width > 0 && c->surface.xdg->geometry.width < c->geom.width - 2 * (int)c->bw) {
      nwidth = c->surface.xdg->geometry.width + 2 * (int)c->bw;
      nx += (c->geom.width - nwidth) / 2;
    }
    if (c->surface.xdg->geometry.height > 0 && c->surface.xdg->geometry.height < c->geom.height - 2 * (int)c->bw) {
      nheight = c->surface.xdg->geometry.height + 2 * (int)c->bw;
      ny += (c->geom.height - nheight) / 2;
    }
  }

  wlr_scene_node_set_position(&c->scene->node, nx, ny);
  wlr_scene_rect_set_size(c->border[0], nwidth, c->bw);
  wlr_scene_rect_set_size(c->border[1], nwidth, c->bw);
  wlr_scene_rect_set_size(c->border[2], c->bw, nheight - 2 * c->bw);
  wlr_scene_rect_set_size(c->border[3], c->bw, nheight - 2 * c->bw);
  wlr_scene_node_set_position(&c->border[1]->node, 0, nheight - c->bw);
  wlr_scene_node_set_position(&c->border[2]->node, 0, c->bw);
  wlr_scene_node_set_position(&c->border[3]->node, nwidth - c->bw, c->bw);

  wlr_scene_node_set_position(&c->scene_surface->node, c->bw, c->bw);
#ifdef XWAYLAND
  if (client_is_x11(c)) {
    clip = (struct wlr_box){
        .x = 0,
        .y = 0,
        .width = nwidth - 2 * c->bw,
        .height = nheight - 2 * c->bw,
    };
  } else
#endif
  {
    clip = (struct wlr_box){
        .x = c->surface.xdg->geometry.x,
        .y = c->surface.xdg->geometry.y,
        .width = nwidth - 2 * c->bw,
        .height = nheight - 2 * c->bw,
    };
  }
  wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
}

void setfloating(Client *c, int floating) {
  Client *p = client_get_parent(c);
  c->isfloating = floating;

  if (!c->mon || !client_surface(c)->mapped ||
      !c->mon->lt[c->mon->sellt]->arrange)
    return;

  wlr_scene_node_reparent(
      &c->scene->node, layers[c->isfullscreen || (p && p->isfullscreen) ? LyrFS
                              : c->isfloating ? LyrFloat
                                              : LyrTile]);
  arrange(c->mon);
  printstatus();
  ipc_emit_client_state(c);
}

/** Set fullscreen state for a client */
void setfullscreen(Client *c, int fullscreen) {
  c->isfullscreen = fullscreen;
  c->isfakefullscreen = 0; /* real fullscreen supersedes fake fullscreen */
  if (!c->mon || !client_surface(c)->mapped)
    return;
  c->bw = fullscreen ? 0 : (c->border_disabled ? 0 : cfg.borderpx);
  client_set_fullscreen(c, fullscreen);
  wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen ? LyrFS
                                                  : c->isfloating ? LyrFloat
                                                                  : LyrTile]);

  if (fullscreen) {
    c->prev = c->geom;
    resize(c, c->mon->m, 0);
  } else {
    resize(c, c->prev, 0);
  }
  arrange(c->mon);
  printstatus();
  ipc_emit_client_state(c);
}

/**
 * @brief Toggle fake fullscreen for a client.
 *
 * Tells the application it is fullscreen (xdg_toplevel fullscreen state, or
 * the XWayland equivalent) without changing the window's composition: no
 * resize, no border change, no reparenting. The window keeps its tiled or
 * floating slot while the app adapts its own UI. Real fullscreen supersedes
 * and clears this state.
 */
void setfakefullscreen(Client *c, int on) {
  if (!c || !client_surface(c)->mapped)
    return;
  if (c->isfullscreen)
    return;
  if (!!c->isfakefullscreen == !!on)
    return;

  c->isfakefullscreen = on;
  client_set_fullscreen(c, on);
  printstatus();
  ipc_emit_client_state(c);
}

/** Toggle fake fullscreen on the focused window (keybind action) */
void fakefullscreen(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (sel)
    setfakefullscreen(sel, !sel->isfakefullscreen);
}

/** Set or toggle the current layout (keybind action) */
void setlayout(const Arg *arg) {
  if (!selmon)
    return;

  /* Defensive guard: only accept arg->v pointing inside cfg.layouts
   * (config "setlayout N" used to store atoi() in the same union). */
  const Layout *l = NULL;
  if (arg && arg->v && cfg.layouts && cfg.layouts_count > 0) {
    uintptr_t p = (uintptr_t)arg->v;
    uintptr_t base = (uintptr_t)cfg.layouts;
    uintptr_t end = base + cfg.layouts_count * sizeof(Layout);
    if (p >= base && p < end && (p - base) % sizeof(Layout) == 0)
      l = (const Layout *)arg->v;
  }

  if (!l || l != selmon->lt[selmon->sellt])
    selmon->sellt ^= 1;
  if (l)
    selmon->lt[selmon->sellt] = l;

  snprintf(selmon->ltsymbol, sizeof(selmon->ltsymbol), "%s",
           selmon->lt[selmon->sellt]->symbol);
  arrange(selmon);
  printstatus();
  ipc_emit_layout(selmon);
}

/** Move a client to a different monitor */
void setmon(Client *c, Monitor *m, uint32_t newtags) {
  Monitor *oldmon = c->mon;

  if (oldmon == m)
    return;
  dwindle_remove_window(c); /* remove da árvore do monitor antigo (no-op se não estiver em árvore) */
  c->mon = m;
  c->prev = c->geom;

  if (oldmon)
    arrange(oldmon);
  if (m) {
    resize(c, c->geom, 0);
    c->tags = newtags ? newtags : m->tagset[m->seltags];
    if (!c->isfloating)
      dwindle_add_window(c);
    setfullscreen(c, c->isfullscreen);
    setfloating(c, c->isfloating);
  }
  focusclient(focustop(selmon), 1);
  /* Only real moves: the initial mapping (oldmon==NULL) has client_opened. */
  if (oldmon)
    ipc_emit_client_moved(c);
}

/** Handle primary selection request */
void setpsel(struct wl_listener *listener, void *data) {

  struct wlr_seat_request_set_primary_selection_event *event = data;
  wlr_seat_set_primary_selection(seat, event->source, event->serial);
}

/** Handle clipboard selection request */
void setsel(struct wl_listener *listener, void *data) {

  struct wlr_seat_request_set_selection_event *event = data;
  wlr_seat_set_selection(seat, event->source, event->serial);
}

/** Spawn a subprocess (keybind action) */
void spawn(const Arg *arg) {
  /* Defensive guard: never dereference a missing/empty argv. */
  if (!arg || !arg->v || !((char **)arg->v)[0])
    return;
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "Zurin: spawn: fork failed: %s\n", strerror(errno));
    return;
  }
  if (pid == 0) {
    dup2(STDERR_FILENO, STDOUT_FILENO);
    setsid();
    execvp(((char **)arg->v)[0], (char **)arg->v);
    die("dwl: execvp %s failed:", ((char **)arg->v)[0]);
  }
}

/** Handle drag-and-drop start */
void startdrag(struct wl_listener *listener, void *data) {
  struct wlr_drag *drag = data;
  if (!drag->icon)
    return;

  drag->icon->data = &wlr_scene_drag_icon_create(drag_icon, drag->icon)->node;
  LISTEN_STATIC(&drag->icon->events.destroy, destroydragicon);
}

/** Move focused window to a specific tag (keybind action) */
void tag(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (!sel || (arg->ui & TAGMASK) == 0)
    return;

  dwindle_remove_window(sel);
  sel->tags = arg->ui & TAGMASK;
  if (!sel->isfloating)
    dwindle_add_window(sel);

  focusclient(focustop(selmon), 1);
  arrange(selmon);
  printstatus();
  ipc_emit_client_moved(sel);
}

/** Send focused window to another monitor (keybind action) */
void tagmon(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (sel)
    setmon(sel, dirtomon(arg->i), 0);
}

/** Toggle floating state of focused window (keybind action) */
void togglefloating(const Arg *arg) {
  Client *sel = focustop(selmon);

  if (sel && !sel->isfullscreen) {
    int was_floating = sel->isfloating;
    if (!was_floating) {
      dwindle_remove_window(sel);
    }
    if (was_floating && sel->pip) {
      /* Explicitly un-floating a PiP drops its special behaviour. */
      sel->pip = 0;
      sel->sticky = 0;
    }
    setfloating(sel, !sel->isfloating);
    if (was_floating) {
      dwindle_add_window(sel);
      arrange(selmon);
    }
  }
}

/** Toggle fullscreen state of focused window (keybind action) */
void togglefullscreen(const Arg *arg) {
  Client *sel = focustop(selmon);
  if (sel)
    setfullscreen(sel, !sel->isfullscreen);
}

/** Toggle tag on focused window (keybind action) */
void toggletag(const Arg *arg) {
  uint32_t newtags;
  Client *sel = focustop(selmon);
  if (!sel || !(newtags = sel->tags ^ (arg->ui & TAGMASK)))
    return;

  dwindle_remove_window(sel);
  sel->tags = newtags;
  if (!sel->isfloating)
    dwindle_add_window(sel);

  focusclient(focustop(selmon), 1);
  arrange(selmon);
  printstatus();
}

/** Toggle viewing a tag (keybind action) */
void toggleview(const Arg *arg) {
  uint32_t newtagset;
  if (!(newtagset =
            selmon ? selmon->tagset[selmon->seltags] ^ (arg->ui & TAGMASK) : 0))
    return;

  selmon->tagset[selmon->seltags] = newtagset;
  focusclient(focustop(selmon), 1);
  arrange(selmon);
  printstatus();
  ipc_emit_workspace(selmon);
}

/** Handle session unlock */
void unlocksession(struct wl_listener *listener, void *data) {
  SessionLock *lock = wl_container_of(listener, lock, unlock);
  destroylock(lock, 1);
}

/** Handle XDG surface unmap - remove from scene and lists */
void unmapnotify(struct wl_listener *listener, void *data) {

  Client *c = wl_container_of(listener, c, unmap);
  if (c == grabc) {
    cursor_mode = CurNormal;
    grabc = NULL;
  }

  if (client_is_unmanaged(c)) {
    if (c == exclusive_focus) {
      exclusive_focus = NULL;
      focusclient(focustop(selmon), 1);
    }
  } else {

    dwindle_remove_window(c);
    wl_list_remove(&c->link);
    setmon(c, NULL, 0);
    wl_list_remove(&c->flink);
  }

  wlr_scene_node_destroy(&c->scene->node);
  c->scene = NULL;
  printstatus();
  motionnotify(0, NULL, 0, 0, 0, 0);
}

/** Handle client title change */
void updatetitle(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, set_title);
  if (c == focustop(c->mon))
    printstatus();
  ipc_emit_client("client_title", c);
}

/** Handle urgency hint from client */
void urgent(struct wl_listener *listener, void *data) {
  struct wlr_xdg_activation_v1_request_activate_event *event = data;
  Client *c = NULL;
  toplevel_from_wlr_surface(event->surface, &c, NULL);
  if (!c || c == focustop(selmon))
    return;

  c->isurgent = 1;
  printstatus();
  ipc_emit_client("client_urgent", c);

  if (client_surface(c)->mapped)
    client_set_border_color(c, cfg.urgentcolor);
}

/** Switch to a workspace/tag (keybind action) */
void view(const Arg *arg) {
  if (!selmon || (arg->ui & TAGMASK) == selmon->tagset[selmon->seltags])
    return;
  selmon->seltags ^= 1;
  if (arg->ui & TAGMASK)
    selmon->tagset[selmon->seltags] = arg->ui & TAGMASK;
  focusclient(focustop(selmon), 1);
  arrange(selmon);
  printstatus();
  ipc_emit_workspace(selmon);
}

void view_next(const Arg *arg) {
  if (!selmon) return;
  uint32_t cur = selmon->tagset[selmon->seltags];
  unsigned int cur_idx = TAGCOUNT;
  for (unsigned int i = 0; i < TAGCOUNT; i++) {
    if (cur & (1u << i)) { cur_idx = i; break; }
  }
  if (cur_idx >= TAGCOUNT) {
    view(&(Arg){.ui = 1u << 0});
    return;
  }
  unsigned int next_idx = (cur_idx + 1) % TAGCOUNT;
  view(&(Arg){.ui = 1u << next_idx});
}

void view_prev(const Arg *arg) {
  if (!selmon) return;
  uint32_t cur = selmon->tagset[selmon->seltags];
  unsigned int cur_idx = TAGCOUNT;
  for (unsigned int i = 0; i < TAGCOUNT; i++) {
    if (cur & (1u << i)) { cur_idx = i; break; }
  }
  if (cur_idx >= TAGCOUNT) {
    view(&(Arg){.ui = 1u << (TAGCOUNT - 1)});
    return;
  }
  unsigned int prev_idx = (cur_idx + TAGCOUNT - 1) % TAGCOUNT;
  view(&(Arg){.ui = 1u << prev_idx});
}

/** Find node (client/layer surface) at screen coordinates */
void xytonode(double x, double y, struct wlr_surface **psurface, Client **pc,
              LayerSurface **pl, double *nx, double *ny) {
  struct wlr_scene_node *node, *pnode;
  struct wlr_surface *surface = NULL;
  Client *c = NULL;
  LayerSurface *l = NULL;
  int layer;

  for (layer = NUM_LAYERS - 1; !surface && layer >= 0; layer--) {
    if (!(node = wlr_scene_node_at(&layers[layer]->node, x, y, nx, ny)))
      continue;

    if (node->type == WLR_SCENE_NODE_BUFFER)
      surface =
          wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node))
              ->surface;

    for (pnode = node; pnode && !c; pnode = &pnode->parent->node)
      c = pnode->data;
    if (c && c->type == LayerShell) {
      c = NULL;
      l = pnode->data;
    }
  }

  if (psurface)
    *psurface = surface;
  if (pc)
    *pc = c;
  if (pl)
    *pl = l;
}

/** Zoom/swap focused window to master position (keybind action) */
void zoom(const Arg *arg) {
  Client *c, *sel = focustop(selmon);

  if (!sel || !selmon || !selmon->lt[selmon->sellt]->arrange || sel->isfloating)
    return;

  wl_list_for_each(c, &clients, link) {
    if (VISIBLEON(c, selmon) && !c->isfloating) {
      if (c != sel)
        break;
      sel = NULL;
    }
  }

  if (&c->link == &clients)
    return;

  if (!sel)
    sel = c;
  wl_list_remove(&sel->link);
  wl_list_insert(&clients, &sel->link);

  focusclient(sel, 1);
  arrange(selmon);
}

#ifdef XWAYLAND
void dissociatex11(struct wl_listener *listener, void *data);
void sethints(struct wl_listener *listener, void *data);

/** First event code assigned to the X Shape extension (-1 = not queried). */
static int x11_shape_event_base = -1;

static void x11_init_shape(xcb_connection_t *conn) {
  if (x11_shape_event_base >= 0)
    return;

  const xcb_query_extension_reply_t *ext =
      xcb_get_extension_data(conn, &xcb_shape_id);
  x11_shape_event_base = ext && ext->present ? ext->first_event : -1;
}

/** Read one X Shape region (bounding or input) into a pixman region. */
static int x11_read_shape_region(xcb_connection_t *conn, xcb_window_t window,
                                 xcb_shape_kind_t kind,
                                 pixman_region32_t *region) {
  pixman_region32_init(region);

  xcb_shape_get_rectangles_reply_t *reply = xcb_shape_get_rectangles_reply(
      conn, xcb_shape_get_rectangles(conn, window, kind), NULL);
  if (!reply)
    return 0;

  int count = xcb_shape_get_rectangles_rectangles_length(reply);
  xcb_rectangle_t *rects = xcb_shape_get_rectangles_rectangles(reply);
  for (int i = 0; i < count; i++)
    pixman_region32_union_rect(region, region, rects[i].x, rects[i].y,
                               rects[i].width, rects[i].height);
  free(reply);
  return 1;
}

/**
 * @brief Restrict X11 input to the visible (bounding) shape.
 *
 * XWayland surfaces default to accepting input over their whole rectangle.
 * Transparent docks/popups rely on X Shape to define the visible area; use the
 * intersection of the bounding and input shapes so clicks in transparent areas
 * reach the window below.
 */
void x11_update_input_region(Client *c) {
  if (!xwayland || !client_is_x11(c) || !c->surface.xwayland->surface)
    return;

  xcb_connection_t *conn = wlr_xwayland_get_xwm_connection(xwayland);
  if (!conn)
    return;

  pixman_region32_t bounding, input;
  int have_bounding = x11_read_shape_region(
      conn, c->surface.xwayland->window_id, XCB_SHAPE_SK_BOUNDING, &bounding);
  int have_input = x11_read_shape_region(
      conn, c->surface.xwayland->window_id, XCB_SHAPE_SK_INPUT, &input);
  if (!have_bounding || !have_input) {
    if (have_bounding)
      pixman_region32_fini(&bounding);
    if (have_input)
      pixman_region32_fini(&input);
    return;
  }

  pixman_region32_intersect(&input, &input, &bounding);

  /* Keep the committed state in sync too: wlroots rebuilds input_region from
   * current.input on every surface commit, which would otherwise undo this. */
  struct wlr_surface *surface = c->surface.xwayland->surface;
  pixman_region32_copy(&surface->current.input, &input);
  pixman_region32_copy(&surface->input_region, &input);

  pixman_region32_fini(&input);
  pixman_region32_fini(&bounding);
}

/** Ask the X server to deliver ShapeNotify events for this window. */
void x11_select_shape_events(Client *c) {
  if (!xwayland)
    return;
  xcb_connection_t *conn = wlr_xwayland_get_xwm_connection(xwayland);
  if (!conn)
    return;
  x11_init_shape(conn);
  if (x11_shape_event_base >= 0)
    xcb_shape_select_input(conn, c->surface.xwayland->window_id, 1);
}

/** Handle ShapeNotify events on the XWM connection. */
bool x11_user_event_handler(struct wlr_xwayland *wlr_xwayland,
                            xcb_generic_event_t *event) {
  if (x11_shape_event_base < 0 ||
      (event->response_type & ~0x80) != x11_shape_event_base)
    return false;

  xcb_shape_notify_event_t *ev = (xcb_shape_notify_event_t *)event;
  Client *c;
  wl_list_for_each(c, &clients, link) {
    if (client_is_x11(c) &&
        c->surface.xwayland->window_id == ev->affected_window) {
      x11_update_input_region(c);
      break;
    }
  }
  return true;
}

void activatex11(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, activate);

  if (!client_is_unmanaged(c))
    wlr_xwayland_surface_activate(c->surface.xwayland, 1);
}

void associatex11(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, associate);

  LISTEN(&client_surface(c)->events.map, &c->map, mapnotify);
  LISTEN(&client_surface(c)->events.unmap, &c->unmap, unmapnotify);
}

void configurex11(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, configure);
  struct wlr_xwayland_surface_configure_event *event = data;

  /* Block configure requests for fullscreen clients (fixes Wine) */
  if (c->isfullscreen) {
    wlr_xwayland_surface_configure(c->surface.xwayland, c->geom.x, c->geom.y,
                                   c->geom.width, c->geom.height);
    return;
  }

  if (!client_surface(c) || !client_surface(c)->mapped) {
    wlr_xwayland_surface_configure(c->surface.xwayland, event->x, event->y,
                                   event->width, event->height);
    return;
  }
  if (client_is_unmanaged(c)) {
    wlr_scene_node_set_position(&c->scene->node, event->x, event->y);
    wlr_xwayland_surface_configure(c->surface.xwayland, event->x, event->y,
                                   event->width, event->height);
    return;
  }
  if ((c->isfloating && c != grabc) || !c->mon->lt[c->mon->sellt]->arrange) {
    resize(c,
           (struct wlr_box){.x = event->x - c->bw,
                            .y = event->y - c->bw,
                            .width = event->width + c->bw * 2,
                            .height = event->height + c->bw * 2},
           0);
  } else {
    arrange(c->mon);
  }
}

void createnotifyx11(struct wl_listener *listener, void *data) {
  struct wlr_xwayland_surface *xsurface = data;
  Client *c;

  c = xsurface->data = ecalloc(1, sizeof(*c));
  c->surface.xwayland = xsurface;
  c->type = X11;
  c->bw = client_is_unmanaged(c) ? 0 : cfg.borderpx;

  LISTEN(&xsurface->events.associate, &c->associate, associatex11);
  LISTEN(&xsurface->events.destroy, &c->destroy, destroynotify);
  LISTEN(&xsurface->events.dissociate, &c->dissociate, dissociatex11);
  LISTEN(&xsurface->events.request_activate, &c->activate, activatex11);
  LISTEN(&xsurface->events.request_configure, &c->configure, configurex11);
  LISTEN(&xsurface->events.request_fullscreen, &c->fullscreen,
         fullscreennotify);
  LISTEN(&xsurface->events.set_hints, &c->set_hints, sethints);
  LISTEN(&xsurface->events.set_title, &c->set_title, updatetitle);

  x11_select_shape_events(c);
}

void dissociatex11(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, dissociate);
  wl_list_remove(&c->map.link);
  wl_list_remove(&c->unmap.link);
}

void sethints(struct wl_listener *listener, void *data) {
  Client *c = wl_container_of(listener, c, set_hints);
  struct wlr_surface *surface = client_surface(c);
  if (c == focustop(selmon) || !c->surface.xwayland->hints)
    return;

  c->isurgent = xcb_icccm_wm_hints_get_urgency(c->surface.xwayland->hints);
  printstatus();

  if (c->isurgent && surface && surface->mapped)
    client_set_border_color(c, cfg.urgentcolor);
}

void xwaylandready(struct wl_listener *listener, void *data) {
  struct wlr_xcursor *xcursor;

  wlr_xwayland_set_seat(xwayland, seat);

  if ((xcursor = wlr_xcursor_manager_get_xcursor(cursor_mgr, "default", 1)))
    wlr_xwayland_set_cursor(
        xwayland, xcursor->images[0]->buffer, xcursor->images[0]->width * 4,
        xcursor->images[0]->width, xcursor->images[0]->height,
        xcursor->images[0]->hotspot_x, xcursor->images[0]->hotspot_y);
}
#endif
