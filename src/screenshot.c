/**
 * @file screenshot.c
 * @brief Screenshot capture with region selection and clipboard output
 *
 * Implemented in the style of grim | wl-copy:
 * - a keybind dispatches a capture of the focused output, the focused window,
 *   or an interactive region selection (slurp style);
 * - the output texture is read synchronously on the next commit (reusing the
 *   same wlr_texture_read_pixels mechanism as the portal screencast);
 * - the pixels are encoded as PNG with the vendored stb_image_write.h and
 *   offered to the Wayland clipboard as image/png.
 */

#define _GNU_SOURCE
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "zurin.h"
#include "screenshot.h"
#include "stb_image_write.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-util.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>

/* ========================================================================== */
/*                        Region selection state                              */
/* ========================================================================== */

static int screenshot_active = 0; /* region selection in progress */
static int screenshot_dragging = 0;
static double sel_x0, sel_y0, sel_x1, sel_y1; /* selection, layout coords */
static struct wlr_scene_tree *sel_tree = NULL;
static struct wlr_scene_rect *sel_rect[4];
static Monitor *sel_mon = NULL; /* monitor where the selection started */

/* ========================================================================== */
/*                        Pending capture state                               */
/* ========================================================================== */

/** Pending capture, completed on the next output commit. */
static struct {
  struct wlr_box src_box; /* region in output-buffer pixels */
  struct wl_listener commit;
  struct wl_listener destroy;
  int armed; /* listeners are attached to a live output */
} capture = {0};

/** Output target: NULL = clipboard, else the PNG is written to this path.
 *  Set by screenshot_take_to_file() and consumed on capture completion. */
static char *save_path = NULL;

static void clear_save_path(void) {
  free(save_path);
  save_path = NULL;
}

/** Destroy the pending capture listener(s) (safe when not armed). */
static void capture_detach(void) {
  if (!capture.armed)
    return;
  wl_list_remove(&capture.commit.link);
  wl_list_remove(&capture.destroy.link);
  capture.armed = 0;
}

/* ========================================================================== */
/*                        Clipboard (image/png) source                        */
/* ========================================================================== */

/** Clipboard data source carrying the encoded PNG buffer. */
struct ShotSource {
  struct wlr_data_source source;
  char *png;
  size_t len;
  size_t off;
};

static void shot_source_send(struct wlr_data_source *source,
                             const char *mime_type, int32_t fd) {
  struct ShotSource *s = (struct ShotSource *)source;
  (void)mime_type;
  while (s->off < s->len) {
    ssize_t n = write(fd, s->png + s->off, s->len - s->off);
    if (n <= 0) {
      if (n < 0 && errno == EINTR)
        continue;
      break;
    }
    s->off += (size_t)n;
  }
  close(fd);
}

static void shot_source_destroy(struct wlr_data_source *source) {
  struct ShotSource *s = (struct ShotSource *)source;
  free(s->png);
  free(s);
}

static const struct wlr_data_source_impl shot_source_impl = {
    .send = shot_source_send,
    .destroy = shot_source_destroy,
};

/** Offer the PNG buffer to the clipboard; frees it when replaced. */
static void put_clipboard(char *png, size_t len) {
  if (!seat) {
    fprintf(stderr, "Screenshot: no seat, clipboard unavailable\n");
    free(png);
    return;
  }

  struct ShotSource *src = calloc(1, sizeof(*src));
  if (!src) {
    fprintf(stderr, "Screenshot: out of memory for clipboard source\n");
    free(png);
    return;
  }
  src->png = png;
  src->len = len;

  wlr_data_source_init(&src->source, &shot_source_impl);
  /* mime_types holds char* elements owned (and freed) by wlroots. */
  char **mime = wl_array_add(&src->source.mime_types, sizeof(char *));
  if (mime)
    *mime = strdup("image/png");
  if (!mime || !*mime) {
    fprintf(stderr, "Screenshot: out of memory for clipboard mime type\n");
    wlr_data_source_destroy(&src->source); /* frees png, src and mime entries */
    return;
  }

  /* Compositor-initiated selection: the docs recommend a display serial. */
  wlr_seat_set_selection(seat, &src->source, wl_display_next_serial(dpy));
}

/* ========================================================================== */
/*                        PNG encoding (stb_image_write)                      */
/* ========================================================================== */

/** Growable memory target for stbi_write_png_to_func. */
struct PngBuf {
  char *data;
  size_t len;
  int failed;
};

static void png_write_cb(void *context, void *data, int size) {
  struct PngBuf *b = context;
  if (size <= 0)
    return;
  char *p = realloc(b->data, b->len + (size_t)size);
  if (!p) {
    b->failed = 1;
    return;
  }
  memcpy(p + b->len, data, (size_t)size);
  b->len += (size_t)size;
  b->data = p;
}

/** Write the encoded PNG to disk (file-target captures). */
static void write_png_file(const char *path, const char *data, size_t len,
                           int width, int height) {
  FILE *fp = fopen(path, "wb");
  if (!fp) {
    fprintf(stderr, "Screenshot: cannot open %s: %s\n", path, strerror(errno));
    return;
  }
  size_t written = fwrite(data, 1, len, fp);
  fclose(fp);
  if (written != len) {
    fprintf(stderr, "Screenshot: short write to %s (%zu/%zu)\n", path, written,
            len);
    return;
  }
  fprintf(stderr, "Screenshot: %dx%d -> %s (%zu bytes)\n", width, height, path,
          len);
}

/* ========================================================================== */
/*                                Capture                                     */
/* ========================================================================== */

/** Complete the pending capture: read pixels, encode PNG, offer to clipboard. */
static void capture_on_commit(struct wl_listener *listener, void *data) {
  struct wlr_output_event_commit *event = data;

  if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) {
    return; /* keep waiting for a committed buffer */
  }

  struct wlr_buffer *buffer = event->state->buffer;
  if (!buffer) {
    fprintf(stderr, "Screenshot: commit without buffer\n");
    capture_detach();
    return;
  }

  /* The committed buffer may be smaller than the cached src_box (resize
   * between arm and commit): clamp the region to the buffer bounds and bail
   * if nothing remains. wlr_texture_read_pixels does not bounds-check. */
  struct wlr_box box = capture.src_box;
  if (box.x < 0) {
    box.width += box.x;
    box.x = 0;
  }
  if (box.y < 0) {
    box.height += box.y;
    box.y = 0;
  }
  if (box.x + box.width > (int)buffer->width)
    box.width = (int)buffer->width - box.x;
  if (box.y + box.height > (int)buffer->height)
    box.height = (int)buffer->height - box.y;
  if (box.width <= 0 || box.height <= 0) {
    fprintf(stderr, "Screenshot: region outside buffer, aborting\n");
    capture_detach();
    return;
  }

  size_t stride = (size_t)box.width * 4;
  char *pixels = malloc(stride * (size_t)box.height);
  if (!pixels) {
    fprintf(stderr, "Screenshot: out of memory for pixels\n");
    capture_detach();
    return;
  }

  struct wlr_texture *texture = wlr_texture_from_buffer(drw, buffer);
  if (!texture) {
    fprintf(stderr, "Screenshot: failed to create texture from buffer\n");
    free(pixels);
    capture_detach();
    return;
  }

  /* ABGR8888 in memory is RGBA byte order, which is what stb expects. */
  struct wlr_texture_read_pixels_options opts = {
      .data = pixels,
      .stride = (uint32_t)stride,
      .format = DRM_FORMAT_ABGR8888,
      .src_box = box,
  };
  bool ok = wlr_texture_read_pixels(texture, &opts);
  wlr_texture_destroy(texture);

  if (!ok) {
    fprintf(stderr, "Screenshot: wlr_texture_read_pixels failed\n");
    free(pixels);
    capture_detach();
    return;
  }

  struct PngBuf b = {0};
  if (!stbi_write_png_to_func(png_write_cb, &b, box.width, box.height, 4,
                              pixels, (int)stride) ||
      b.failed) {
    fprintf(stderr, "Screenshot: PNG encoding failed\n");
    free(pixels);
    free(b.data);
    capture_detach();
    return;
  }
  free(pixels);

  capture_detach();
  if (save_path) {
    write_png_file(save_path, b.data, b.len, box.width, box.height);
    clear_save_path();
    free(b.data);
    return;
  }
  fprintf(stderr, "Screenshot: %dx%d -> clipboard\n", box.width, box.height);
  put_clipboard(b.data, b.len);
}

static void capture_on_output_destroy(struct wl_listener *listener, void *data) {
  (void)listener;
  (void)data;
  fprintf(stderr, "Screenshot: output destroyed before capture, aborting\n");
  capture_detach();
}

/** Arm a one-shot capture of `box` (in output-buffer pixels) on `output`. */
static void start_capture(struct wlr_output *output, struct wlr_box box) {
  capture_detach();
  if (!output || !output->enabled) {
    fprintf(stderr, "Screenshot: output disabled, aborting\n");
    return;
  }

  capture.src_box = box;
  capture.commit.notify = capture_on_commit;
  wl_signal_add(&output->events.commit, &capture.commit);
  capture.destroy.notify = capture_on_output_destroy;
  wl_signal_add(&output->events.destroy, &capture.destroy);
  capture.armed = 1;

  /* The scene only commits on damage; force a frame so the capture also
   * completes on a static desktop. */
  output->needs_frame = true;
  wlr_output_schedule_frame(output);
}

/** Convert a logical-layout box to output-buffer pixels on a monitor. */
static void capture_monitor(Monitor *m, struct wlr_box logical) {
  if (!m || !m->wlr_output)
    return;

  double scale = m->wlr_output->scale;
  int px = (int)lround((logical.x - m->m.x) * scale);
  int py = (int)lround((logical.y - m->m.y) * scale);
  int pw = (int)lround(logical.width * scale);
  int ph = (int)lround(logical.height * scale);
  if (pw < 1) pw = 1;
  if (ph < 1) ph = 1;

  start_capture(m->wlr_output, (struct wlr_box){px, py, pw, ph});
}

/* ========================================================================== */
/*                          Region selection UI                               */
/* ========================================================================== */

/** Create (or refresh) the four 2px selection border rectangles. */
static void update_selection_rects(void) {
  double x0 = sel_x0, y0 = sel_y0, x1 = sel_x1, y1 = sel_y1;
  if (x0 > x1) { double t = x0; x0 = x1; x1 = t; }
  if (y0 > y1) { double t = y0; y0 = y1; y1 = t; }

  int ix0 = (int)round(x0), iy0 = (int)round(y0);
  int ix1 = (int)round(x1), iy1 = (int)round(y1);

  /* top */
  wlr_scene_node_set_position(&sel_rect[0]->node, ix0, iy0);
  wlr_scene_rect_set_size(sel_rect[0], ix1 - ix0, 2);
  /* bottom */
  wlr_scene_node_set_position(&sel_rect[1]->node, ix0, iy1 - 2);
  wlr_scene_rect_set_size(sel_rect[1], ix1 - ix0, 2);
  /* left */
  wlr_scene_node_set_position(&sel_rect[2]->node, ix0, iy0);
  wlr_scene_rect_set_size(sel_rect[2], 2, iy1 - iy0);
  /* right */
  wlr_scene_node_set_position(&sel_rect[3]->node, ix1 - 2, iy0);
  wlr_scene_rect_set_size(sel_rect[3], 2, iy1 - iy0);
}

/** Remove the selection rectangles (safe when inactive). */
static void clear_selection(void) {
  if (sel_tree) {
    wlr_scene_node_destroy(&sel_tree->node);
    sel_tree = NULL;
  }
  sel_rect[0] = sel_rect[1] = sel_rect[2] = sel_rect[3] = NULL;
  screenshot_active = 0;
  screenshot_dragging = 0;
  sel_mon = NULL;
}

static void restore_cursor(void) {
  wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");
}

/** Finalize a region selection and capture the normalized rectangle. */
static void finish_region_capture(void) {
  double x0 = sel_x0, y0 = sel_y0, x1 = sel_x1, y1 = sel_y1;
  if (x0 > x1) { double t = x0; x0 = x1; x1 = t; }
  if (y0 > y1) { double t = y0; y0 = y1; y1 = t; }

  Monitor *m = sel_mon;
  if (!m)
    m = xytomon((x0 + x1) / 2.0, (y0 + y1) / 2.0);
  if (!m) {
    fprintf(stderr, "Screenshot: no monitor under selection\n");
    return;
  }

  /* Clamp the logical region to the monitor bounds. */
  struct wlr_box logical = {
      .x = (int)floor(x0),
      .y = (int)floor(y0),
      .width = (int)ceil(x1) - (int)floor(x0),
      .height = (int)ceil(y1) - (int)floor(y0),
  };
  if (logical.x < m->m.x) {
    logical.width -= m->m.x - logical.x;
    logical.x = m->m.x;
  }
  if (logical.y < m->m.y) {
    logical.height -= m->m.y - logical.y;
    logical.y = m->m.y;
  }
  if (logical.x + logical.width > m->m.x + m->m.width)
    logical.width = m->m.x + m->m.width - logical.x;
  if (logical.y + logical.height > m->m.y + m->m.height)
    logical.height = m->m.y + m->m.height - logical.y;
  if (logical.width <= 0 || logical.height <= 0) {
    fprintf(stderr, "Screenshot: selection outside monitor, aborting\n");
    return;
  }

  capture_monitor(m, logical);
}

/* ========================================================================== */
/*                              Public API                                    */
/* ========================================================================== */

int screenshot_pick_active(void) { return screenshot_active; }

static void do_take(const Arg *arg);

void screenshot_cancel(void) {
  if (!screenshot_active)
    return;
  clear_selection();
  restore_cursor();
}

void screenshot_button_press(uint32_t time) {
  (void)time;
  if (!screenshot_active)
    return;
  screenshot_dragging = 1;
  sel_x0 = sel_x1 = cursor->x;
  sel_y0 = sel_y1 = cursor->y;
  sel_mon = xytomon(cursor->x, cursor->y);
  update_selection_rects();
}

void screenshot_button_release(uint32_t time) {
  (void)time;
  if (!screenshot_active || !screenshot_dragging)
    return;
  screenshot_dragging = 0;
  /* finish_region_capture needs sel_mon: clear only afterwards. */
  finish_region_capture();
  clear_selection();
  restore_cursor();
}

void screenshot_motion(double x, double y) {
  (void)x;
  (void)y;
  if (!screenshot_active || !screenshot_dragging)
    return;
  sel_x1 = cursor->x;
  sel_y1 = cursor->y;
  update_selection_rects();
}

void screenshot_take(const Arg *arg) {
  clear_save_path(); /* clipboard target */
  do_take(arg);
}

void screenshot_take_to_file(const Arg *arg, const char *path) {
  clear_save_path();
  if (path && *path)
    save_path = strdup(path);
  do_take(arg);
}

static void do_take(const Arg *arg) {
  if (locked) {
    fprintf(stderr, "Screenshot: locked, ignoring\n");
    return;
  }

  /* In case a previous region pick was left dangling. Deliberately does not
   * touch the file target set by screenshot_take_to_file(). */
  if (screenshot_active) {
    clear_selection();
    restore_cursor();
  }
  /* One interactive pick at a time: a screenshot request wins over a
   * pending portal window pick. */
  if (portal_pick_active())
    portal_pick_cancel();

  switch (arg ? (enum ScreenshotMode)arg->i : SCREENSHOT_REGION) {
  case SCREENSHOT_OUTPUT: {
    Monitor *m = selmon ? selmon : xytomon(cursor->x, cursor->y);
    if (!m) {
      fprintf(stderr, "Screenshot: no output to capture\n");
      return;
    }
    capture_monitor(m, m->m);
    break;
  }
  case SCREENSHOT_WINDOW: {
    Client *c = focustop(selmon);
    if (!c) {
      fprintf(stderr, "Screenshot: no focused window\n");
      return;
    }
    capture_monitor(c->mon, c->geom);
    break;
  }
  case SCREENSHOT_REGION:
  default:
    if (!sel_tree)
      sel_tree = wlr_scene_tree_create(layers[LyrOverlay]);
    if (!sel_tree) {
      fprintf(stderr, "Screenshot: failed to create selection tree\n");
      return;
    }
    sel_rect[0] = wlr_scene_rect_create(sel_tree, 0, 0, (float[4]){1, 0, 0, 1});
    sel_rect[1] = wlr_scene_rect_create(sel_tree, 0, 0, (float[4]){1, 0, 0, 1});
    sel_rect[2] = wlr_scene_rect_create(sel_tree, 0, 0, (float[4]){1, 0, 0, 1});
    sel_rect[3] = wlr_scene_rect_create(sel_tree, 0, 0, (float[4]){1, 0, 0, 1});
    if (!sel_rect[0] || !sel_rect[1] || !sel_rect[2] || !sel_rect[3]) {
      clear_selection();
      fprintf(stderr, "Screenshot: failed to create selection rects\n");
      return;
    }
    sel_x0 = sel_x1 = cursor->x;
    sel_y0 = sel_y1 = cursor->y;
    sel_mon = xytomon(cursor->x, cursor->y);
    screenshot_active = 1;
    screenshot_dragging = 0;
    wlr_cursor_set_xcursor(cursor, cursor_mgr, "crosshair");
    update_selection_rects();
    break;
  }
}
