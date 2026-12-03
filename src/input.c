/**
 * @file input.c
 * @brief Input device handling (keyboard, mouse, touch)
 *
 * Manages all input devices and their events:
 * - Keyboard handling (keypress, modifiers, key repeat)
 * - Pointer handling (motion, buttons, scroll)
 * - Cursor management (constraints, shapes)
 * - Keybind matching and execution
 */

#include "zurin.h"
#include "screenshot.h"

/** Handle mouse scroll wheel events */
void axisnotify(struct wl_listener *listener, void *data) {

  struct wlr_pointer_axis_event *event = data;
  wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

  wlr_seat_pointer_notify_axis(seat, event->time_msec, event->orientation,
                               event->delta, event->delta_discrete,
                               event->source, event->relative_direction);
}

/** Handle mouse button press/release events */
void buttonpress(struct wl_listener *listener, void *data) {
  struct wlr_pointer_button_event *event = data;
  struct wlr_keyboard *keyboard;
  uint32_t mods;
  Client *c;
  const Button *b;

  wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

  switch (event->state) {
  case WL_POINTER_BUTTON_STATE_PRESSED:
    cursor_mode = CurPressed;
    selmon = xytomon(cursor->x, cursor->y);
    if (locked)
      break;

    if (screenshot_pick_active()) {
      /* Modal selection: button events are consumed, not forwarded to
       * clients (a forwarded press would click whatever is underneath). */
      screenshot_button_press(event->time_msec);
      return;
    }

    if (portal_pick_active()) {
      xytonode(cursor->x, cursor->y, NULL, &c, NULL, NULL, NULL);
      portal_pick_click(c);
      return;
    }

    xytonode(cursor->x, cursor->y, NULL, &c, NULL, NULL, NULL);
    if (c && (!client_is_unmanaged(c) || client_wants_focus(c)))
      focusclient(c, 1);

    keyboard = wlr_seat_get_keyboard(seat);
    mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
    for (b = cfg.buttons; b < (cfg.buttons + cfg.buttons_count); b++) {
      if (CLEANMASK(mods) == CLEANMASK(b->mod) && event->button == b->button &&
          b->func) {
        b->func(&b->arg);
        return;
      }
    }
    break;
  case WL_POINTER_BUTTON_STATE_RELEASED:

    if (screenshot_pick_active()) {
      /* Same as press: consume, and drop the CurPressed state the press
       * set (no button remains held once the selection is over). */
      screenshot_button_release(event->time_msec);
      if (!screenshot_pick_active())
        cursor_mode = CurNormal;
      return;
    }

    if (!locked && cursor_mode != CurNormal && cursor_mode != CurPressed) {
      wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");
      cursor_mode = CurNormal;

      selmon = xytomon(cursor->x, cursor->y);
      setmon(grabc, selmon, 0);

      if (grab_was_tiled) {
        setfloating(grabc, 0);
        dwindle_add_window(grabc);
        arrange(grabc->mon);
        grab_was_tiled = 0;
      }

      /* Picture-in-Picture windows snap back to the nearest corner. */
      if (grabc->pip)
        pip_snap_to_corner(grabc);

      grabc = NULL;
      return;
    }
    cursor_mode = CurNormal;
    break;
  }

  wlr_seat_pointer_notify_button(seat, event->time_msec, event->button,
                                 event->state);
}

/** Configure a touch device */
void createtouch(struct wlr_touch *touch) {
  wlr_cursor_attach_input_device(cursor, &touch->base);
}

/** Add a keyboard to the keyboard group */
void createkeyboard(struct wlr_keyboard *keyboard) {

  wlr_keyboard_set_keymap(keyboard, kb_group->wlr_group->keyboard.keymap);

  wlr_keyboard_group_add_keyboard(kb_group->wlr_group, keyboard);
}

/** Create and configure the keyboard group with XKB keymap */
KeyboardGroup *createkeyboardgroup(void) {
  KeyboardGroup *group = ecalloc(1, sizeof(*group));
  struct xkb_context *context;
  struct xkb_keymap *keymap;

  group->wlr_group = wlr_keyboard_group_create();
  group->wlr_group->data = group;

  context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!(keymap = xkb_keymap_new_from_names(context, &cfg.xkb_rules,
                                           XKB_KEYMAP_COMPILE_NO_FLAGS)))
    die("failed to compile keymap");

  wlr_keyboard_set_keymap(&group->wlr_group->keyboard, keymap);
  xkb_keymap_unref(keymap);
  xkb_context_unref(context);

  wlr_keyboard_set_repeat_info(&group->wlr_group->keyboard, cfg.repeat_rate,
                               cfg.repeat_delay);

  LISTEN(&group->wlr_group->keyboard.events.key, &group->key, keypress);
  LISTEN(&group->wlr_group->keyboard.events.modifiers, &group->modifiers,
         keypressmod);

  group->key_repeat_source =
      wl_event_loop_add_timer(wl_display_get_event_loop(dpy), keyrepeat, group);

  wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
  return group;
}

struct GestureDevice {
  struct wl_listener swipe_begin;
  struct wl_listener swipe_update;
  struct wl_listener swipe_end;
  struct wl_listener pinch_begin;
  struct wl_listener pinch_update;
  struct wl_listener pinch_end;
  struct wl_listener destroy;
};

static void gesture_device_destroy(struct wl_listener *listener, void *data) {
  struct GestureDevice *gd = wl_container_of(listener, gd, destroy);
  wl_list_remove(&gd->swipe_begin.link);
  wl_list_remove(&gd->swipe_update.link);
  wl_list_remove(&gd->swipe_end.link);
  wl_list_remove(&gd->pinch_begin.link);
  wl_list_remove(&gd->pinch_update.link);
  wl_list_remove(&gd->pinch_end.link);
  wl_list_remove(&gd->destroy.link);
  free(gd);
}

/* ========================================================================== */
/*                        LIBINPUT DEVICE TRACKING                            */
/* ========================================================================== */

/** Tracked libinput devices so config reloads can reapply settings live. */
struct InputDevice {
  struct libinput_device *handle;
  struct wl_list link;
  struct wl_listener destroy;
};

static struct wl_list input_devices = {.next = &input_devices,
                                       .prev = &input_devices};

static void input_device_destroy(struct wl_listener *listener, void *data) {
  struct InputDevice *dev = wl_container_of(listener, dev, destroy);
  wl_list_remove(&dev->link);
  wl_list_remove(&dev->destroy.link);
  free(dev);
}

/** Reapply [settings.input] to every connected libinput device. */
void input_reapply_settings(void) {
  struct InputDevice *dev;
  wl_list_for_each(dev, &input_devices, link)
    config_reapply_touchpad(dev->handle);
}

/** Configure a pointer device with libinput settings */
void createpointer(struct wlr_pointer *pointer) {
  struct libinput_device *device = NULL;
  if (wlr_input_device_is_libinput(&pointer->base) &&
      (device = wlr_libinput_get_device_handle(&pointer->base))) {

    if (libinput_device_config_tap_get_finger_count(device)) {
      libinput_device_config_tap_set_enabled(device, cfg.tap_to_click);
      libinput_device_config_tap_set_drag_enabled(device, cfg.tap_and_drag);
      libinput_device_config_tap_set_drag_lock_enabled(device, cfg.drag_lock);
      libinput_device_config_tap_set_button_map(device, cfg.button_map);
    }

    if (libinput_device_config_scroll_has_natural_scroll(device))
      libinput_device_config_scroll_set_natural_scroll_enabled(
          device, cfg.natural_scrolling);

    if (libinput_device_config_dwt_is_available(device))
      libinput_device_config_dwt_set_enabled(device, cfg.disable_while_typing);

    if (libinput_device_config_left_handed_is_available(device))
      libinput_device_config_left_handed_set(device, cfg.left_handed);

    if (libinput_device_config_middle_emulation_is_available(device))
      libinput_device_config_middle_emulation_set_enabled(
          device, cfg.middle_button_emulation);

    if (libinput_device_config_scroll_get_methods(device) !=
        LIBINPUT_CONFIG_SCROLL_NO_SCROLL)
      libinput_device_config_scroll_set_method(device, cfg.scroll_method);

    if (libinput_device_config_click_get_methods(device) !=
        LIBINPUT_CONFIG_CLICK_METHOD_NONE)
      libinput_device_config_click_set_method(device, cfg.click_method);

    if (libinput_device_config_send_events_get_modes(device))
      libinput_device_config_send_events_set_mode(device, cfg.send_events_mode);

    if (libinput_device_config_accel_is_available(device)) {
      libinput_device_config_accel_set_profile(device, cfg.accel_profile);
      libinput_device_config_accel_set_speed(device, cfg.accel_speed);
    }
  }

  /* Track libinput devices so config reloads can reapply settings. */
  if (device) {
    struct InputDevice *dev = ecalloc(1, sizeof(*dev));
    dev->handle = device;
    dev->destroy.notify = input_device_destroy;
    wl_signal_add(&pointer->base.events.destroy, &dev->destroy);
    wl_list_insert(&input_devices, &dev->link);
  }

  struct GestureDevice *gd = ecalloc(1, sizeof(*gd));
  gd->swipe_begin.notify = gestureswipebegin;
  gd->swipe_update.notify = gestureswipeupdate;
  gd->swipe_end.notify = gestureswipeend;
  gd->pinch_begin.notify = gesturepinchbegin;
  gd->pinch_update.notify = gesturepinchupdate;
  gd->pinch_end.notify = gesturepinchend;
  gd->destroy.notify = gesture_device_destroy;
  wl_signal_add(&pointer->events.swipe_begin, &gd->swipe_begin);
  wl_signal_add(&pointer->events.swipe_update, &gd->swipe_update);
  wl_signal_add(&pointer->events.swipe_end, &gd->swipe_end);
  wl_signal_add(&pointer->events.pinch_begin, &gd->pinch_begin);
  wl_signal_add(&pointer->events.pinch_update, &gd->pinch_update);
  wl_signal_add(&pointer->events.pinch_end, &gd->pinch_end);
  wl_signal_add(&pointer->base.events.destroy, &gd->destroy);

  wlr_cursor_attach_input_device(cursor, &pointer->base);
}

/** Create pointer constraint tracker */
void createpointerconstraint(struct wl_listener *listener, void *data) {
  PointerConstraint *pointer_constraint =
      ecalloc(1, sizeof(*pointer_constraint));
  pointer_constraint->constraint = data;
  LISTEN(&pointer_constraint->constraint->events.destroy,
         &pointer_constraint->destroy, destroypointerconstraint);
}

/** Activate a pointer constraint (lock cursor to surface) */
void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint) {
  if (active_constraint == constraint)
    return;

  if (active_constraint)
    wlr_pointer_constraint_v1_send_deactivated(active_constraint);

  active_constraint = constraint;
  wlr_pointer_constraint_v1_send_activated(constraint);
}

/* Gesture tracking state */
static struct {
  int active;
  int type;
  uint32_t fingers;
  double acc_dx, acc_dy;
  double acc_scale;
} gstate = {0};

static void gesture_execute(int gesture, uint32_t fingers) {
  const Gesture *g;
  for (g = cfg.gestures; g < (cfg.gestures + cfg.gestures_count); g++) {
    if (g->gesture == gesture && g->fingers == fingers && g->func) {
      g->func(&g->arg);
      return;
    }
  }
}

void gestureswipebegin(struct wl_listener *listener, void *data) {
  struct wlr_pointer_swipe_begin_event *event = data;
  gstate.active = 1;
  gstate.type = 0;
  gstate.fingers = event->fingers;
  gstate.acc_dx = 0;
  gstate.acc_dy = 0;
  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_swipe_begin(pointer_gestures, seat,
        event->time_msec, event->fingers);
}

void gestureswipeupdate(struct wl_listener *listener, void *data) {
  struct wlr_pointer_swipe_update_event *event = data;
  if (!gstate.active || gstate.type != 0)
    return;
  gstate.acc_dx += event->dx;
  gstate.acc_dy += event->dy;
  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_swipe_update(pointer_gestures, seat,
        event->time_msec, event->dx, event->dy);
}

void gestureswipeend(struct wl_listener *listener, void *data) {
  struct wlr_pointer_swipe_end_event *event = data;
  if (!gstate.active || gstate.type != 0)
    goto cleanup;

  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_swipe_end(pointer_gestures, seat,
        event->time_msec, event->cancelled);

  if (!event->cancelled &&
      (fabs(gstate.acc_dx) > 10 || fabs(gstate.acc_dy) > 10)) {
    if (fabs(gstate.acc_dx) > fabs(gstate.acc_dy)) {
      gesture_execute(gstate.acc_dx > 0 ? GESTURE_SWIPE_RIGHT : GESTURE_SWIPE_LEFT,
                      gstate.fingers);
    } else {
      gesture_execute(gstate.acc_dy > 0 ? GESTURE_SWIPE_DOWN : GESTURE_SWIPE_UP,
                      gstate.fingers);
    }
  }

cleanup:
  gstate.active = 0;
}

void gesturepinchbegin(struct wl_listener *listener, void *data) {
  struct wlr_pointer_pinch_begin_event *event = data;
  gstate.active = 1;
  gstate.type = 1;
  gstate.fingers = event->fingers;
  gstate.acc_scale = 1.0;
  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_pinch_begin(pointer_gestures, seat,
        event->time_msec, event->fingers);
}

void gesturepinchupdate(struct wl_listener *listener, void *data) {
  struct wlr_pointer_pinch_update_event *event = data;
  if (!gstate.active || gstate.type != 1)
    return;
  gstate.acc_scale = event->scale;
  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_pinch_update(pointer_gestures, seat,
        event->time_msec, event->dx, event->dy, event->scale, event->rotation);
}

void gesturepinchend(struct wl_listener *listener, void *data) {
  struct wlr_pointer_pinch_end_event *event = data;
  if (!gstate.active || gstate.type != 1)
    goto cleanup;

  if (pointer_gestures && seat)
    wlr_pointer_gestures_v1_send_pinch_end(pointer_gestures, seat,
        event->time_msec, event->cancelled);

  if (!event->cancelled) {
    if (gstate.acc_scale > 1.05)
      gesture_execute(GESTURE_PINCH_OUT, gstate.fingers);
    else if (gstate.acc_scale < 0.95)
      gesture_execute(GESTURE_PINCH_IN, gstate.fingers);
  }

cleanup:
  gstate.active = 0;
}

/** Notify end of cursor motion frame */
void cursorframe(struct wl_listener *listener, void *data) {

  wlr_seat_pointer_notify_frame(seat);
}

/** Warp cursor to constraint hint position when released */
void cursorwarptohint(void) {
  Client *c = NULL;
  double sx = active_constraint->current.cursor_hint.x;
  double sy = active_constraint->current.cursor_hint.y;

  toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
  if (c && active_constraint->current.cursor_hint.enabled) {
    wlr_cursor_warp(cursor, NULL, sx + c->geom.x + c->bw,
                    sy + c->geom.y + c->bw);
    wlr_seat_pointer_warp(active_constraint->seat, sx, sy);
  }
}

/** Clean up and destroy keyboard group */
void destroykeyboardgroup(struct wl_listener *listener, void *data) {
  KeyboardGroup *group = wl_container_of(listener, group, destroy);
  wl_event_source_remove(group->key_repeat_source);
  wl_list_remove(&group->key.link);
  wl_list_remove(&group->modifiers.link);
  wl_list_remove(&group->destroy.link);
  wlr_keyboard_group_destroy(group->wlr_group);
  free(group);
}

/** Destroy pointer constraint on surface destruction */
void destroypointerconstraint(struct wl_listener *listener, void *data) {
  PointerConstraint *pointer_constraint =
      wl_container_of(listener, pointer_constraint, destroy);

  if (active_constraint == pointer_constraint->constraint) {
    cursorwarptohint();
    active_constraint = NULL;
  }

  wl_list_remove(&pointer_constraint->destroy.link);
  free(pointer_constraint);
}

/** Handle new input device connection */
void inputdevice(struct wl_listener *listener, void *data) {

  struct wlr_input_device *device = data;
  uint32_t caps;

  switch (device->type) {
  case WLR_INPUT_DEVICE_KEYBOARD:
    createkeyboard(wlr_keyboard_from_input_device(device));
    break;
  case WLR_INPUT_DEVICE_POINTER:
    createpointer(wlr_pointer_from_input_device(device));
    break;
  case WLR_INPUT_DEVICE_TOUCH:
    createtouch(wlr_touch_from_input_device(device));
    break;
  default:
    break;
  }

  caps = WL_SEAT_CAPABILITY_POINTER;
  if (!wl_list_empty(&kb_group->wlr_group->devices))
    caps |= WL_SEAT_CAPABILITY_KEYBOARD;
  wlr_seat_set_capabilities(seat, caps);
}

/** Leave any active submap and stop the pending key repeat. */
void input_reset_mode(void) {
  cfg.active_submap = NULL;
  if (kb_group) {
    kb_group->nsyms = 0;
    wl_event_source_timer_update(kb_group->key_repeat_source, 0);
  }
  ipc_emit_mode("default");
}

/** Keybind action: switch to a named submap ("default" leaves it). */
void setmode(const Arg *arg) {
  const char *name = (arg && arg->v) ? (const char *)arg->v : "default";

  if (strcmp(name, "default") == 0) {
    input_reset_mode();
    return;
  }

  for (size_t i = 0; i < cfg.submaps_count; i++) {
    if (strcmp(cfg.submaps[i].name, name) == 0) {
      cfg.active_submap = &cfg.submaps[i];
      if (kb_group) {
        kb_group->nsyms = 0;
        wl_event_source_timer_update(kb_group->key_repeat_source, 0);
      }
      ipc_emit_mode(name);
      return;
    }
  }
  fprintf(stderr, "Zurin: unknown submap '%s' (mode ignored)\n", name);
}

/**
 * Match keypress against configured keybindings.
 *
 * While a submap is active only its binds are considered; callers handle the
 * fallback/blocking policy.
 */
static int keybinding(uint32_t mods, xkb_keysym_t sym) {

  const Key *keys = cfg.active_submap ? cfg.active_submap->keys : cfg.keys;
  size_t count =
      cfg.active_submap ? cfg.active_submap->keys_count : cfg.keys_count;
  const Key *k;

  for (k = keys; k < (keys + count); k++) {
    if (CLEANMASK(mods) == CLEANMASK(k->mod) && k->func) {
      if (sym == k->keysym ||
          xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(k->keysym)) {
        k->func(&k->arg);
        return 1;
      }
    }
  }
  return 0;
}

/** Handle keyboard key press/release events */
void keypress(struct wl_listener *listener, void *data) {
  int i;

  KeyboardGroup *group = wl_container_of(listener, group, key);
  struct wlr_keyboard_key_event *event = data;

  uint32_t keycode = event->keycode + 8;

  const xkb_keysym_t *syms;
  int nsyms = xkb_state_key_get_syms(group->wlr_group->keyboard.xkb_state,
                                     keycode, &syms);

  int handled = 0;
  uint32_t mods = wlr_keyboard_get_modifiers(&group->wlr_group->keyboard);

  wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

  if (portal_pick_active() && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
    for (i = 0; i < nsyms; i++) {
      if (syms[i] == XKB_KEY_Escape) {
        portal_pick_cancel();
        return;
      }
    }
  }

  if (screenshot_pick_active() && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
    for (i = 0; i < nsyms; i++) {
      if (syms[i] == XKB_KEY_Escape) {
        screenshot_cancel();
        return;
      }
    }
  }

  if (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {

    for (i = 0; i < nsyms; i++)
      handled = keybinding(mods, syms[i]) || handled;

    if (cfg.active_submap && !handled) {
      /* Submaps capture every key; an unbound Escape leaves the mode as a
       * safety valve so a misconfigured submap cannot trap the keyboard. */
      for (i = 0; i < nsyms; i++) {
        if (syms[i] == XKB_KEY_Escape) {
          input_reset_mode();
          break;
        }
      }
      handled = 1;
    }
  }

  if (handled && group->wlr_group->keyboard.repeat_info.delay > 0) {
    /* Copy the keysyms: xkb_state_key_get_syms() points at xkbcommon's
     * internal buffer, which is invalidated by the next key event (or by the
     * timer freeing it), so the repeat timer used to fire the wrong bind. */
    group->mods = mods;
    group->nsyms =
        nsyms > KEY_REPEAT_MAX_SYMS ? KEY_REPEAT_MAX_SYMS : nsyms;
    memcpy(group->keysyms, syms, (size_t)group->nsyms * sizeof(group->keysyms[0]));
    wl_event_source_timer_update(group->key_repeat_source,
                                 group->wlr_group->keyboard.repeat_info.delay);
  } else {
    group->nsyms = 0;
    wl_event_source_timer_update(group->key_repeat_source, 0);
  }

  if (handled)
    return;

  wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);

  wlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode,
                               event->state);
}

/** Handle keyboard modifier key changes */
void keypressmod(struct wl_listener *listener, void *data) {

  KeyboardGroup *group = wl_container_of(listener, group, modifiers);

  wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);

  wlr_seat_keyboard_notify_modifiers(seat,
                                     &group->wlr_group->keyboard.modifiers);
}

/** Key repeat timer callback */
int keyrepeat(void *data) {
  KeyboardGroup *group = data;
  int i;
  if (!group->nsyms || group->wlr_group->keyboard.repeat_info.rate <= 0)
    return 0;

  wl_event_source_timer_update(group->key_repeat_source,
                               1000 /
                                   group->wlr_group->keyboard.repeat_info.rate);

  for (i = 0; i < group->nsyms; i++)
    keybinding(group->mods, group->keysyms[i]);

  return 0;
}

/** Handle absolute pointer motion (tablets, touchpads) */
void motionabsolute(struct wl_listener *listener, void *data) {
  struct wlr_pointer_motion_absolute_event *event = data;
  double lx, ly, dx, dy;

  wlr_cursor_warp_absolute(cursor, &event->pointer->base, event->x, event->y);
  wlr_cursor_absolute_to_layout_coords(cursor, &event->pointer->base, event->x,
                                       event->y, &lx, &ly);
  dx = lx - cursor->x;
  dy = ly - cursor->y;
  motionnotify(event->time_msec, &event->pointer->base, dx, dy, dx, dy);
}

/** Core pointer motion handler - updates cursor, handles constraints, focus */
void motionnotify(uint32_t time, struct wlr_input_device *device, double dx,
                  double dy, double dx_unaccel, double dy_unaccel) {
  double sx = 0, sy = 0, sx_confined, sy_confined;
  Client *c = NULL, *w = NULL;
  LayerSurface *l = NULL;
  struct wlr_surface *surface = NULL;
  struct wlr_pointer_constraint_v1 *constraint;

  xytonode(cursor->x, cursor->y, &surface, &c, NULL, &sx, &sy);

  if (cursor_mode == CurPressed && !seat->drag &&
      surface != seat->pointer_state.focused_surface &&
      toplevel_from_wlr_surface(seat->pointer_state.focused_surface, &w, &l) >=
          0) {
    c = w;
    surface = seat->pointer_state.focused_surface;
    sx = cursor->x - (l ? l->scene->node.x : w->geom.x);
    sy = cursor->y - (l ? l->scene->node.y : w->geom.y);
  }

  if (time) {
    wlr_relative_pointer_manager_v1_send_relative_motion(
        relative_pointer_mgr, seat, (uint64_t)time * 1000, dx, dy, dx_unaccel,
        dy_unaccel);

    wl_list_for_each(constraint, &pointer_constraints->constraints, link)
        cursorconstrain(constraint);

    if (active_constraint && cursor_mode != CurResize &&
        cursor_mode != CurMove) {
      toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
      if (c &&
          active_constraint->surface == seat->pointer_state.focused_surface) {
        sx = cursor->x - c->geom.x - c->bw;
        sy = cursor->y - c->geom.y - c->bw;
        if (wlr_region_confine(&active_constraint->region, sx, sy, sx + dx,
                               sy + dy, &sx_confined, &sy_confined)) {
          dx = sx_confined - sx;
          dy = sy_confined - sy;
        }

        if (active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED)
          return;
      }
    }

    wlr_cursor_move(cursor, device, dx, dy);
    wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

    if (cfg.sloppyfocus)
      selmon = xytomon(cursor->x, cursor->y);
  }

  /* After wlr_cursor_move so the selection rect tracks the fresh position. */
  screenshot_motion(cursor->x, cursor->y);

  wlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x),
                              (int)round(cursor->y));

  if (cursor_mode == CurMove) {

    resize(grabc,
           (struct wlr_box){.x = (int)round(cursor->x) - grabcx,
                            .y = (int)round(cursor->y) - grabcy,
                            .width = grabc->geom.width,
                            .height = grabc->geom.height},
           1);
    return;
  } else if (cursor_mode == CurResize) {
    if (!grabc->isfloating) {

      int dx = (int)round(cursor->x) - grabcx;
      int dy = (int)round(cursor->y) - grabcy;

      if (abs(dx) > 2 || abs(dy) > 2) {
        dwindle_resize_window(grabc, dx, dy);
        grabcx = (int)round(cursor->x);
        grabcy = (int)round(cursor->y);
      }
    } else {

      resize(grabc,
             (struct wlr_box){.x = grabc->geom.x,
                              .y = grabc->geom.y,
                              .width = (int)round(cursor->x) - grabc->geom.x,
                              .height = (int)round(cursor->y) - grabc->geom.y},
             1);
    }
    return;
  }

  if (!surface && !seat->drag)
    wlr_cursor_set_xcursor(cursor, cursor_mgr,
                           screenshot_pick_active() ? "crosshair" : "default");

  pointerfocus(c, surface, sx, sy, time);
}

/** Handle relative pointer motion (mouse) */
void motionrelative(struct wl_listener *listener, void *data) {

  struct wlr_pointer_motion_event *event = data;

  motionnotify(event->time_msec, &event->pointer->base, event->delta_x,
               event->delta_y, event->unaccel_dx, event->unaccel_dy);
}

/** Handle client request to set cursor image */
void setcursor(struct wl_listener *listener, void *data) {

  struct wlr_seat_pointer_request_set_cursor_event *event = data;

  if (screenshot_pick_active())
    return; /* keep the crosshair during a region selection */

  if (cursor_mode != CurNormal && cursor_mode != CurPressed)
    return;

  if (event->seat_client == seat->pointer_state.focused_client)
    wlr_cursor_set_surface(cursor, event->surface, event->hotspot_x,
                           event->hotspot_y);
}

/** Handle cursor shape manager set_shape request */
void setcursorshape(struct wl_listener *listener, void *data) {
  struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
  if (screenshot_pick_active())
    return; /* keep the crosshair during a region selection */

  if (cursor_mode != CurNormal && cursor_mode != CurPressed)
    return;

  if (event->seat_client == seat->pointer_state.focused_client)
    wlr_cursor_set_xcursor(cursor, cursor_mgr,
                           wlr_cursor_shape_v1_name(event->shape));
}

/** Handle virtual keyboard creation (on-screen keyboards, etc.) */
void virtualkeyboard(struct wl_listener *listener, void *data) {
  struct wlr_virtual_keyboard_v1 *kb = data;

  KeyboardGroup *group = createkeyboardgroup();

  wlr_keyboard_set_keymap(&kb->keyboard, group->wlr_group->keyboard.keymap);
  LISTEN(&kb->keyboard.base.events.destroy, &group->destroy,
         destroykeyboardgroup);

  wlr_keyboard_group_add_keyboard(group->wlr_group, &kb->keyboard);
}

/** Handle virtual pointer creation */
void virtualpointer(struct wl_listener *listener, void *data) {
  struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
  struct wlr_input_device *device = &event->new_pointer->pointer.base;

  wlr_cursor_attach_input_device(cursor, device);
  if (event->suggested_output)
    wlr_cursor_map_input_to_output(cursor, device, event->suggested_output);
}
