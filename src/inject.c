/**
 * @file inject.c
 * @brief Native input injection for the IPC (ZUR-11).
 *
 * Uses only public wlroots/xkbcommon APIs:
 * - keyboard: the seat keyboard's xkb state is updated like a physical driver
 *   would (xkb_state_update_key) and events are forwarded with
 *   wlr_seat_keyboard_notify_modifiers()/notify_key(), so clients see correct
 *   levels and modifier state. Compositor keybinds are intentionally bypassed.
 * - pointer: wlr_cursor_warp_closest() + motionnotify() for absolute moves
 *   (through the normal focus path) and wlr_seat_pointer_notify_* for
 *   buttons/axes.
 */

#define _GNU_SOURCE

#include "zurin.h"
#include "inject.h"

#include <linux/input-event-codes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <xkbcommon/xkbcommon.h>

/* XKB keycodes are evdev codes + 8. */
#define XKB_OFFSET 8

static uint32_t now_msec(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static struct wlr_keyboard *seat_keyboard(char *errbuf, size_t errbuf_size) {
  struct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);
  if (!kb || !kb->keymap || !kb->xkb_state) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "no keyboard keymap on the seat");
    return NULL;
  }
  return kb;
}

/** Push the keyboard's current modifier state to clients. */
static void notify_modifiers(struct wlr_keyboard *kb) {
  struct wlr_keyboard_modifiers mods = {
      .depressed =
          xkb_state_serialize_mods(kb->xkb_state, XKB_STATE_MODS_DEPRESSED),
      .latched = xkb_state_serialize_mods(kb->xkb_state, XKB_STATE_MODS_LATCHED),
      .locked = xkb_state_serialize_mods(kb->xkb_state, XKB_STATE_MODS_LOCKED),
      .group =
          xkb_state_serialize_layout(kb->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE),
  };
  kb->modifiers = mods;
  wlr_seat_set_keyboard(seat, kb);
  wlr_seat_keyboard_notify_modifiers(seat, &mods);
}

/** Forward one key event for an evdev keycode (without XKB_OFFSET). */
static void send_key(struct wlr_keyboard *kb, uint32_t evdev, int pressed) {
  wlr_seat_set_keyboard(seat, kb);
  wlr_seat_keyboard_notify_key(seat, now_msec(), evdev,
                               pressed ? WL_KEYBOARD_KEY_STATE_PRESSED
                                       : WL_KEYBOARD_KEY_STATE_RELEASED);
}

/** Press/release a modifier keycode, keeping the xkb state coherent. */
static void modifier_key(struct wlr_keyboard *kb, uint32_t evdev, int pressed) {
  xkb_state_update_key(kb->xkb_state, evdev + XKB_OFFSET,
                       pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
  send_key(kb, evdev, pressed);
  notify_modifiers(kb);
}

/** Locate the keycode + level that produce `target` in the active layout. */
static int find_key(struct xkb_keymap *keymap, xkb_layout_index_t layout,
                    xkb_keysym_t target, xkb_keycode_t *out_keycode,
                    int *out_level) {
  xkb_keycode_t min = xkb_keymap_min_keycode(keymap);
  xkb_keycode_t max = xkb_keymap_max_keycode(keymap);

  for (xkb_keycode_t keycode = min; keycode <= max; keycode++) {
    int levels = xkb_keymap_num_levels_for_key(keymap, keycode, layout);
    for (int level = 0; level < levels && level < 4; level++) {
      const xkb_keysym_t *syms = NULL;
      int count =
          xkb_keymap_key_get_syms_by_level(keymap, keycode, layout, level, &syms);
      for (int i = 0; i < count; i++) {
        if (syms[i] == target) {
          *out_keycode = keycode;
          *out_level = level;
          return 0;
        }
      }
    }
  }
  return -1;
}

/** Physical modifiers needed to reach an XKB level (0..3). */
static void level_modifiers(int level, uint32_t *keys, int *count) {
  *count = 0;
  if (level & 1)
    keys[(*count)++] = KEY_LEFTSHIFT;
  if (level & 2)
    keys[(*count)++] = KEY_RIGHTALT; /* ISO_Level3_Shift */
}

/** Press modifiers (in order), run a callback, release them (reverse). */
static int run_with_modifiers(struct wlr_keyboard *kb, const uint32_t *keys,
                              int count, int (*action)(void *), void *context) {
  for (int i = 0; i < count; i++)
    modifier_key(kb, keys[i], 1);
  int result = action(context);
  for (int i = count - 1; i >= 0; i--)
    modifier_key(kb, keys[i], 0);
  return result;
}

/* -------------------------------------------------------------------- text */

static const uint8_t *utf8_next(const uint8_t *p, uint32_t *codepoint) {
  if (p[0] < 0x80) {
    *codepoint = p[0];
    return p + 1;
  }
  if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    *codepoint = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    return p + 2;
  }
  if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
    *codepoint =
        ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) |
        (p[2] & 0x3F);
    return p + 3;
  }
  if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
      (p[3] & 0xC0) == 0x80) {
    *codepoint = ((uint32_t)(p[0] & 0x07) << 18) |
                 ((uint32_t)(p[1] & 0x3F) << 12) |
                 ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    return p + 4;
  }
  *codepoint = 0xFFFD; /* replacement character */
  return p + 1;
}

struct key_action {
  struct wlr_keyboard *kb;
  uint32_t evdev;
};

static int press_release_key(void *context) {
  struct key_action *action = context;
  send_key(action->kb, action->evdev, 1);
  send_key(action->kb, action->evdev, 0);
  return 0;
}

int inject_text(const char *utf8, char *errbuf, size_t errbuf_size) {
  if (!utf8 || !*utf8) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "empty text");
    return -1;
  }
  struct wlr_keyboard *kb = seat_keyboard(errbuf, errbuf_size);
  if (!kb)
    return -1;

  xkb_layout_index_t layout =
      xkb_state_serialize_layout(kb->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);

  size_t position = 0;
  const uint8_t *p = (const uint8_t *)utf8;
  while (*p) {
    uint32_t codepoint;
    p = utf8_next(p, &codepoint);
    position++;

    xkb_keysym_t keysym;
    if (codepoint == '\n')
      keysym = XKB_KEY_Return;
    else if (codepoint == '\t')
      keysym = XKB_KEY_Tab;
    else
      keysym = xkb_utf32_to_keysym(codepoint);

    xkb_keycode_t keycode;
    int level;
    if (keysym == XKB_KEY_NoSymbol ||
        find_key(kb->keymap, layout, keysym, &keycode, &level) < 0) {
      if (errbuf)
        snprintf(errbuf, errbuf_size,
                 "character %zu (U+%04X) cannot be typed with the active "
                 "keyboard layout",
                 position, codepoint);
      return -1;
    }

    uint32_t mods[2];
    int mod_count;
    level_modifiers(level, mods, &mod_count);
    struct key_action action = {.kb = kb, .evdev = keycode - XKB_OFFSET};
    if (run_with_modifiers(kb, mods, mod_count, press_release_key, &action) < 0) {
      if (errbuf)
        snprintf(errbuf, errbuf_size, "failed to type character %zu", position);
      return -1;
    }
  }
  return 0;
}

/* --------------------------------------------------------------- key combo */

static uint32_t modifier_evdev(const char *token) {
  if (strcmp(token, "ctrl") == 0 || strcmp(token, "control") == 0)
    return KEY_LEFTCTRL;
  if (strcmp(token, "alt") == 0)
    return KEY_LEFTALT;
  if (strcmp(token, "shift") == 0)
    return KEY_LEFTSHIFT;
  if (strcmp(token, "super") == 0 || strcmp(token, "logo") == 0 ||
      strcmp(token, "win") == 0 || strcmp(token, "mod4") == 0)
    return KEY_LEFTMETA;
  if (strcmp(token, "altgr") == 0 || strcmp(token, "iso_level3_shift") == 0)
    return KEY_RIGHTALT;
  return 0;
}

int inject_key_combo(const char *combo, char *errbuf, size_t errbuf_size) {
  if (!combo || !*combo) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "empty key combo");
    return -1;
  }
  struct wlr_keyboard *kb = seat_keyboard(errbuf, errbuf_size);
  if (!kb)
    return -1;

  /* Split on '+': modifiers first, the key name last. */
  char buffer[128];
  snprintf(buffer, sizeof(buffer), "%s", combo);

  uint32_t modifiers[4];
  int modifier_count = 0;
  char *key_name = buffer;
  char *token = buffer;
  for (char *p = buffer;; p++) {
    if (*p == '+' || *p == '\0') {
      int last = (*p == '\0');
      *p = '\0';
      if (!last) {
        uint32_t evdev = modifier_evdev(token);
        if (!evdev || modifier_count >= 4) {
          if (errbuf)
            snprintf(errbuf, errbuf_size, "unknown modifier '%s'", token);
          return -1;
        }
        modifiers[modifier_count++] = evdev;
        token = p + 1;
      } else {
        key_name = token;
        break;
      }
    }
  }
  if (!*key_name) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "missing key name in combo");
    return -1;
  }

  xkb_keysym_t keysym = xkb_keysym_from_name(key_name, XKB_KEYSYM_CASE_INSENSITIVE);
  if (keysym == XKB_KEY_NoSymbol && key_name[0] && !key_name[1])
    keysym = xkb_utf32_to_keysym((unsigned char)key_name[0]);
  if (keysym == XKB_KEY_NoSymbol) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "unknown key '%s'", key_name);
    return -1;
  }

  xkb_layout_index_t layout =
      xkb_state_serialize_layout(kb->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
  xkb_keycode_t keycode;
  int level;
  if (find_key(kb->keymap, layout, keysym, &keycode, &level) < 0) {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "key '%s' is not on the active layout",
               key_name);
    return -1;
  }

  /* Combine the requested modifiers with the ones the level needs. */
  uint32_t pressed[6];
  int pressed_count = 0;
  for (int i = 0; i < modifier_count; i++)
    pressed[pressed_count++] = modifiers[i];
  uint32_t level_keys[2];
  int level_count;
  level_modifiers(level, level_keys, &level_count);
  for (int i = 0; i < level_count; i++) {
    int present = 0;
    for (int j = 0; j < pressed_count; j++)
      if (pressed[j] == level_keys[i])
        present = 1;
    if (!present)
      pressed[pressed_count++] = level_keys[i];
  }

  struct key_action action = {.kb = kb, .evdev = keycode - XKB_OFFSET};
  return run_with_modifiers(kb, pressed, pressed_count, press_release_key,
                            &action);
}

/* ----------------------------------------------------------------- pointer */

int inject_pointer_move(double x, double y, double *out_x, double *out_y) {
  /* Clamp to the layout: wlr_cursor_move does not bounds-check. */
  struct wlr_box box = {0};
  wlr_output_layout_get_box(output_layout, NULL, &box);
  if (box.width > 0 && box.height > 0) {
    if (x < box.x)
      x = box.x;
    if (y < box.y)
      y = box.y;
    if (x > box.x + box.width - 1)
      x = box.x + box.width - 1;
    if (y > box.y + box.height - 1)
      y = box.y + box.height - 1;
  }

  double dx = x - cursor->x;
  double dy = y - cursor->y;
  /* motionnotify() moves the cursor itself (zurin's design), applies pointer
   * constraints, updates focus and notifies idle activity — never warp before
   * it or the movement is applied twice. */
  motionnotify(now_msec(), NULL, dx, dy, dx, dy);
  if (out_x)
    *out_x = cursor->x;
  if (out_y)
    *out_y = cursor->y;
  return 0;
}

int inject_pointer_click(const char *button, char *errbuf, size_t errbuf_size) {
  uint32_t code = BTN_LEFT;
  if (!button || strcmp(button, "left") == 0)
    code = BTN_LEFT;
  else if (strcmp(button, "right") == 0)
    code = BTN_RIGHT;
  else if (strcmp(button, "middle") == 0)
    code = BTN_MIDDLE;
  else {
    if (errbuf)
      snprintf(errbuf, errbuf_size, "unknown button '%s' (left, right, middle)",
               button);
    return -1;
  }

  if (!seat->pointer_state.focused_surface) {
    if (errbuf)
      snprintf(errbuf, errbuf_size,
               "no surface under the pointer (use pointer move first)");
    return -1;
  }

  uint32_t time = now_msec();
  wlr_seat_pointer_notify_button(seat, time, code,
                                 WL_POINTER_BUTTON_STATE_PRESSED);
  wlr_seat_pointer_notify_button(seat, time + 20, code,
                                 WL_POINTER_BUTTON_STATE_RELEASED);
  wlr_seat_pointer_notify_frame(seat);
  return 0;
}

int inject_pointer_scroll(double lines, char *errbuf, size_t errbuf_size) {
  if (!seat->pointer_state.focused_surface) {
    if (errbuf)
      snprintf(errbuf, errbuf_size,
               "no surface under the pointer (use pointer move first)");
    return -1;
  }
  wlr_seat_pointer_notify_axis(seat, now_msec(), WL_POINTER_AXIS_VERTICAL_SCROLL,
                               lines * 15.0, (int32_t)(lines * 120),
                               WL_POINTER_AXIS_SOURCE_WHEEL,
                               WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
  wlr_seat_pointer_notify_frame(seat);
  return 0;
}
