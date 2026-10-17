#ifndef ZURIN_SCREENSHOT_H
#define ZURIN_SCREENSHOT_H

#include "zurin.h"

/** Capture mode selected by the keybind action argument. */
enum ScreenshotMode {
  SCREENSHOT_REGION = 0, /**< Interactive region selection (slurp style) */
  SCREENSHOT_WINDOW,     /**< Focused window */
  SCREENSHOT_OUTPUT,     /**< Focused output */
};

/** Dispatch a capture (called by the keybinds). region = interactive pick. */
void screenshot_take(const Arg *arg);

/** Dispatch a capture that writes the PNG to `path` instead of the clipboard
 *  (IPC `screenshot <mode> file <path>`). The path is strdup'd. */
void screenshot_take_to_file(const Arg *arg, const char *path);

/** Input callbacks (called by input.c; no-op when the pick is inactive). */
int screenshot_pick_active(void);
void screenshot_button_press(uint32_t time);
void screenshot_button_release(uint32_t time);
void screenshot_motion(double x, double y);
void screenshot_cancel(void);

#endif
