/**
 * @file zbg.c
 * @brief Simple wallpaper client for Zurin compositor
 *
 * Uses wlr-layer-shell to display a wallpaper image on the background layer.
 * Supports JPEG, PNG, BMP, GIF via stb_image.
 */

#define STB_IMAGE_IMPLEMENTATION
#include "image.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-protocol.h"
#include "xdg-shell-protocol.h"

static struct wl_display *display = NULL;
static struct wl_registry *registry = NULL;
static struct wl_compositor *compositor = NULL;
static struct wl_shm *shm = NULL;
static struct zwlr_layer_shell_v1 *layer_shell = NULL;
static struct wl_output *output = NULL;

static struct wl_surface *surface = NULL;
static struct zwlr_layer_surface_v1 *layer_surface = NULL;
static int surface_created = 0;

static int width = 0, height = 0;
static int running = 1;
static char *image_path = NULL;
static const char *mode = "fill";

/** Set by SIGUSR1 to request a reload of the image from disk. */
static volatile sig_atomic_t reload_requested = 0;

/** Redraw throttling: a frame callback is pending; wait for it before
 *  drawing again so chained configures do not spawn unbounded buffers. */
static int frame_pending = 0;
static int needs_redraw = 0;
static struct wl_callback *frame_cb = NULL;

/** Image data */
static unsigned char *image_data = NULL;
static int image_width = 0, image_height = 0;

/** pid file location, resolved to $XDG_RUNTIME_DIR/zbg.pid at startup. */
static char pid_path[512];

/** Live shm buffers waiting for release, so they can be freed (Z2). */
struct zbg_buffer {
  struct wl_list link;
  struct wl_buffer *buffer;
  struct wl_buffer_listener listener;
};
static struct wl_list live_buffers;

static void buffer_release(void *data, struct wl_buffer *buffer) {
  struct zbg_buffer *zb = data;
  wl_list_remove(&zb->link);
  wl_buffer_destroy(buffer);
  free(zb);
}

static void handle_sigusr1(int sig) {
  (void)sig;
  reload_requested = 1;
}

static void randname(char *buf) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  long r = ts.tv_nsec;
  for (int i = 0; i < 6; ++i) {
    buf[i] = 'A' + (r & 15) + (r & 16) * 2;
    r >>= 5;
  }
}

static int create_shm_file(void) {
  int retries = 100;
  do {
    char name[] = "/wl_shm-XXXXXX";
    randname(name + sizeof(name) - 7);
    --retries;
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
      shm_unlink(name);
      return fd;
    }
  } while (retries > 0 && errno == EEXIST);
  return -1;
}

static int allocate_shm_file(size_t size) {
  int fd = create_shm_file();
  if (fd < 0)
    return -1;
  int ret;
  do {
    ret = ftruncate(fd, size);
  } while (ret < 0 && errno == EINTR);
  if (ret < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static void draw_frame(void);

static void frame_callback(void *data, struct wl_callback *callback,
                           uint32_t time) {
  (void)data;
  (void)time;
  if (callback)
    wl_callback_destroy(callback);
  frame_cb = NULL;
  frame_pending = 0;
  if (needs_redraw) {
    needs_redraw = 0;
    draw_frame();
  }
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_callback,
};

/**
 * Nearest-neighbor blit of a source rect into an ARGB8888 destination buffer.
 * The source rect (sw x sh) is scaled to (dw x dh) and drawn at (dx, dy).
 * Out-of-bounds destination pixels are skipped, never written past the edges.
 */
static void blit_rect(uint32_t *dst, int dst_w, int dst_h,
                      const unsigned char *src, int sw, int sh, int dx, int dy,
                      int dw, int dh) {
  for (int y = 0; y < dh; y++) {
    int ty = dy + y;
    if (ty < 0 || ty >= dst_h)
      continue;
    int sy = (y * sh) / dh;
    if (sy >= sh)
      sy = sh - 1;
    for (int x = 0; x < dw; x++) {
      int tx = dx + x;
      if (tx < 0 || tx >= dst_w)
        continue;
      int sx = (x * sw) / dw;
      if (sx >= sw)
        sx = sw - 1;
      int si = (sy * sw + sx) * 4;
      /* ARGB format for Wayland */
      dst[ty * dst_w + tx] = ((uint32_t)src[si + 3] << 24) |
                             ((uint32_t)src[si] << 16) |
                             ((uint32_t)src[si + 1] << 8) |
                             (uint32_t)src[si + 2];
    }
  }
}

/** Destroy and free every buffer still waiting for release. */
static void destroy_all_buffers(void) {
  struct zbg_buffer *zb, *tmp;
  wl_list_for_each_safe(zb, tmp, &live_buffers, link) {
    wl_buffer_destroy(zb->buffer);
    free(zb);
  }
  wl_list_init(&live_buffers);
}

static void draw_frame(void) {
  if (width == 0 || height == 0)
    return;

  int stride = width * 4;
  int size = stride * height;

  int fd = allocate_shm_file(size);
  if (fd < 0)
    return;

  uint32_t *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) {
    close(fd);
    return;
  }

  if (image_data && image_width > 0 && image_height > 0) {
    if (strcmp(mode, "fit") == 0) {
      /* Contain: scale to fit, centered, letterboxed in black. */
      memset(data, 0, size);
      double scale = fmin((double)width / image_width,
                          (double)height / image_height);
      int dw = (int)(image_width * scale);
      int dh = (int)(image_height * scale);
      int dx = (width - dw) / 2;
      int dy = (height - dh) / 2;
      blit_rect(data, width, height, image_data, image_width, image_height, dx,
                dy, dw, dh);
    } else if (strcmp(mode, "tile") == 0) {
      /* Repeat the image at its original size as a mosaic. */
      memset(data, 0, size);
      for (int ty = 0; ty < height; ty += image_height)
        for (int tx = 0; tx < width; tx += image_width)
          blit_rect(data, width, height, image_data, image_width, image_height,
                    tx, ty, image_width, image_height);
    } else if (strcmp(mode, "center") == 0) {
      /* Original size, centered, rest black. */
      memset(data, 0, size);
      int dx = (width - image_width) / 2;
      int dy = (height - image_height) / 2;
      blit_rect(data, width, height, image_data, image_width, image_height, dx,
                dy, image_width, image_height);
    } else {
      /* fill (default): stretch to the whole screen. */
      blit_rect(data, width, height, image_data, image_width, image_height, 0,
                0, width, height);
    }
  } else {
    /* Fallback: dark gray */
    uint32_t color = 0xFF333333;
    for (int i = 0; i < width * height; i++) {
      data[i] = color;
    }
  }

  struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
  struct wl_buffer *buffer = wl_shm_pool_create_buffer(
      pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);

  munmap(data, size);

  /* Track the buffer so it is freed once the compositor releases it. */
  struct zbg_buffer *zb = malloc(sizeof(*zb));
  if (zb) {
    zb->buffer = buffer;
    wl_list_insert(live_buffers.prev, &zb->link);
    zb->listener.release = buffer_release;
    wl_buffer_add_listener(buffer, &zb->listener, zb);
  }

  wl_surface_attach(surface, buffer, 0, 0);
  wl_surface_damage_buffer(surface, 0, 0, width, height);

  /* Request the next frame callback to throttle chained redraws. */
  if (frame_cb)
    wl_callback_destroy(frame_cb);
  frame_cb = wl_surface_frame(surface);
  wl_callback_add_listener(frame_cb, &frame_listener, NULL);
  frame_pending = 1;

  wl_surface_commit(surface);
}

static void layer_surface_configure(void *data,
                                    struct zwlr_layer_surface_v1 *lsurface,
                                    uint32_t serial, uint32_t w, uint32_t h) {
  (void)data;
  zwlr_layer_surface_v1_ack_configure(lsurface, serial);
  if (width != (int)w || height != (int)h) {
    width = w;
    height = h;
    needs_redraw = 1;
    if (!frame_pending)
      draw_frame();
  }
}

static void layer_surface_closed(void *data,
                                 struct zwlr_layer_surface_v1 *lsurface) {
  (void)data;
  (void)lsurface;
  running = 0;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
    .configure = layer_surface_configure,
    .closed = layer_surface_closed,
};

/** Create the background layer surface; no-op until an output is present. */
static void create_layer_surface(void) {
  if (surface_created || !compositor || !layer_shell || !output)
    return;

  surface = wl_compositor_create_surface(compositor);
  layer_surface = zwlr_layer_shell_v1_get_layer_surface(
      layer_shell, surface, output, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
      "wallpaper");

  zwlr_layer_surface_v1_set_size(layer_surface, 0, 0);
  zwlr_layer_surface_v1_set_anchor(layer_surface,
                                   ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                       ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                       ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                       ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
  zwlr_layer_surface_v1_set_exclusive_zone(layer_surface, -1);

  zwlr_layer_surface_v1_add_listener(layer_surface, &layer_surface_listener,
                                     NULL);
  wl_surface_commit(surface);
  surface_created = 1;
}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *interface, uint32_t version) {
  (void)data;
  if (strcmp(interface, wl_compositor_interface.name) == 0) {
    /* Cap at the version this client actually uses (4: damage_buffer). */
    uint32_t v = version < 4 ? version : 4;
    compositor = wl_registry_bind(reg, name, &wl_compositor_interface, v);
  } else if (strcmp(interface, wl_shm_interface.name) == 0) {
    shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
  } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
    layer_shell =
        wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
  } else if (strcmp(interface, wl_output_interface.name) == 0) {
    if (!output) {
      output = wl_registry_bind(reg, name, &wl_output_interface, 1);
      /* Deferred surface creation (M5): wait for an output if none yet. */
      create_layer_surface();
    }
  }
}

static void registry_global_remove(void *data, struct wl_registry *reg,
                                   uint32_t name) {
  (void)data;
  (void)reg;
  (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void send_reload_signal(void) {
  FILE *f = fopen(pid_path, "r");
  if (!f) {
    fprintf(stderr, "zbg: No running instance found\n");
    return;
  }
  pid_t pid;
  if (fscanf(f, "%d", &pid) == 1) {
    if (kill(pid, SIGUSR1) == 0) {
      printf("zbg: Sent reload signal to PID %d\n", pid);
    } else {
      perror("zbg: Failed to send signal");
    }
  }
  fclose(f);
}

static int load_image(const char *path) {
  int channels;
  /* Force RGBA (4 channels) */
  image_data = stbi_load(path, &image_width, &image_height, &channels, 4);
  if (!image_data) {
    fprintf(stderr, "zbg: Failed to load image: %s\n", path);
    return -1;
  }
  fprintf(stderr, "zbg: Loaded image %dx%d from %s\n", image_width,
          image_height, path);
  return 0;
}

static void remove_pidfile(void) { unlink(pid_path); }

int main(int argc, char *argv[]) {
  if (argc < 2) {
    fprintf(stderr, "Usage: zbg <image_path> [fill|fit|tile|center] | reload\n");
    return 1;
  }

  if (strcmp(argv[1], "reload") == 0) {
    send_reload_signal();
    return 0;
  }

  image_path = argv[1];
  if (argc >= 3)
    mode = argv[2];

  wl_list_init(&live_buffers);

  /* Load the image */
  if (load_image(image_path) < 0) {
    fprintf(stderr, "zbg: Continuing with solid color fallback\n");
  }

  signal(SIGUSR1, handle_sigusr1);

  /* pid file lives in the per-user XDG_RUNTIME_DIR (0700), safe from
   * third-party symlinks; the new instance truncates it via "w". */
  const char *rt = getenv("XDG_RUNTIME_DIR");
  if (!rt)
    rt = "/tmp";
  snprintf(pid_path, sizeof(pid_path), "%s/zbg.pid", rt);
  FILE *f = fopen(pid_path, "w");
  if (f) {
    fprintf(f, "%d", getpid());
    fclose(f);
  }
  atexit(remove_pidfile);

  display = wl_display_connect(NULL);
  if (!display) {
    fprintf(stderr, "zbg: Failed to connect to Wayland display\n");
    return 1;
  }

  registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &registry_listener, NULL);
  wl_display_roundtrip(display);

  if (!compositor || !shm || !layer_shell) {
    fprintf(stderr, "zbg: Missing required Wayland interfaces\n");
    wl_display_disconnect(display);
    return 1;
  }

  /* Create the surface now if an output is already present; otherwise the
   * registry listener creates it as soon as an output shows up (M5). */
  create_layer_surface();
  wl_display_roundtrip(display);
  if (surface_created && !frame_pending)
    draw_frame();

  while (running && wl_display_dispatch(display) != -1) {
    if (reload_requested) {
      reload_requested = 0;
      if (image_data)
        stbi_image_free(image_data);
      load_image(image_path);
      needs_redraw = 1;
      if (!frame_pending)
        draw_frame();
    }
  }

  /* Cleanup */
  if (image_data)
    stbi_image_free(image_data);
  if (layer_surface)
    zwlr_layer_surface_v1_destroy(layer_surface);
  if (surface)
    wl_surface_destroy(surface);
  destroy_all_buffers();
  wl_display_disconnect(display);

  return 0;
}
