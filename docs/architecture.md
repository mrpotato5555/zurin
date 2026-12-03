# Architecture

Zurin is a wlroots-based Wayland compositor written in C11. It follows the
dwl "one file per concern" style, extended with a runtime TOML config, an IPC
socket and an embedded XDG desktop portal.

## Module map

| Path | Responsibility |
| ---- | -------------- |
| `src/main.c` | CLI, backend/renderer setup, event loop, config watcher, `-t` |
| `src/actions.c` | Shared action parser used by keybinds, gestures and IPC `dispatch` |
| `src/input.c` | Keyboards (grouped), pointer/touch/gestures, keybind matching, submaps |
| `src/window.c` | Client lifecycle, focus, rules, floating/fullscreen, actions, opacity |
| `src/monitor.c` | Outputs, layout position, layers, hotplug |
| `src/layers.c` | layer-shell surfaces (bars, wallpapers, lock screens) |
| `src/client.c` | Per-surface helpers (title, app id, size, activation, X11) |
| `src/layout/dwindle.c` | Binary-tree dwindle layout per workspace |
| `src/screenshot.c` | Region/window/output capture to the clipboard |
| `src/ipc.c` | `zurin.sock`: commands, event broadcast, subscribers |
| `src/portal/` | Embedded XDG portal (`ScreenCast`) with PipeWire + consent UI |
| `src/wallpaper.c` | Spawns/refreshes the `zbg` layer-shell wallpaper client |
| `src/clients/zbg.c` | Wallpaper client (fill/fit/tile/center) |
| `src/clients/zbus.c` | CLI for the IPC socket |
| `src/toml/` | Vendored tomlc99 plus `config.c` (all config parsing) |
| `include/zurin.h` | Types, globals and prototypes for the whole compositor |

## Startup

1. `main()` parses CLI flags; `config_load()` resolves and parses the TOML
   file (or exits after validation with `-t`).
2. `setup()` creates the backend, renderer/allocator, scene graph layers,
   protocol globals (xdg-shell, layer-shell, session lock, …), the seat, the
   keyboard group, the portal and the IPC socket.
3. `run()` starts the backend, syncs monitors (`updatemons`), starts the
   wallpaper, runs `[autostart]`, installs the config watcher and enters
   `wl_display_run()`.

## Scene graph

Rendering is a wlroots scene tree. Layer order (bottom → top) is defined in
`enum { LyrBg, LyrBottom, LyrTile, LyrFloat, LyrTop, LyrFS, LyrOverlay,
LyrBlock, NUM_LAYERS }`:

- `LyrBg` — root background rectangle;
- `LyrBottom`/`LyrTop`/`LyrOverlay` — layer-shell surfaces;
- `LyrTile`/`LyrFloat` — tiled and floating clients;
- `LyrFS` — fullscreen clients and the fullscreen backdrop;
- `LyrBlock` — session lock surfaces.

Each client owns a scene tree with four border rectangles and the surface
subtree. `resize()` is the single place that translates geometry into scene
node positions/sizes.

## Workspaces and monitors

There are 10 tags per monitor (`TAGCOUNT`). Each monitor keeps two tagsets
(`tagset[2]`/`seltags`) for instant switching. Every monitor is assigned its
own workspace; hotplug auto-picks the first unused tag. `selmon` is the
focused monitor, `fstack` the focus stack.

## Dwindle layout

`src/layout/dwindle.c` maintains one binary tree per monitor and workspace.
New windows split the node under the cursor (`find_best_split_node`); split
orientation follows the node's aspect ratio and the cursor's half. Each node
keeps a `split_ratio` (clamped to 0.1–0.9). `apply_layout()` walks the tree,
applies inner gaps (skipped for `no_gaps` clients) and calls `resize()`.

- `dwindle_swap_clients()` exchanges two clients between nodes, preserving
  topology and ratios (`swapwindow`);
- `dwindle_resize_client()` maps keyboard deltas to the parent split ratio,
  flipping the sign for second children so the pressed direction always
  grows the focused window (`resizeactive`);
- `dwindle_remove_window()` promotes the sibling into the parent's slot.

## Focus and opacity

`focusclient()` updates the keyboard focus, raises the window, pushes it onto
`fstack` and swaps border color and opacity. Opacity is
`client_effective_opacity()`: a per-window override (rule or `setopacity`)
wins over the global `active_opacity`/`inactive_opacity`. `client_set_opacity()`
walks the scene tree and dims the surface buffers (borders keep their color).

wlroots rewrites the scene buffer opacity on every surface commit from the
client's alpha-modifier state (1.0 when unused) — including subsurfaces and
popups, whose commits a per-client listener cannot observe. `rendermon()`
therefore calls `clients_reapply_opacity_on()` right before committing the
frame, restoring the effective opacity for every surface of the monitor's
windows. Config reloads call `clients_reapply_opacity()` so opacity edits
apply without waiting for a focus change.

## Picture-in-Picture and fake fullscreen

`client_is_pip_type()` detects browsers' PiP windows by title (hardcoded
regex). `applyrules()` marks them floating and sticky; `VISIBLEON()` treats
sticky clients as visible on every tag, which covers scene enable/disable,
focus and suspend without extra bookkeeping. `pip_place()` anchors them to
`c->pip_corner` (bottom-right by default) using the `gaps_out` margin and
clamps the size to 40% of the work area; it runs on map, from `arrange()`
(monitor/gap/reload changes) and after drags. The drag release path in
`input.c` calls `pip_snap_to_corner()`, which stores the nearest corner.

Fake fullscreen (`setfakefullscreen()`) only sends the xdg_toplevel (or
XWayland) fullscreen state to the application: geometry, borders, layers and
the dwindle slot are untouched, so the window keeps its composition while the
app adapts its UI. Real fullscreen clears the fake flag.

## Rules

`applyrules()` runs at initial commit and on map. Rules are matched by app id
substring (key) or extended regex (`app_id`/`title`), plus the X11
`window_type`, and applied field by field through a bitmask (`Rule.set`), so
unset fields never overwrite state. Tags accumulate across matching rules.
Floating geometry, borders, gaps, fullscreen, opacity and sticky state are all
driven from here.

## Input

XWayland surfaces accept input only inside the intersection of their X Shape
bounding and input rectangles. The region is refreshed on map and on
`ShapeNotify`, so transparent dock/popup areas are click-through instead of
swallowing clicks over the windows below.

Keyboards are grouped (`wlr_keyboard_group`) so multiple devices share one
keymap/repeat state. `keybinding()` matches against the active table:
`cfg.keys` or `cfg.active_submap->keys`. Submaps swallow unbound keys with an
`Escape` safety exit. Key repeat re-runs `keybinding()` for the held keysym.

Pointer settings come from `[settings.input]`; `createpointer()` applies them
and tracks devices so `config_reapply_all()` can update them live.

## Configuration and hot reload

`config_load()` parses TOML with the vendored tomlc99. For keybind-like
tables, TOML entries are laid out **before** the static defaults
(`[TOML | defaults]`) because matching is first-wins. Semantic problems go
through `config_error()` and are counted for `zurin -t`.

`main.c` watches the config *directory* with inotify and reloads 200 ms after
the last write. Reload reparses everything, reapplies keyboard/input settings
and arranges all monitors; the wallpaper is only respawned when its path or
mode changed.

## IPC

`src/ipc.c` runs an entirely non-blocking Unix socket on the Wayland event
loop. Each `IpcClient` owns a read buffer and a write buffer; commands are
parsed line by line. `subscribe` flips a client into streaming mode: the
connection stays open, has no idle timeout and receives broadcast JSON
events. Broadcasts are guarded by a subscriber count and bounded by a reply
buffer limit (slow clients are dropped). Core code calls `ipc_emit_*()`
helpers, which are no-ops when nobody is subscribed.

## Portal and screencast

`src/portal/` registers `org.freedesktop.impl.portal.ScreenCast` on the
session bus. A session goes through consent (dmenu-compatible picker) and,
for window sources, an interactive picker. Media flows through a PipeWire
stream fed from output commits or window buffers; permissions can be
persisted in the optional store.

## Screenshot and wallpaper

`screenshot.c` captures on the next output commit via
`wlr_texture_read_pixels`, encodes PNG with the vendored `stb_image_write.h`
and offers `image/png` on the clipboard. `wallpaper.c` manages a single
`zbg` child process; `zbg` is a layer-shell client that draws the image in
fill/fit/tile/center mode.

## Build targets

| Target | Description |
| ------ | ----------- |
| `zurin` | The compositor |
| `zbus` | IPC client (option `BUILD_ZBUS`) |
| `zbg` | Wallpaper client |
| `protocols` / `zbg_protocols` | Generated wayland-scanner headers/sources |

Generated protocol headers live in `include/protocols/` and
`build/protocols/`; never edit them by hand.
