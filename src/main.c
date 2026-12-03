

/**
 * @file main.c
 * @brief Compositor entry point and initialization
 *
 * Contains setup(), run(), cleanup() and main() functions for initializing
 * the Wayland display, wlroots backend, and event loop.
 */

#include "ipc.h"
#include "zurin.h"
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/un.h>

void commitpopup(struct wl_listener *listener, void *data);
void destroydragicon(struct wl_listener *listener, void *data);
void handlesig(int signo);

void cleanuplisteners(void);

void quit(const Arg *arg) { wl_display_terminate(dpy); }

static int config_watch_fd = -1;
static struct wl_event_source *config_watch_source = NULL;
static struct wl_event_source *config_reload_timer = NULL;

/** Debounced reload: fires 200ms after the last config filesystem event. */
static int handle_config_reload(void *data) {
  config_reload();
  config_reapply_all();
  printstatus();
  /* Reload the wallpaper only if its path or mode actually changed (the
   * conditional reload in wallpaper.c avoids flashing on unrelated saves). */
  reload_wallpaper();

  return 0;
}

static int handle_config_modify(int fd, uint32_t mask, void *data) {
  if (!(mask & WL_EVENT_READABLE))
    return 0;

  /* Drain the inotify queue; the event contents are irrelevant. */
  char buf[4096];
  while (read(fd, buf, sizeof(buf)) > 0)
    ;

  /* Coalesce bursts (atomic saves fire several events) into a single reload. */
  if (config_reload_timer)
    wl_event_source_timer_update(config_reload_timer, 200);

  return 0;
}
static pid_t child_pid = -1;

static struct wl_listener cursor_axis = {.notify = axisnotify};
static struct wl_listener cursor_button = {.notify = buttonpress};
static struct wl_listener cursor_frame = {.notify = cursorframe};
static struct wl_listener cursor_motion = {.notify = motionrelative};
static struct wl_listener cursor_motion_absolute = {.notify = motionabsolute};
static struct wl_listener gpu_reset = {.notify = gpureset};
static struct wl_listener layout_change = {.notify = updatemons};
static struct wl_listener new_idle_inhibitor = {.notify = createidleinhibitor};
static struct wl_listener new_input_device = {.notify = inputdevice};
static struct wl_listener new_virtual_keyboard = {.notify = virtualkeyboard};
static struct wl_listener new_virtual_pointer = {.notify = virtualpointer};
static struct wl_listener new_pointer_constraint = {
    .notify = createpointerconstraint};
static struct wl_listener new_output = {.notify = createmon};
static struct wl_listener new_xdg_toplevel = {.notify = createnotify};
static struct wl_listener new_xdg_popup = {.notify = createpopup};
static struct wl_listener new_xdg_decoration = {.notify = createdecoration};
static struct wl_listener new_layer_surface = {.notify = createlayersurface};
static struct wl_listener output_mgr_apply = {.notify = outputmgrapply};
static struct wl_listener output_mgr_test = {.notify = outputmgrtest};
static struct wl_listener output_power_mgr_set_mode = {.notify =
                                                           powermgrsetmode};
static struct wl_listener request_activate = {.notify = urgent};
static struct wl_listener request_cursor = {.notify = setcursor};
static struct wl_listener request_set_psel = {.notify = setpsel};
static struct wl_listener request_set_sel = {.notify = setsel};
static struct wl_listener request_set_cursor_shape = {.notify = setcursorshape};
static struct wl_listener request_start_drag = {.notify = requeststartdrag};
static struct wl_listener start_drag = {.notify = startdrag};
static struct wl_listener new_session_lock = {.notify = locksession};
static struct wl_listener session_active = {.notify = sessionactive};

#ifdef XWAYLAND
void activatex11(struct wl_listener *listener, void *data);
void associatex11(struct wl_listener *listener, void *data);
void configurex11(struct wl_listener *listener, void *data);
void createnotifyx11(struct wl_listener *listener, void *data);
void dissociatex11(struct wl_listener *listener, void *data);
void sethints(struct wl_listener *listener, void *data);
void xwaylandready(struct wl_listener *listener, void *data);
static struct wl_listener new_xwayland_surface = {.notify = createnotifyx11};
static struct wl_listener xwayland_ready = {.notify = xwaylandready};
#endif

void cleanup(void) {
  if (config_reload_timer) {
    wl_event_source_remove(config_reload_timer);
    config_reload_timer = NULL;
  }
  if (config_watch_source) {
    wl_event_source_remove(config_watch_source);
    config_watch_source = NULL;
  }
  if (config_watch_fd >= 0) {
    close(config_watch_fd);
    config_watch_fd = -1;
  }

  ipc_cleanup();
  portal_destroy();
  cleanuplisteners();
#ifdef XWAYLAND
  wlr_xwayland_destroy(xwayland);
  xwayland = NULL;
#endif
  /* Destroy client surfaces first: their unmap/destroy handlers run here and
   * remove nodes from the dwindle trees via c->dwindle_node. Freeing the
   * trees before this point would leave those pointers dangling. */
  wl_display_destroy_clients(dpy);
  dwindle_cleanup();
  if (child_pid > 0) {
    kill(-child_pid, SIGTERM);
    waitpid(child_pid, NULL, 0);
  }
  wlr_xcursor_manager_destroy(cursor_mgr);

  destroykeyboardgroup(&kb_group->destroy, NULL);

  wlr_backend_destroy(backend);

  wl_display_destroy(dpy);

  wlr_scene_node_destroy(&scene->tree.node);
}

void cleanuplisteners(void) {
  wl_list_remove(&cursor_axis.link);
  wl_list_remove(&cursor_button.link);
  wl_list_remove(&cursor_frame.link);
  wl_list_remove(&cursor_motion.link);
  wl_list_remove(&cursor_motion_absolute.link);
  wl_list_remove(&gpu_reset.link);
  wl_list_remove(&new_idle_inhibitor.link);
  wl_list_remove(&layout_change.link);
  wl_list_remove(&new_input_device.link);
  wl_list_remove(&new_virtual_keyboard.link);
  wl_list_remove(&new_virtual_pointer.link);
  wl_list_remove(&new_pointer_constraint.link);
  wl_list_remove(&new_output.link);
  wl_list_remove(&new_xdg_toplevel.link);
  wl_list_remove(&new_xdg_decoration.link);
  wl_list_remove(&new_xdg_popup.link);
  wl_list_remove(&new_layer_surface.link);
  wl_list_remove(&output_mgr_apply.link);
  wl_list_remove(&output_mgr_test.link);
  wl_list_remove(&output_power_mgr_set_mode.link);
  wl_list_remove(&request_activate.link);
  wl_list_remove(&request_cursor.link);
  wl_list_remove(&request_set_psel.link);
  wl_list_remove(&request_set_sel.link);
  wl_list_remove(&request_set_cursor_shape.link);
  wl_list_remove(&request_start_drag.link);
  wl_list_remove(&start_drag.link);
  wl_list_remove(&new_session_lock.link);
  if (session) /* listener só adicionado quando existe seat session */
    wl_list_remove(&session_active.link);
#ifdef XWAYLAND
  /* wlr_xwayland_create() pode ter falhado no arranque (ex.: sem Xwayland):
   * os listeners nunca foram adicionados e os links continuam {NULL,NULL}. */
  if (xwayland) {
    wl_list_remove(&new_xwayland_surface.link);
    wl_list_remove(&xwayland_ready.link);
  }
#endif
}

void handlesig(int signo) {
  if (signo == SIGCHLD)
    while (waitpid(-1, NULL, WNOHANG) > 0)
      ;
  else if (signo == SIGINT || signo == SIGTERM)
    quit(NULL);
}

void run(char *startup_cmd) {

  /* Remove a stale wayland-0 socket left by a crashed compositor.
   * Only unlink when nothing is listening on it (connect() refuses). */
  const char *rt_dir = getenv("XDG_RUNTIME_DIR");
  if (rt_dir) {
    char sockpath[108];
    snprintf(sockpath, sizeof(sockpath), "%s/wayland-0", rt_dir);
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd >= 0) {
      struct sockaddr_un sa = {.sun_family = AF_UNIX};
      strncpy(sa.sun_path, sockpath, sizeof(sa.sun_path) - 1);
      if (connect(sfd, (struct sockaddr *)&sa, sizeof(sa)) < 0 &&
          (errno == ECONNREFUSED || errno == ENOENT))
        unlink(sockpath);
      close(sfd);
    }
  }

  const char *socket = wl_display_add_socket_auto(dpy);
  if (!socket)
    die("startup: display_add_socket_auto");
  setenv("WAYLAND_DISPLAY", socket, 1);

  setenv("XDG_CURRENT_DESKTOP", "zurin", 1);
  setenv("XDG_SESSION_TYPE", "wayland", 1);
  setenv("XDG_SESSION_DESKTOP", "zurin", 1);
  setenv("MOZ_ENABLE_WAYLAND", "1", 1);
  setenv("QT_QPA_PLATFORM", "wayland", 1);
  setenv("SDL_VIDEODRIVER", "wayland", 1);
  setenv("OZONE_PLATFORM", "wayland", 1);
  setenv("ELECTRON_OZONE_PLATFORM_HINT", "wayland", 1);
  setenv("GDK_BACKEND", "wayland,x11", 1);

  if (fork() == 0) {
    execlp("dbus-update-activation-environment",
           "dbus-update-activation-environment", "WAYLAND_DISPLAY",
           "XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "XDG_SESSION_DESKTOP",
           NULL);
    _exit(0);
  }

  if (!wlr_backend_start(backend))
    die("startup: backend_start");

  /* Outputs now exist: sync work areas, scene-output positions and layers.
   * updatemons() is the only place that does this and it never runs at
   * startup otherwise — without it, content on monitors placed at non-zero
   * layout coordinates is rendered outside every output viewport. */
  updatemons(NULL, NULL);

  /* Initialize wallpaper after the backend is up so outputs already exist
   * when zbg starts (it binds the first output / waits for one). */
  reload_wallpaper();

  if (startup_cmd) {
    int piperw[2];
    if (pipe(piperw) < 0)
      die("startup: pipe:");
    if ((child_pid = fork()) < 0)
      die("startup: fork:");
    if (child_pid == 0) {
      setsid();
      dup2(piperw[0], STDIN_FILENO);
      close(piperw[0]);
      close(piperw[1]);
      execl("/bin/sh", "/bin/sh", "-c", startup_cmd, NULL);
      die("startup: execl:");
    }
    dup2(piperw[1], STDOUT_FILENO);
    close(piperw[1]);
    close(piperw[0]);
  }

  if (fd_set_nonblock(STDOUT_FILENO) < 0)
    close(STDOUT_FILENO);

  config_apply_env();
  config_run_autostart();

  if (cfg.config_path) {
    /* Watch the config's directory instead of the file so atomic saves
     * (vim/VSCode rename the file into place) are still detected. */
    char *dir = strdup(cfg.config_path);
    if (dir) {
      char *slash = strrchr(dir, '/');
      if (slash) {
        if (slash == dir)
          strcpy(dir, ".");
        else
          *slash = '\0';
      } else {
        strcpy(dir, ".");
      }

      config_watch_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
      if (config_watch_fd >= 0) {
        if (inotify_add_watch(config_watch_fd, dir,
                              IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE) >= 0) {
          config_watch_source =
              wl_event_loop_add_fd(event_loop, config_watch_fd,
                                   WL_EVENT_READABLE, handle_config_modify,
                                   NULL);
          config_reload_timer =
              wl_event_loop_add_timer(event_loop, handle_config_reload, NULL);
        }
      }
    }
    free(dir);
  }

  printstatus();

  selmon = xytomon(cursor->x, cursor->y);

  wlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);
  wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

  wl_display_run(dpy);
}

void setup(void) {
  int drm_fd, i, sig[] = {SIGCHLD, SIGINT, SIGTERM, SIGPIPE};
  struct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};
  sigemptyset(&sa.sa_mask);

  for (i = 0; i < (int)LENGTH(sig); i++)
    sigaction(sig[i], &sa, NULL);

  wlr_log_init(cfg.log_level, NULL);

  dpy = wl_display_create();
  event_loop = wl_display_get_event_loop(dpy);

  if (!(backend = wlr_backend_autocreate(event_loop, &session)))
    die("couldn't create backend");
  if (session)
    wl_signal_add(&session->events.active, &session_active);

  scene = wlr_scene_create();
  root_bg = wlr_scene_rect_create(&scene->tree, 0, 0, cfg.rootcolor);
  for (i = 0; i < NUM_LAYERS; i++)
    layers[i] = wlr_scene_tree_create(&scene->tree);
  drag_icon = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_place_below(&drag_icon->node, &layers[LyrBlock]->node);

  if (!(drw = wlr_renderer_autocreate(backend)))
    die("couldn't create renderer");
  wl_signal_add(&drw->events.lost, &gpu_reset);

  wlr_renderer_init_wl_shm(drw, dpy);

  if (wlr_renderer_get_texture_formats(drw, WLR_BUFFER_CAP_DMABUF)) {
    wlr_drm_create(dpy, drw);
    wlr_scene_set_linux_dmabuf_v1(
        scene, wlr_linux_dmabuf_v1_create_with_renderer(dpy, 5, drw));
  }

  if ((drm_fd = wlr_renderer_get_drm_fd(drw)) >= 0 && drw->features.timeline &&
      backend->features.timeline)
    wlr_linux_drm_syncobj_manager_v1_create(dpy, 1, drm_fd);

  if (!(alloc = wlr_allocator_autocreate(backend, drw)))
    die("couldn't create allocator");

  compositor = wlr_compositor_create(dpy, 6, drw);
  wlr_subcompositor_create(dpy);
  wlr_data_device_manager_create(dpy);
  wlr_export_dmabuf_manager_v1_create(dpy);
  wlr_screencopy_manager_v1_create(dpy);
  wlr_data_control_manager_v1_create(dpy);
  wlr_primary_selection_v1_device_manager_create(dpy);
  wlr_viewporter_create(dpy);
  wlr_single_pixel_buffer_manager_v1_create(dpy);
  wlr_fractional_scale_manager_v1_create(dpy, 1);
  wlr_presentation_create(dpy, backend, 2);
  wlr_alpha_modifier_v1_create(dpy);

  activation = wlr_xdg_activation_v1_create(dpy);
  wl_signal_add(&activation->events.request_activate, &request_activate);

  wlr_scene_set_gamma_control_manager_v1(
      scene, wlr_gamma_control_manager_v1_create(dpy));

  power_mgr = wlr_output_power_manager_v1_create(dpy);
  wl_signal_add(&power_mgr->events.set_mode, &output_power_mgr_set_mode);

  output_layout = wlr_output_layout_create(dpy);
  wl_signal_add(&output_layout->events.change, &layout_change);

  if (portal_init(dpy, backend, wl_display_get_event_loop(dpy)) < 0) {
    fprintf(stderr, "Warning: Failed to initialize embedded portal\n");
  }

  wlr_xdg_output_manager_v1_create(dpy, output_layout);

  wl_list_init(&mons);
  wl_signal_add(&backend->events.new_output, &new_output);

  wl_list_init(&clients);
  wl_list_init(&fstack);

  xdg_shell = wlr_xdg_shell_create(dpy, 6);
  wl_signal_add(&xdg_shell->events.new_toplevel, &new_xdg_toplevel);
  wl_signal_add(&xdg_shell->events.new_popup, &new_xdg_popup);

  layer_shell = wlr_layer_shell_v1_create(dpy, 3);
  wl_signal_add(&layer_shell->events.new_surface, &new_layer_surface);

  idle_notifier = wlr_idle_notifier_v1_create(dpy);

  idle_inhibit_mgr = wlr_idle_inhibit_v1_create(dpy);
  wl_signal_add(&idle_inhibit_mgr->events.new_inhibitor, &new_idle_inhibitor);

  session_lock_mgr = wlr_session_lock_manager_v1_create(dpy);
  wl_signal_add(&session_lock_mgr->events.new_lock, &new_session_lock);
  locked_bg = wlr_scene_rect_create(layers[LyrBlock], sgeom.width, sgeom.height,
                                    (float[4]){0.1f, 0.1f, 0.1f, 1.0f});
  wlr_scene_node_set_enabled(&locked_bg->node, 0);

  wlr_server_decoration_manager_set_default_mode(
      wlr_server_decoration_manager_create(dpy),
      WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
  xdg_decoration_mgr = wlr_xdg_decoration_manager_v1_create(dpy);
  wl_signal_add(&xdg_decoration_mgr->events.new_toplevel_decoration,
                &new_xdg_decoration);

  pointer_constraints = wlr_pointer_constraints_v1_create(dpy);
  wl_signal_add(&pointer_constraints->events.new_constraint,
                &new_pointer_constraint);

  relative_pointer_mgr = wlr_relative_pointer_manager_v1_create(dpy);

  cursor = wlr_cursor_create();
  wlr_cursor_attach_output_layout(cursor, output_layout);

  cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
  setenv("XCURSOR_SIZE", "24", 1);

  wl_signal_add(&cursor->events.motion, &cursor_motion);
  wl_signal_add(&cursor->events.motion_absolute, &cursor_motion_absolute);
  wl_signal_add(&cursor->events.button, &cursor_button);
  wl_signal_add(&cursor->events.axis, &cursor_axis);
  wl_signal_add(&cursor->events.frame, &cursor_frame);

  cursor_shape_mgr = wlr_cursor_shape_manager_v1_create(dpy, 1);
  wl_signal_add(&cursor_shape_mgr->events.request_set_shape,
                &request_set_cursor_shape);

  wl_signal_add(&backend->events.new_input, &new_input_device);
  virtual_keyboard_mgr = wlr_virtual_keyboard_manager_v1_create(dpy);
  wl_signal_add(&virtual_keyboard_mgr->events.new_virtual_keyboard,
                &new_virtual_keyboard);
  virtual_pointer_mgr = wlr_virtual_pointer_manager_v1_create(dpy);
  wl_signal_add(&virtual_pointer_mgr->events.new_virtual_pointer,
                &new_virtual_pointer);

  pointer_gestures = wlr_pointer_gestures_v1_create(dpy);

  seat = wlr_seat_create(dpy, "seat0");
  wl_signal_add(&seat->events.request_set_cursor, &request_cursor);
  wl_signal_add(&seat->events.request_set_selection, &request_set_sel);
  wl_signal_add(&seat->events.request_set_primary_selection, &request_set_psel);
  wl_signal_add(&seat->events.request_start_drag, &request_start_drag);
  wl_signal_add(&seat->events.start_drag, &start_drag);

  kb_group = createkeyboardgroup();
  wl_list_init(&kb_group->destroy.link);

  output_mgr = wlr_output_manager_v1_create(dpy);
  wl_signal_add(&output_mgr->events.apply, &output_mgr_apply);
  wl_signal_add(&output_mgr->events.test, &output_mgr_test);

  unsetenv("DISPLAY");
#ifdef XWAYLAND

  if ((xwayland = wlr_xwayland_create(dpy, compositor, 1))) {
    xwayland->user_event_handler = x11_user_event_handler;
    wl_signal_add(&xwayland->events.ready, &xwayland_ready);
    wl_signal_add(&xwayland->events.new_surface, &new_xwayland_surface);

    setenv("DISPLAY", xwayland->display_name, 1);
  } else {
    fprintf(stderr,
            "failed to setup XWayland X server, continuing without it\n");
  }
#endif

  if (ipc_init(dpy) < 0) {
    fprintf(stderr, "Failed to initialize IPC\n");
  }
}

int main(int argc, char *argv[]) {
  char *startup_cmd = NULL;
  char *config_path = NULL;
  int check_config = 0;
  int c;

  while ((c = getopt(argc, argv, "s:c:hdtv")) != -1) {
    switch (c) {
    case 's':
      startup_cmd = optarg;
      break;
    case 'c':
      config_path = optarg;
      break;
    case 'd':
      cfg.log_level = WLR_DEBUG;
      break;
    case 't':
      check_config = 1;
      break;
    case 'v':
      die("zurin " VERSION);
      break;
    default:
      goto usage;
    }
  }
  if (optind < argc)
    goto usage;

  if (check_config) {
    int rc = config_load(config_path);
    if (rc == -2) {
      fprintf(stderr,
              "Zurin: config validation failed: no config file found\n");
      return EXIT_FAILURE;
    }
    if (rc != 0) {
      fprintf(stderr, "Zurin: config validation failed\n");
      return EXIT_FAILURE;
    }
    int errs = config_error_count();
    if (errs > 0) {
      fprintf(stderr, "Zurin: config has %d error(s)\n", errs);
      return EXIT_FAILURE;
    }
    printf("Zurin: config is valid\n");
    return EXIT_SUCCESS;
  }

  if (!getenv("XDG_RUNTIME_DIR"))
    die("XDG_RUNTIME_DIR must be set");
  /* NULL path: resolve via XDG_CONFIG_HOME → ~/.config → ./config.toml */
  config_load(config_path);
  setup();
  run(startup_cmd);
  cleanup();
  return EXIT_SUCCESS;

usage:
  die("Usage: %s [-v] [-d] [-t] [-c config] [-s startup command]", argv[0]);
}
