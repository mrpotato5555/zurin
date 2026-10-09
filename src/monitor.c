/**
 * @file monitor.c
 * @brief Physical output/display management
 *
 * Handles monitor creation, destruction, and configuration:
 * - Monitor hotplug (createmon, cleanupmon)
 * - Rendering (rendermon)
 * - Output layout and configuration (updatemons, outputmgr*)
 */

#include "zurin.h"
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

/** Handle session active/inactive (resume from suspend) */
void sessionactive(struct wl_listener *listener, void *data) {
  (void)data;
  if (!session || !session->active)
    return;

  Monitor *m;
  Client *c;

  wl_list_for_each(m, &mons, link) {
    if (!m->wlr_output->enabled)
      continue;

    struct wlr_output_state state;
    wlr_output_state_init(&state);

    const MonitorConfig *mc = NULL;
    for (size_t i = 0; i < cfg.monitor_count; i++) {
      if (strcmp(m->wlr_output->name, cfg.monitors[i].name) == 0) {
        mc = &cfg.monitors[i];
        break;
      }
    }

    wlr_output_state_set_enabled(&state, 1);
    if (mc) {
      wlr_output_state_set_custom_mode(&state, mc->width, mc->height,
                                       mc->refresh_rate * 1000);
      wlr_output_state_set_scale(&state, mc->scale);
    } else {
      struct wlr_output_mode *pref = wlr_output_preferred_mode(m->wlr_output);
      if (pref)
        wlr_output_state_set_mode(&state, pref);
      wlr_output_state_set_scale(&state, m->wlr_output->scale);
    }

    wlr_output_commit_state(m->wlr_output, &state);
    wlr_output_state_finish(&state);
  }

  wl_list_for_each(c, &clients, link) {
    if (c->mon && VISIBLEON(c, c->mon))
      client_set_suspended(c, 0);
  }

  updatemons(NULL, NULL);
  wlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);
}

/** Clean up and destroy a monitor */
void cleanupmon(struct wl_listener *listener, void *data) {
  Monitor *m = wl_container_of(listener, m, destroy);
  LayerSurface *l, *tmp;
  size_t i;

  for (i = 0; i < LENGTH(m->layers); i++) {
    wl_list_for_each_safe(l, tmp, &m->layers[i], link)
        wlr_layer_surface_v1_destroy(l->layer_surface);
  }

  wl_list_remove(&m->destroy.link);
  wl_list_remove(&m->frame.link);
  wl_list_remove(&m->link);
  wl_list_remove(&m->request_state.link);
  if (m->lock_surface)
    destroylocksurface(&m->destroy_lock_surface, NULL);
  m->wlr_output->data = NULL;
  wlr_output_layout_remove(output_layout, m->wlr_output);
  wlr_scene_output_destroy(m->scene_output);

  closemon(m);
  wlr_scene_node_destroy(&m->fullscreen_bg->node);
  dwindle_free_monitor(m);
  ipc_emit_monitor("monitor_removed", m);
  free(m);
}

/** Handle monitor disconnection - migrate clients to another monitor */
void closemon(Monitor *m) {

  Client *c;
  int i = 0, nmons = wl_list_length(&mons);
  if (!nmons) {
    selmon = NULL;
  } else if (m == selmon) {
    do
      selmon = wl_container_of(mons.next, selmon, link);
    while (!selmon->wlr_output->enabled && i++ < nmons);

    if (!selmon->wlr_output->enabled)
      selmon = NULL;
  }

  wl_list_for_each(c, &clients, link) {
    if (c->mon == m) {
      if (c->isfloating && selmon) {
        int rel_x = c->geom.x - m->m.x;
        int rel_y = c->geom.y - m->m.y;
        float rel_w = m->m.width > 0 ? (float)c->geom.width / m->m.width : 0.5f;
        float rel_h = m->m.height > 0 ? (float)c->geom.height / m->m.height : 0.5f;
        int new_x = selmon->m.x + (int)(rel_x * (float)selmon->m.width / (float)m->m.width);
        int new_y = selmon->m.y + (int)(rel_y * (float)selmon->m.height / (float)m->m.height);
        int new_w = (int)(rel_w * selmon->m.width);
        int new_h = (int)(rel_h * selmon->m.height);
        resize(c,
               (struct wlr_box){.x = new_x, .y = new_y,
                                .width = MAX(100, new_w),
                                .height = MAX(100, new_h)},
               0);
      }
      setmon(c, selmon, c->tags);
    }
  }
  focusclient(focustop(selmon), 1);
  printstatus();
}

/** Handle new monitor connection - create and configure */
void createmon(struct wl_listener *listener, void *data) {

  struct wlr_output *wlr_output = data;
  const MonitorRule *r;
  const MonitorConfig *mc = NULL;
  size_t i;
  struct wlr_output_state state;
  Monitor *m;

  if (!wlr_output_init_render(wlr_output, alloc, drw))
    return;

  m = wlr_output->data = ecalloc(1, sizeof(*m));
  m->wlr_output = wlr_output;

  for (i = 0; i < LENGTH(m->layers); i++)
    wl_list_init(&m->layers[i]);

  wlr_output_state_init(&state);

  m->tagset[0] = m->tagset[1] = 1;

  /* Look for matching config in cfg.monitors first */
  for (i = 0; i < cfg.monitor_count; i++) {
    if (strcmp(wlr_output->name, cfg.monitors[i].name) == 0) {
      mc = &cfg.monitors[i];
      break;
    }
  }

  /* Auto-assign next available workspace to new monitors */
  if (!wl_list_empty(&mons)) {
    uint32_t used_tags = 0;
    Monitor *existing;
    wl_list_for_each(existing, &mons, link) {
      used_tags |= existing->tagset[existing->seltags];
    }
    /* Find first unused tag */
    for (i = 0; i < TAGCOUNT; i++) {
      if (!(used_tags & (1u << i))) {
        m->tagset[0] = m->tagset[1] = (1u << i);
        break;
      }
    }
  }

  if (mc && mc->enabled) {
    m->m.x = mc->x;
    m->m.y = mc->y;
    m->lt[0] = &cfg.layouts[0];
    m->lt[1] = &cfg.layouts[cfg.layouts_count > 1];
    snprintf(m->ltsymbol, sizeof(m->ltsymbol), "%s", m->lt[m->sellt]->symbol);
    wlr_output_state_set_scale(&state, mc->scale);
    wlr_output_state_set_custom_mode(&state, mc->width, mc->height, mc->refresh_rate * 1000);
  } else {
    for (r = cfg.monrules; r < (cfg.monrules + cfg.monrules_count); r++) {
      if (!r->name || strstr(wlr_output->name, r->name)) {
        m->m.x = r->x;
        m->m.y = r->y;
        m->lt[0] = r->lt;
        m->lt[1] =
            &cfg.layouts[cfg.layouts_count > 1 && r->lt != &cfg.layouts[1]];
        snprintf(m->ltsymbol, sizeof(m->ltsymbol), "%s", m->lt[m->sellt]->symbol);
        wlr_output_state_set_scale(&state, r->scale);
        wlr_output_state_set_transform(&state, r->rr);
        break;
      }
    }
  }

  if (!mc || !mc->enabled)
    wlr_output_state_set_mode(&state, wlr_output_preferred_mode(wlr_output));

  LISTEN(&wlr_output->events.frame, &m->frame, rendermon);
  LISTEN(&wlr_output->events.destroy, &m->destroy, cleanupmon);
  LISTEN(&wlr_output->events.request_state, &m->request_state, requestmonstate);

  wlr_output_state_set_enabled(&state, 1);
  wlr_output_commit_state(wlr_output, &state);
  wlr_output_state_finish(&state);

  wl_list_insert(&mons, &m->link);
  printstatus();

  m->fullscreen_bg =
      wlr_scene_rect_create(layers[LyrFS], 0, 0, cfg.fullscreen_bg);
  wlr_scene_node_set_enabled(&m->fullscreen_bg->node, 0);

  m->scene_output = wlr_scene_output_create(scene, wlr_output);
  if (m->m.x == -1 && m->m.y == -1)
    wlr_output_layout_add_auto(output_layout, wlr_output);
  else
    wlr_output_layout_add(output_layout, wlr_output, m->m.x, m->m.y);

  /* Place the scene output at the layout position immediately. updatemons()
   * normally does this but never runs at startup — without it, content on
   * monitors at non-zero layout coordinates is rendered outside every
   * output viewport. Resolve the real box first so auto-placed outputs
   * (m->m == -1,-1) get their computed position, not the sentinel. */
  struct wlr_box box;
  wlr_output_layout_get_box(output_layout, wlr_output, &box);
  m->m = box;
  wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);

  ipc_emit_monitor("monitor_added", m);
}

Monitor *dirtomon(enum wlr_direction dir) {
  struct wlr_output *next;
  if (!wlr_output_layout_get(output_layout, selmon->wlr_output))
    return selmon;
  if ((next = wlr_output_layout_adjacent_output(
           output_layout, dir, selmon->wlr_output, selmon->m.x, selmon->m.y)))
    return next->data;
  if ((next = wlr_output_layout_farthest_output(
           output_layout, dir ^ (WLR_DIRECTION_LEFT | WLR_DIRECTION_RIGHT),
           selmon->wlr_output, selmon->m.x, selmon->m.y)))
    return next->data;
  return selmon;
}

/** Handle GPU reset - recreate renderer and allocator */
void gpureset(struct wl_listener *listener, void *data) {
  struct wlr_renderer *old_drw = drw;
  struct wlr_allocator *old_alloc = alloc;
  struct Monitor *m;
  if (!(drw = wlr_renderer_autocreate(backend)))
    die("couldn't recreate renderer");

  if (!(alloc = wlr_allocator_autocreate(backend, drw)))
    die("couldn't recreate allocator");

  wl_list_remove(&listener->link);
  wl_signal_add(&drw->events.lost, listener);

  wlr_compositor_set_renderer(compositor, drw);

  wl_list_for_each(m, &mons, link) {
    wlr_output_init_render(m->wlr_output, alloc, drw);

    wlr_scene_output_destroy(m->scene_output);
    m->scene_output = wlr_scene_output_create(scene, m->wlr_output);
    wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);
  }

  wlr_allocator_destroy(old_alloc);
  wlr_renderer_destroy(old_drw);
}

/** Handle output manager apply request */
void outputmgrapply(struct wl_listener *listener, void *data) {
  struct wlr_output_configuration_v1 *config = data;
  outputmgrapplyortest(config, 0);
}

/** Apply or test output configuration */
void outputmgrapplyortest(struct wlr_output_configuration_v1 *config,
                          int test) {

  struct wlr_output_configuration_head_v1 *config_head;
  int ok = 1;

  wl_list_for_each(config_head, &config->heads, link) {
    struct wlr_output *wlr_output = config_head->state.output;
    Monitor *m = wlr_output->data;
    struct wlr_output_state state;

    m->asleep = 0;

    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, config_head->state.enabled);
    if (!config_head->state.enabled)
      goto apply_or_test;

    if (config_head->state.mode)
      wlr_output_state_set_mode(&state, config_head->state.mode);
    else
      wlr_output_state_set_custom_mode(&state,
                                       config_head->state.custom_mode.width,
                                       config_head->state.custom_mode.height,
                                       config_head->state.custom_mode.refresh);

    wlr_output_state_set_transform(&state, config_head->state.transform);
    wlr_output_state_set_scale(&state, config_head->state.scale);
    wlr_output_state_set_adaptive_sync_enabled(
        &state, config_head->state.adaptive_sync_enabled);

  apply_or_test:
    ok &= test ? wlr_output_test_state(wlr_output, &state)
               : wlr_output_commit_state(wlr_output, &state);

    if (!test && wlr_output->enabled &&
        (m->m.x != config_head->state.x || m->m.y != config_head->state.y))
      wlr_output_layout_add(output_layout, wlr_output, config_head->state.x,
                            config_head->state.y);

    wlr_output_state_finish(&state);
  }

  if (ok)
    wlr_output_configuration_v1_send_succeeded(config);
  else
    wlr_output_configuration_v1_send_failed(config);
  wlr_output_configuration_v1_destroy(config);

  updatemons(NULL, NULL);
}

/** Handle output manager test request */
void outputmgrtest(struct wl_listener *listener, void *data) {
  struct wlr_output_configuration_v1 *config = data;
  outputmgrapplyortest(config, 1);
}

/** Handle output power mode change (DPMS) */
void powermgrsetmode(struct wl_listener *listener, void *data) {
  struct wlr_output_power_v1_set_mode_event *event = data;
  struct wlr_output_state state;
  Monitor *m = event->output->data;

  if (!m)
    return;

  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, event->mode);

  if (event->mode) {
    const MonitorConfig *mc = NULL;
    for (size_t i = 0; i < cfg.monitor_count; i++) {
      if (strcmp(m->wlr_output->name, cfg.monitors[i].name) == 0) {
        mc = &cfg.monitors[i];
        break;
      }
    }
    if (mc) {
      wlr_output_state_set_custom_mode(&state, mc->width, mc->height,
                                       mc->refresh_rate * 1000);
      wlr_output_state_set_scale(&state, mc->scale);
    } else {
      struct wlr_output_mode *pref = wlr_output_preferred_mode(m->wlr_output);
      if (pref)
        wlr_output_state_set_mode(&state, pref);
      wlr_output_state_set_scale(&state, m->wlr_output->scale);
    }
  }

  wlr_output_commit_state(m->wlr_output, &state);
  wlr_output_state_finish(&state);

  m->asleep = !event->mode;
  updatemons(NULL, NULL);
}

/** Render a frame on a monitor */
void rendermon(struct wl_listener *listener, void *data) {

  Monitor *m = wl_container_of(listener, m, frame);
  Client *c;
  struct timespec now;

  wl_list_for_each(c, &clients, link) {
    if (c->resize && !c->isfloating && client_is_rendered_on_mon(c, m) &&
        !client_is_stopped(c))
      goto skip;
  }

  /* wlroots rewrites scene buffer opacity on every surface commit (root,
   * subsurfaces, popups); restore ours before the frame is committed. */
  clients_reapply_opacity_on(m);

  if (!wlr_scene_output_commit(m->scene_output, NULL))
    wlr_log(WLR_ERROR, "Failed to commit frame for output %s",
            m->wlr_output->name);

skip:

  clock_gettime(CLOCK_MONOTONIC, &now);
  wlr_scene_output_send_frame_done(m->scene_output, &now);
}

/** Handle output state change request */
void requestmonstate(struct wl_listener *listener, void *data) {
  struct wlr_output_event_request_state *event = data;
  wlr_output_commit_state(event->output, event->state);
  updatemons(NULL, NULL);
}

/** Update all monitors after configuration change */
void updatemons(struct wl_listener *listener, void *data) {

  struct wlr_output_configuration_v1 *config =
      wlr_output_configuration_v1_create();
  Client *c;
  struct wlr_output_configuration_head_v1 *config_head;
  Monitor *m;

  wl_list_for_each(m, &mons, link) {
    if (m->wlr_output->enabled || m->asleep)
      continue;
    config_head =
        wlr_output_configuration_head_v1_create(config, m->wlr_output);
    config_head->state.enabled = 0;

    wlr_output_layout_remove(output_layout, m->wlr_output);
    closemon(m);
    m->m = m->w = (struct wlr_box){0};
  }

  wl_list_for_each(m, &mons, link) {
    if (m->wlr_output->enabled &&
        !wlr_output_layout_get(output_layout, m->wlr_output))
      wlr_output_layout_add_auto(output_layout, m->wlr_output);
  }

  wlr_output_layout_get_box(output_layout, NULL, &sgeom);

  wlr_scene_node_set_position(&root_bg->node, sgeom.x, sgeom.y);
  wlr_scene_rect_set_size(root_bg, sgeom.width, sgeom.height);

  wlr_scene_node_set_position(&locked_bg->node, sgeom.x, sgeom.y);
  wlr_scene_rect_set_size(locked_bg, sgeom.width, sgeom.height);

  wl_list_for_each(m, &mons, link) {
    if (!m->wlr_output->enabled)
      continue;
    config_head =
        wlr_output_configuration_head_v1_create(config, m->wlr_output);

    wlr_output_layout_get_box(output_layout, m->wlr_output, &m->m);
    m->w = m->m;
    wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);

    wlr_scene_node_set_position(&m->fullscreen_bg->node, m->m.x, m->m.y);
    wlr_scene_rect_set_size(m->fullscreen_bg, m->m.width, m->m.height);

    if (m->lock_surface) {
      struct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;
      wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
      wlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width,
                                            m->m.height);
    }

    arrangelayers(m);

    arrange(m);

    if ((c = focustop(m)) && c->isfullscreen)
      resize(c, m->m, 0);

    config_head->state.x = m->m.x;
    config_head->state.y = m->m.y;

    if (!selmon) {
      selmon = m;
    }
  }

  if (selmon && selmon->wlr_output->enabled) {
    wl_list_for_each(c, &clients, link) {
      if (!c->mon && client_surface(c)->mapped)
        setmon(c, selmon, c->tags);
    }
    focusclient(focustop(selmon), 1);
    if (selmon->lock_surface) {
      client_notify_enter(selmon->lock_surface->surface,
                          wlr_seat_get_keyboard(seat));
      client_activate_surface(selmon->lock_surface->surface, 1);
    }
  }

  wlr_cursor_move(cursor, NULL, 0, 0);

  wlr_output_manager_v1_set_configuration(output_mgr, config);
}

Monitor *xytomon(double x, double y) {
  struct wlr_output *o = wlr_output_layout_output_at(output_layout, x, y);
  return o ? o->data : NULL;
}
