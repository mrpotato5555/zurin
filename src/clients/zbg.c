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

static int width = 0, height = 0;
static int running = 1;
static char *image_path = NULL;

// Image data
static unsigned char *image_data = NULL;
static int image_width = 0, image_height = 0;

static void handle_sigusr1(int sig) {
  (void)sig;
  // Could reload image here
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

static void layer_surface_configure(void *data,
                                    struct zwlr_layer_surface_v1 *lsurface,
                                    uint32_t serial, uint32_t w, uint32_t h) {
  (void)data;
  width = w;
  height = h;
  zwlr_layer_surface_v1_ack_configure(lsurface, serial);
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
    // Scale image to fill screen (simple nearest-neighbor)
    for (int y = 0; y < height; y++) {
      int src_y = y * image_height / height;
      if (src_y >= image_height)
        src_y = image_height - 1;

      for (int x = 0; x < width; x++) {
        int src_x = x * image_width / width;
        if (src_x >= image_width)
          src_x = image_width - 1;

        int src_idx = (src_y * image_width + src_x) * 4;
        unsigned char r = image_data[src_idx];
        unsigned char g = image_data[src_idx + 1];
        unsigned char b = image_data[src_idx + 2];
        unsigned char a = image_data[src_idx + 3];

        // ARGB format for Wayland
        data[y * width + x] = (a << 24) | (r << 16) | (g << 8) | b;
      }
    }
  } else {
    // Fallback: dark gray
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

  wl_surface_attach(surface, buffer, 0, 0);
  wl_surface_damage_buffer(surface, 0, 0, width, height);
  wl_surface_commit(surface);
}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *interface, uint32_t version) {
  (void)data;
  (void)version;
  if (strcmp(interface, wl_compositor_interface.name) == 0) {
    compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
  } else if (strcmp(interface, wl_shm_interface.name) == 0) {
    shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
  } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
    layer_shell =
        wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
  } else if (strcmp(interface, wl_output_interface.name) == 0) {
    if (!output)
      output = wl_registry_bind(reg, name, &wl_output_interface, 1);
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
  FILE *f = fopen("/tmp/zbg.pid", "r");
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
  // Force RGBA (4 channels)
  image_data = stbi_load(path, &image_width, &image_height, &channels, 4);
  if (!image_data) {
    fprintf(stderr, "zbg: Failed to load image: %s\n", path);
    return -1;
  }
  fprintf(stderr, "zbg: Loaded image %dx%d from %s\n", image_width,
          image_height, path);
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc < 2) {
    fprintf(stderr, "Usage: zbg <image_path> | reload\n");
    return 1;
  }

  if (strcmp(argv[1], "reload") == 0) {
    send_reload_signal();
    return 0;
  }

  image_path = argv[1];

  // Load the image
  if (load_image(image_path) < 0) {
    fprintf(stderr, "zbg: Continuing with solid color fallback\n");
  }

  signal(SIGUSR1, handle_sigusr1);

  FILE *f = fopen("/tmp/zbg.pid", "w");
  if (f) {
    fprintf(f, "%d", getpid());
    fclose(f);
  }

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
    return 1;
  }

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
  wl_display_roundtrip(display);

  draw_frame();

  while (running && wl_display_dispatch(display) != -1) {
    // Event loop
  }

  // Cleanup
  if (image_data) {
    stbi_image_free(image_data);
  }
  unlink("/tmp/zbg.pid");
  zwlr_layer_surface_v1_destroy(layer_surface);
  wl_surface_destroy(surface);
  wl_display_disconnect(display);

  return 0;
}
