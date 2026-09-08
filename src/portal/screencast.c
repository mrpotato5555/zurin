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
  (void)data;
  (void)id;
  (void)permissions;
  (void)type;
  (void)version;
  (void)props;
}

static const struct pw_registry_events registry_events = {
    .version = PW_VERSION_REGISTRY_EVENTS,
    .global = registry_event_global,
};

static int pw_loop_handler(int fd, uint32_t mask, void *data) {
  PortalManager *pm = data;
  (void)fd;
  (void)mask;

  int res = pw_loop_iterate(pm->pw_loop, 0);
  if (res < 0) {
    fprintf(stderr, "Portal: pw_loop_iterate failed: %s\n", strerror(-res));
  }
  return 0;
}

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

  int fd = pw_loop_get_fd(pm->pw_loop);
  if (fd < 0) {
    fprintf(stderr, "Portal: Failed to get pw_loop fd\n");
    return -1;
  }

  pm->pw_src =
      wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE, pw_loop_handler, pm);
  if (!pm->pw_src) {
    fprintf(stderr, "Portal: Failed to register pw_loop event source\n");
    return -1;
  }

  return 0;
}

static void on_stream_state_changed(void *data, enum pw_stream_state old,
                                    enum pw_stream_state state,
                                    const char *error) {
  struct Session *session = data;
  (void)old;

  if (state == PW_STREAM_STATE_STREAMING || state == PW_STREAM_STATE_PAUSED) {
    if (session->node_id == SPA_ID_INVALID || session->node_id == 0) {
      session->node_id = pw_stream_get_node_id(session->stream);

      reply_session_start(session);
    }
  }

  if (state == PW_STREAM_STATE_ERROR) {
    fprintf(stderr, "Portal: Stream error: %s\n", error ? error : "unknown");
    /* Fail closed: never leave the pending Start request unanswered. */
    if (session->start_msg) {
      sd_bus_reply_method_errorf(session->start_msg, SD_BUS_ERROR_FAILED,
                                 "Stream error");
      sd_bus_message_unref(session->start_msg);
      session->start_msg = NULL;
      portal_bus_update();
    }
  }
}

static void on_stream_param_changed(void *data, uint32_t id,
                                    const struct spa_pod *param) {
  struct Session *session = data;

  if (param == NULL || id != SPA_PARAM_Format)
    return;

  struct spa_video_info_raw info = {0};
  if (spa_format_video_raw_parse(param, &info) < 0) {
    fprintf(stderr, "Portal: Failed to parse negotiated format\n");
    return;
  }

  session->width = info.size.width;
  session->height = info.size.height;
  session->format = info.format;

  session->stride = session->width * 4;

  if (id == SPA_PARAM_Format) {
    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1];

    params[0] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 8),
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

  /* Mark the buffer unarmed up front: on a mid-way failure the remove
   * callback must not munmap/close stale or zeroed descriptors. */
  d[0].type = SPA_DATA_MemFd;
  d[0].flags = SPA_DATA_FLAG_READWRITE;
  d[0].fd = -1;
  d[0].mapoffset = 0;
  d[0].maxsize = 0;
  d[0].data = NULL;

  uint32_t size = session->stride * session->height;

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

  d[0].fd = fd;
  d[0].maxsize = size;
  d[0].data = map;
}

static void on_stream_remove_buffer(void *data, struct pw_buffer *buffer) {
  (void)data;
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

/** Buffer + param bundle used for stream format negotiation. */
struct stream_params {
  uint8_t buffer[1024];
  struct spa_pod_builder b;
  const struct spa_pod *params[3];
};

/** Build the stream params for the given size (recomputes the stride). */
static int build_stream_params(struct Session *s, struct stream_params *sp,
                               uint32_t width, uint32_t height) {
  s->stride = width * 4;
  sp->b = SPA_POD_BUILDER_INIT(sp->buffer, sizeof(sp->buffer));

  sp->params[0] = spa_pod_builder_add_object(
      &sp->b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
      SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
      SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
      SPA_POD_Id(s->format), SPA_FORMAT_VIDEO_size,
      SPA_POD_Rectangle(&SPA_RECTANGLE(width, height)),
      SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(30, 1)));

  sp->params[1] = spa_pod_builder_add_object(
      &sp->b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
      SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size,
      SPA_POD_Int(sizeof(struct spa_meta_header)));

  sp->params[2] = spa_pod_builder_add_object(
      &sp->b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
      SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 8),
      SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size,
      SPA_POD_Int(s->stride * height), SPA_PARAM_BUFFERS_stride,
      SPA_POD_Int(s->stride), SPA_PARAM_BUFFERS_dataType,
      SPA_POD_Int(1 << SPA_DATA_MemFd));

  return 3;
}

/** Captured window destroyed while casting: end the session stream. */
static void on_window_destroy(struct wl_listener *listener, void *data) {
  struct Session *session = wl_container_of(listener, session, window_destroy);
  (void)data;

  fprintf(stderr, "Portal: Captured window destroyed, ending session %s\n",
          session->id);

  session->state = SESSION_CLOSED;
  session->window = NULL;
  session->output = NULL;

  if (!wl_list_empty(&session->output_commit.link)) {
    wl_list_remove(&session->output_commit.link);
    wl_list_init(&session->output_commit.link);
  }
  if (!wl_list_empty(&session->window_destroy.link)) {
    wl_list_remove(&session->window_destroy.link);
    wl_list_init(&session->window_destroy.link);
  }

  if (session->stream) {
    pw_stream_destroy(session->stream);
    session->stream = NULL;
  }

  if (session->start_msg) {
    sd_bus_reply_method_errorf(session->start_msg, SD_BUS_ERROR_FAILED,
                               "Captured window destroyed");
    sd_bus_message_unref(session->start_msg);
    session->start_msg = NULL;
  }

  /* The selection may still be pending (persist menu after a pick):
   * answer it and stop any running consent menu/pick flow. */
  portal_consent_abort(session);
}

/** Capture output destroyed: always detach the listeners (a later
 * wl_list_remove on the freed output would corrupt memory); end the
 * session when the output itself was the capture source. */

/** Re-point the session's commit/destroy listeners at the given output
 *  (removes any previously armed ones first; no double add). */
static void on_output_commit(struct wl_listener *listener, void *data);
static void on_output_destroy(struct wl_listener *listener, void *data);

static void session_watch_output(struct Session *s, struct wlr_output *output) {
  if (!wl_list_empty(&s->output_commit.link)) {
    wl_list_remove(&s->output_commit.link);
    wl_list_init(&s->output_commit.link);
  }
  if (!wl_list_empty(&s->output_destroy.link)) {
    wl_list_remove(&s->output_destroy.link);
    wl_list_init(&s->output_destroy.link);
  }
  s->output = output;
  s->output_commit.notify = on_output_commit;
  wl_signal_add(&output->events.commit, &s->output_commit);
  s->output_destroy.notify = on_output_destroy;
  wl_signal_add(&output->events.destroy, &s->output_destroy);
}
static void on_output_destroy(struct wl_listener *listener, void *data) {
  struct Session *session = wl_container_of(listener, session, output_destroy);
  (void)data;

  fprintf(stderr, "Portal: Captured output destroyed, session %s\n",
          session->id);

  /* A window capture is not tied to one output: if the window still lives
   * on another monitor, follow it there instead of freezing (the commit
   * listener was on the destroyed output and nothing else would re-arm
   * it). Otherwise just detach the listeners. */
  Client *w = NULL;
  if (session->source == SOURCE_WINDOW && session->window) {
    w = session->window;
    if (w->mon && w->mon->wlr_output && w->mon->wlr_output != session->output) {
      session_watch_output(session, w->mon->wlr_output);
      return;
    }
  }

  if (!wl_list_empty(&session->output_commit.link)) {
    wl_list_remove(&session->output_commit.link);
    wl_list_init(&session->output_commit.link);
  }
  if (!wl_list_empty(&session->output_destroy.link)) {
    wl_list_remove(&session->output_destroy.link);
    wl_list_init(&session->output_destroy.link);
  }
  session->output = NULL;

  if (session->source == SOURCE_OUTPUT) {
    session->state = SESSION_CLOSED;

    if (session->stream) {
      pw_stream_destroy(session->stream);
      session->stream = NULL;
    }

    if (session->start_msg) {
      sd_bus_reply_method_errorf(session->start_msg, SD_BUS_ERROR_FAILED,
                                 "Captured output destroyed");
      sd_bus_message_unref(session->start_msg);
      session->start_msg = NULL;
    }

    portal_consent_abort(session);
  }
}

/** Track destruction of the picked window (called at pick time, before
 * Start, so the session never holds a dangling Client pointer). */
void portal_watch_window(struct Session *s, void *window) {
  struct wlr_surface *surface;

  if (!window)
    return;
  surface = client_surface(window);
  if (!surface)
    return;
  if (!wl_list_empty(&s->window_destroy.link))
    wl_list_remove(&s->window_destroy.link);
  s->window_destroy.notify = on_window_destroy;
  wl_signal_add(&surface->events.destroy, &s->window_destroy);
}

static void on_output_commit(struct wl_listener *listener, void *data) {
  struct Session *session = wl_container_of(listener, session, output_commit);
  struct wlr_output_event_commit *event = data;

  if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) {
    return;
  }

  struct wlr_buffer *buffer = event->state->buffer;
  if (!buffer) {
    fprintf(stderr,
            "Portal: Output commit has buffer flag but buffer is NULL\n");
    return;
  }

  /* Compute the crop and renegotiate the stream when the captured size
   * changes. src_box is in buffer (pixel) coordinates of the committed
   * texture; session->width/height/stride must always match it. */
  struct wlr_box src_box = {0};
  if (session->source == SOURCE_WINDOW && session->window) {
    Client *w = session->window;
    if (!w->mon || !w->mon->wlr_output)
      return; /* window not on any monitor: nothing sensible to crop */

    /* The window moved to another monitor: follow it, otherwise the commit
     * listener stays on the old output and the frames freeze. */
    if (w->mon->wlr_output != session->output) {
      session_watch_output(session, w->mon->wlr_output);
      return; /* first frame arrives on the new output's next commit */
    }

    double scale = w->mon->wlr_output->scale;
    struct wlr_box g = w->geom;
    uint32_t ww = (uint32_t)lround(g.width * scale);
    uint32_t hh = (uint32_t)lround(g.height * scale);
    if (ww == 0 || hh == 0)
      return;
    if (ww != session->width || hh != session->height) {
      struct stream_params sp;
      build_stream_params(session, &sp, ww, hh);
      session->width = ww;
      session->height = hh;
      pw_stream_update_params(session->stream, sp.params, 3);
      return;
    }
    /* c->geom is in layout coords; the texture is the monitor's buffer. */
    src_box.x = (int)lround((g.x - w->mon->m.x) * scale);
    src_box.y = (int)lround((g.y - w->mon->m.y) * scale);
    src_box.width = (int)ww;
    src_box.height = (int)hh;
  } else if (session->source == SOURCE_OUTPUT && session->output) {
    /* Output resized since the stream was negotiated: renegotiate before
     * reading the (larger) texture into the old, smaller buffer. */
    uint32_t bw = (uint32_t)buffer->width, bh = (uint32_t)buffer->height;
    if (bw != session->width || bh != session->height) {
      struct stream_params sp;
      build_stream_params(session, &sp, bw, bh);
      session->width = bw;
      session->height = bh;
      pw_stream_update_params(session->stream, sp.params, 3);
      return;
    }
    src_box.x = 0;
    src_box.y = 0;
    src_box.width = (int)bw;
    src_box.height = (int)bh;
  } else {
    return; /* no usable source */
  }

  /* Crop outside the texture: wlroots would reject the read, and a clamped
   * read would leave stale rows in the frame — skip this buffer instead. */
  if (src_box.x < 0 || src_box.y < 0 || src_box.width <= 0 ||
      src_box.height <= 0 || src_box.x + src_box.width > buffer->width ||
      src_box.y + src_box.height > buffer->height) {
    fprintf(stderr, "Portal: Crop %dx%d@%d,%d outside %dx%d buffer, skipping\n",
            src_box.width, src_box.height, src_box.x, src_box.y,
            buffer->width, buffer->height);
    return;
  }

  struct pw_buffer *pw_buf = pw_stream_dequeue_buffer(session->stream);
  if (!pw_buf) {
    return;
  }

  struct spa_buffer *spa_buf = pw_buf->buffer;
  if (!spa_buf->datas[0].data) {
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  /* Stale buffer from before a resize renegotiation: skip this frame. */
  if ((uint64_t)spa_buf->datas[0].maxsize <
      (uint64_t)session->stride * session->height) {
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  void *dst = spa_buf->datas[0].data;
  uint32_t stride = session->stride;

  struct wlr_texture *texture = wlr_texture_from_buffer(drw, buffer);
  if (!texture) {
    fprintf(stderr, "Portal: Failed to create texture from buffer\n");
    spa_buf->datas[0].chunk->size = 0;
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  struct wlr_texture_read_pixels_options opts = {
      .data = dst,
      .stride = stride,
      .format = DRM_FORMAT_XBGR8888,
      .src_box = src_box,
  };

  if (session->format == SPA_VIDEO_FORMAT_RGBA) {
    opts.format = DRM_FORMAT_ABGR8888;
  } else if (session->format == SPA_VIDEO_FORMAT_BGRx) {
    opts.format = DRM_FORMAT_XRGB8888;
  }

  bool ok = wlr_texture_read_pixels(texture, &opts);
  wlr_texture_destroy(texture);

  if (!ok) {
    fprintf(stderr, "Portal: wlr_texture_read_pixels failed\n");
    spa_buf->datas[0].chunk->size = 0;
    pw_stream_queue_buffer(session->stream, pw_buf);
    return;
  }

  spa_buf->datas[0].chunk->offset = 0;
  spa_buf->datas[0].chunk->size = session->height * stride;
  spa_buf->datas[0].chunk->stride = stride;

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

  if (session->source == SOURCE_NONE)
    return -1;

  if (session->source == SOURCE_WINDOW) {
    Client *w = session->window;
    if (!w || !w->mon || !w->mon->wlr_output)
      return -1;
    session->output = w->mon->wlr_output;
    double scale = w->mon->wlr_output->scale;
    struct wlr_box g = w->geom;
    session->width = (uint32_t)lround(g.width * scale);
    session->height = (uint32_t)lround(g.height * scale);
    fprintf(stderr, "Portal: Capturing window %p (%ux%u on %s)\n",
            (void *)w, session->width, session->height, session->output->name);
  } else if (session->output) {
    session->width = session->output->width;
    session->height = session->output->height;
    fprintf(stderr, "Portal: Capturing output %s (%ux%u)\n",
            session->output->name, session->width, session->height);
  } else {
    Monitor *m = selmon;
    if (m && m->wlr_output) {
      session->output = m->wlr_output;
      session->width = session->output->width;
      session->height = session->output->height;
      fprintf(stderr, "Portal: Capturing output %s (%ux%u)\n",
              session->output->name, session->width, session->height);
    } else {
      fprintf(stderr, "Portal: No output found, using default 1920x1080\n");
      session->width = 1920;
      session->height = 1080;
    }
  }

  session->stride = session->width * 4;
  session->format = SPA_VIDEO_FORMAT_RGBA;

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

  struct stream_params sp;
  int n = build_stream_params(session, &sp, session->width, session->height);

  int res =
      pw_stream_connect(session->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                        PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS |
                            PW_STREAM_FLAG_ALLOC_BUFFERS,
                        sp.params, n);

  if (res < 0) {
    fprintf(stderr, "Portal: Failed to connect stream: %s\n", strerror(-res));
    /* Don't leak the stream (and its armed listener) — the session stays
     * SELECTED and the client may retry Start. */
    pw_stream_destroy(session->stream);
    session->stream = NULL;
    return -1;
  }

  if (session->output)
    session_watch_output(session, session->output);

  if (session->source == SOURCE_WINDOW && session->window) {
    if (!wl_list_empty(&session->window_destroy.link))
      wl_list_remove(&session->window_destroy.link);
    session->window_destroy.notify = on_window_destroy;
    wl_signal_add(&client_surface((Client *)session->window)->events.destroy,
                  &session->window_destroy);
  }

  fprintf(stderr, "Portal: Stream created, waiting for ready state...\n");

  return 0;
}