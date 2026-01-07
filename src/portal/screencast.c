#define _GNU_SOURCE
#include "../../include/zurin.h"
#include <drm_fourcc.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>
#include <zurin.h>

extern struct wlr_renderer *drw;
#include "portal.h"
#include <errno.h>
#include <fcntl.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wlr/render/wlr_renderer.h>

static void registry_event_global(void *data, uint32_t id, uint32_t permissions,
                                  const char *type, uint32_t version,
                                  const struct spa_dict *props) {
  /* We can use this to find nodes if we needed to connect to specific ones,
   * but we are a producer, so we create our own nodes. */
}

static const struct pw_registry_events registry_events = {
    .version = PW_VERSION_REGISTRY_EVENTS,
    .global = registry_event_global,
};

static int pw_loop_handler(int fd, uint32_t mask, void *data) {
  PortalManager *pm = data;
  /* Log removed for performance */

  int res = pw_loop_iterate(pm->pw_loop, 0);
  if (res < 0) {
    fprintf(stderr, "Portal: pw_loop_iterate failed: %s\n", strerror(-res));
  }
  return 0;
}

/* Timer removed */

int init_screencast(PortalManager *pm, struct wl_event_loop *loop) {
  pm->pw_loop = pw_loop_new(NULL);
  if (!pm->pw_loop) {
    fprintf(stderr, "Portal: Failed to create PipeWire loop\n");
    return -1;
  }

  pm->pw_context = pw_context_new(pm->pw_loop, NULL, 0);
  if (!pm->pw_context) {
    fprintf(stderr, "Portal: Failed to create PipeWire context\n");
    return -1;
  }

  pm->pw_core = pw_context_connect(pm->pw_context, NULL, 0);
  if (!pm->pw_core) {
    fprintf(stderr, "Portal: Failed to connect to PipeWire core\n");
    return -1;
  }

  struct pw_registry *registry =
      pw_core_get_registry(pm->pw_core, PW_VERSION_REGISTRY, 0);
  pw_registry_add_listener(registry, &pm->pw_registry_listener,
                           &registry_events, pm);

  /* Hook up PipeWire loop to Wayland event loop */
  int fd = pw_loop_get_fd(pm->pw_loop);

  /* Log removed */

  if (fd >= 0) {
    wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE, pw_loop_handler, pm);
  } else {
    fprintf(stderr, "Portal: Failed to get pw_loop fd\n");
  }

  return 0;
}

/* Stream events */
static void on_stream_state_changed(void *data, enum pw_stream_state old,
                                    enum pw_stream_state state,
                                    const char *error) {
  struct Session *session = data;
  /* File logging */

  if (state == PW_STREAM_STATE_STREAMING || state == PW_STREAM_STATE_PAUSED) {
    if (session->node_id == SPA_ID_INVALID || session->node_id == 0) {
      session->node_id = pw_stream_get_node_id(session->stream);

      /* Send delayed DBus reply if pending */
      reply_session_start(session);
    }
  }

  if (state == PW_STREAM_STATE_ERROR) {
    fprintf(stderr, "Portal: Stream error: %s\n", error ? error : "unknown");
  }
}

static void on_stream_param_changed(void *data, uint32_t id,
                                    const struct spa_pod *param) {
  struct Session *session = data;

  FILE *f = fopen("/tmp/zurin-portal.log", "a");
  if (f) {
    fprintf(f, "Session %s: Stream param changed: %d\n", session->id, id);
    fclose(f);
  }

  if (param == NULL || id != SPA_PARAM_Format)
    return;

  /* Parse the negotiated format */
  struct spa_video_info_raw info = {0};
  if (spa_format_video_raw_parse(param, &info) < 0) {
    fprintf(stderr, "Portal: Failed to parse negotiated format\n");
    return;
  }

  session->width = info.size.width;
  session->height = info.size.height;
  session->format = info.format;
  /* Stride might need to be aligned, but usually 4 * width is safe for simple
   * formats */
  session->stride = session->width * 4;

  FILE *f2 = fopen("/tmp/zurin-portal.log", "a");
  if (f2) {
    fprintf(f2, "Session %s: Format negotiated: %dx%d (stride: %d)\n",
            session->id, session->width, session->height, session->stride);
    fclose(f2);
  }

  /* Configure buffers - only when format (id=4) is negotiated */
  if (id == SPA_PARAM_Format) {
    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1];

    params[0] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 64),
        SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size,
        SPA_POD_Int(session->stride * session->height),
        SPA_PARAM_BUFFERS_stride, SPA_POD_Int(session->stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_Int(1 << SPA_DATA_MemFd));

    pw_stream_update_params(session->stream, params, 1);
  }
}

static void on_stream_add_buffer(void *data, struct pw_buffer *buffer) {
  struct Session *session = data;
  struct spa_buffer *buf = buffer->buffer;
  struct spa_data *d = buf->datas;

  uint32_t size = session->stride * session->height;

  /* Create a memfd for the buffer */
  int fd = memfd_create("zurin-screenshare", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (fd < 0) {
    fprintf(stderr, "Portal: memfd_create failed: %s\n", strerror(errno));
    return;
  }

  if (ftruncate(fd, size) < 0) {
    fprintf(stderr, "Portal: ftruncate failed: %s\n", strerror(errno));
    close(fd);
    return;
  }

  void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    fprintf(stderr, "Portal: mmap failed: %s\n", strerror(errno));
    close(fd);
    return;
  }

  FILE *f = fopen("/tmp/zurin-portal.log", "a");
  if (f) {
    fprintf(f, "Session %s: Allocated buffer fd=%d size=%u map=%p\n",
            session->id, fd, size, map);
    fclose(f);
  }

  d[0].type = SPA_DATA_MemFd;
  d[0].flags = SPA_DATA_FLAG_READWRITE;
  d[0].fd = fd;
  d[0].mapoffset = 0;
  d[0].maxsize = size;
  d[0].data = map;
}

static void on_stream_remove_buffer(void *data, struct pw_buffer *buffer) {
  (void)data; /* unused */
  struct spa_buffer *buf = buffer->buffer;
  struct spa_data *d = buf->datas;

  if (d[0].data) {
    munmap(d[0].data, d[0].maxsize);
  }
  if (d[0].fd >= 0) {
    close(d[0].fd);
  }
  d[0].data = NULL;
  d[0].fd = -1;
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_stream_state_changed,
    .param_changed = on_stream_param_changed,
    .add_buffer = on_stream_add_buffer,
    .remove_buffer = on_stream_remove_buffer,
};

/* Timer driving is replaced by event driving */

static void on_output_commit(struct wl_listener *listener, void *data) {
  struct Session *session = wl_container_of(listener, session, output_commit);
  struct wlr_output_event_commit *event = data;

  /* Check if we have a new buffer to capture */
  /* Log every commit for debugging */

  if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) {
    return;
  }

  struct wlr_buffer *buffer = event->state->buffer;
  if (!buffer) {
    fprintf(stderr,
            "Portal: Output commit has buffer flag but buffer is NULL\n");
    return;
  }

  /* Rate limit based on timestamp or just capture every frame */
  /* For now, capture every frame committed */

  struct pw_buffer *pw_buf = pw_stream_dequeue_buffer(session->stream);
  if (!pw_buf) {
    /* No buffers available, skip frame */
    return;
  }

  struct spa_buffer *spa_buf = pw_buf->buffer;
  if (!spa_buf->datas[0].data) {
    /* Should be mapped */
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  void *dst = spa_buf->datas[0].data;
  /* Use session stride, as buffer stride might not be set yet */
  uint32_t stride = session->stride;

  /* Create texture from buffer to read pixels */
  struct wlr_texture *texture = wlr_texture_from_buffer(drw, buffer);
  if (!texture) {
    fprintf(stderr, "Portal: Failed to create texture from buffer\n");
    spa_buf->datas[0].chunk->size = 0;
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  /* Read pixels */
  /* Note: This is a blocking CPU readback. I should use DMABuf export if
   * supported */
  struct wlr_texture_read_pixels_options opts = {
      .data = dst,
      .stride = stride,
      .format = DRM_FORMAT_XBGR8888,
  };

  if (session->format == SPA_VIDEO_FORMAT_RGBA) {
    opts.format = DRM_FORMAT_ABGR8888;
  } else if (session->format == SPA_VIDEO_FORMAT_BGRx) {
    opts.format = DRM_FORMAT_XRGB8888;
  }

  /* Handle stride mismatch if necessary, or let wlr handle it */
  bool ok = wlr_texture_read_pixels(texture, &opts);
  wlr_texture_destroy(texture);

  if (!ok) {
    fprintf(stderr, "Portal: wlr_texture_read_pixels failed\n");
    spa_buf->datas[0].chunk->size = 0;
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  /* Update buffer info */
  spa_buf->datas[0].chunk->offset = 0;
  spa_buf->datas[0].chunk->size = session->height * stride;
  spa_buf->datas[0].chunk->stride = stride;

  /* Add metadata */
  struct spa_meta_header *h;
  if ((h = spa_buffer_find_meta_data(spa_buf, SPA_META_Header, sizeof(*h)))) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    h->pts = SPA_TIMESPEC_TO_NSEC(&now);
    h->flags = 0;
    h->seq = session->seq++;
    h->dts_offset = 0;
  }

  pw_stream_queue_buffer(session->stream, pw_buf);
}

int start_screencast(struct Session *session) {
  fprintf(stderr, "Portal: Creating stream for session %s\n", session->id);

  PortalManager *pm = session->pm;

  /* Find output */
  Monitor *m = selmon; /* Use selected monitor from main compositor */
  if (m && m->wlr_output) {
    session->output = m->wlr_output;
    session->width = session->output->width;
    session->height = session->output->height;
    fprintf(stderr, "Portal: Capturing output %s (%ux%u)\n",
            session->output->name, session->width, session->height);
  } else {
    /* Fallback defaults */
    fprintf(stderr, "Portal: No output found, using default 1920x1080\n");
    session->width = 1920;
    session->height = 1080;
  }

  session->stride = session->width * 4;
  /* Use DRM format compatible with wlroots (usually ARGB8888 which maps to
   * BGRx/BGRA in PipeWire terms) */
  session->format = SPA_VIDEO_FORMAT_RGBA; /* Default */

  /* Create stream */
  struct pw_properties *props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
      PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_MEDIA_CLASS, "Video/Source", NULL);

  session->stream = pw_stream_new(pm->pw_core, "zurin-screencast", props);
  if (!session->stream) {
    fprintf(stderr, "Portal: Failed to create stream\n");
    return -1;
  }

  pw_stream_add_listener(session->stream, &session->stream_listener,
                         &stream_events, session);

  /* Build format */
  uint8_t buffer[1024];
  struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));

  const struct spa_pod *params[3];
  params[0] = spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
      SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
      SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
      SPA_POD_Id(session->format), SPA_FORMAT_VIDEO_size,
      SPA_POD_Rectangle(&SPA_RECTANGLE(session->width, session->height)),
      SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(30, 1)));

  /* Enable Metadata */
  params[1] = spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
      SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size,
      SPA_POD_Int(sizeof(struct spa_meta_header)));

  /* Enable Buffers */
  params[2] = spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
      SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 64),
      SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size,
      SPA_POD_Int(session->stride * session->height), SPA_PARAM_BUFFERS_stride,
      SPA_POD_Int(session->stride), SPA_PARAM_BUFFERS_dataType,
      SPA_POD_Int(1 << SPA_DATA_MemFd));

  /* Connect stream */
  /* ALLOC_BUFFERS tells PipeWire to allocate buffers, which we then configure
   * in add_buffer */
  int res =
      pw_stream_connect(session->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                        PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS |
                            PW_STREAM_FLAG_ALLOC_BUFFERS,
                        params, 3);

  if (res < 0) {
    fprintf(stderr, "Portal: Failed to connect stream: %s\n", strerror(-res));
    return -1;
  }

  /* Listen to output commit */
  if (session->output) {
    session->output_commit.notify = on_output_commit;
    wl_signal_add(&session->output->events.commit, &session->output_commit);
  }

  fprintf(stderr, "Portal: Stream created, waiting for ready state...\n");

  FILE *f = fopen("/tmp/zurin-portal.log", "a");
  if (f) {
    fprintf(f, "Session %s: Stream connected, waiting for state change\n",
            session->id);
    fclose(f);
  }

  return 0;
}
