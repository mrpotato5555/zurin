#ifndef ZURIN_INJECT_H
#define ZURIN_INJECT_H

#include <stddef.h>

/**
 * Input injection used by the IPC (`type`, `key`, `pointer`).
 *
 * Keyboard events are synthesized directly on the seat keyboard
 * (`wlr_seat_keyboard_notify_*` + xkb state updates), so they go to the
 * focused client WITHOUT running the compositor keybind machinery — use the
 * `dispatch` action to trigger keybinds. Pointer events warp the real cursor
 * and notify the seat, going through the normal focus path.
 *
 * All functions return 0 on success; on failure they fill `errbuf` (when
 * provided) with a short explanation.
 */

/** Type a UTF-8 string into the focused surface. */
int inject_text(const char *utf8, char *errbuf, size_t errbuf_size);

/** Press and release a key combo like "super+q", "ctrl+shift+t", "Return". */
int inject_key_combo(const char *combo, char *errbuf, size_t errbuf_size);

/** Warp the cursor to absolute layout coordinates (clamped to the layout). */
int inject_pointer_move(double x, double y, double *out_x, double *out_y);

/** Click a button ("left", "right" or "middle") under the current cursor. */
int inject_pointer_click(const char *button, char *errbuf, size_t errbuf_size);

/** Scroll vertically: positive lines scroll down, negative up. */
int inject_pointer_scroll(double lines, char *errbuf, size_t errbuf_size);

#endif // ZURIN_INJECT_H
