# Configuration reference

Zurin reads a single TOML file (see
[resolution order](building.md#config-file-resolution)). Every section is
optional; missing keys keep their defaults. The file is watched at runtime:
saving it reapplies the configuration live (see
[Hot reload](#hot-reload)).

Validate any change with `zurin -t` before applying it.

## `[env]`

Environment variables exported to every process Zurin spawns (including
`[autostart]`).

```toml
[env]
MOZ_ENABLE_WAYLAND = "1"
```

## `[apps]`

Named commands used by the `spawn` action and the IPC `open` command.

| Key | Description |
| --- | ----------- |
| `terminal` | Default terminal; `spawn terminal` resolves to it |
| `menu` | dmenu-compatible picker (stdin options → stdout selection) |
| `menu` is also used by the screen-sharing consent UI |
| any other key | Becomes an app name: `spawn <name>` / `zbus open <name>` |

```toml
[apps]
terminal = "kitty --single-instance"
browser = "firefox"
menu = "fuzzel --dmenu"
```

## `[autostart]`

Commands run once when the compositor starts (after the backend is up).

```toml
[autostart]
autostart = ["waybar", "nm-applet"]
```

A top-level `autostart = [...]` array is also accepted.

## `[monitors]`

Per-output configuration, matched by output name. Outputs without an entry
are enabled with their preferred mode and auto-placed.

| Key | Type | Default | Description |
| --- | ---- | ------- | ----------- |
| `width`, `height` | int | 1920×1080 | Custom mode |
| `refresh_rate` | int | 60 | Custom mode refresh (Hz) |
| `scale` | float | 1.0 | Output scale |
| `x`, `y` | int | 0 | Position in the layout |

```toml
[monitors]
eDP-1 = { width = 1920, height = 1080, refresh_rate = 60, scale = 1.0, x = 0, y = 0 }
HDMI-A-1 = { width = 2560, height = 1440, refresh_rate = 144, scale = 1.0, x = 1920, y = 0 }
```

Each monitor gets its own workspace (the first unused one on hotplug).

## `[settings.appearance]`

| Key | Type | Default | Description |
| --- | ---- | ------- | ----------- |
| `gaps_in` | int | 5 | Gap between tiled windows |
| `gaps_out` | int | 10 | Gap between windows and the work area |
| `border_width` | int | 2 | Border size in pixels |
| `active_border_color` | color | `#3B82F6FF` | Focused window border |
| `inactive_border_color` | color | `#1E3A5FFF` | Unfocused window border |
| `active_opacity` | float | 1.0 | Opacity of the focused window (0.0–1.0) |
| `inactive_opacity` | float | 1.0 | Opacity of unfocused windows (0.0–1.0) |
| `wallpaper` | path | — | Wallpaper image (`~` expands to `$HOME`) |
| `wallpaper_mode` | int | 0 | 0 fill, 1 fit, 2 tile, 3 center |

Colors accept `#RRGGBB`, `#RRGGBBAA`, `RRGGBB`, `RRGGBBAA` and the
`0x` prefix. Alpha comes last and defaults to `FF` when omitted; the
canonical form is `#RRGGBBAA`. See
[`design-system.md`](design-system.md#colour-format).

`active_opacity`/`inactive_opacity` are the global fallback. A per-window
`opacity` rule (or the `setopacity` action) overrides them. Values outside
0.0–1.0 are clamped and reported by `zurin -t`.

Changing `wallpaper` or `wallpaper_mode` respawns `zbg` live; editing
unrelated settings does not flash the screen.

```toml
[settings.appearance]
gaps_in = 5
gaps_out = 10
border_width = 2
active_border_color = "#3B82F6FF"
inactive_border_color = "#1E3A5FFF"
active_opacity = 1.0
inactive_opacity = 0.95
wallpaper = "~/.config/wallpaper.jpg"
wallpaper_mode = 0
```

## `[settings.keyboard]`

| Key | Default | Description |
| --- | ------- | ----------- |
| `layout` | `"pt"` | XKB layout |
| `variant` | `""` | XKB variant |
| `options` | `""` | XKB options (e.g. `"caps:escape"`) |
| `repeat_rate` | 25 | Key repeat rate (keys/s) |
| `repeat_delay` | 600 | Delay before repeat (ms) |

## `[settings.input]`

A deliberately small set of libinput options; everything else keeps its
built-in default. All options are reapplied live on config reload.

| Key | Type | Default | Description |
| --- | ---- | ------- | ----------- |
| `natural_scroll` | bool | false | Natural (inverted) scrolling |
| `accel_speed` | float | 0.0 | Pointer acceleration (-1.0 … 1.0) |
| `accel_profile` | string | `"adaptive"` | `adaptive` or `flat` |
| `invert_buttons` | bool | false | Swap left/right buttons (left-handed) |

```toml
[settings.input]
natural_scroll = false
accel_speed = 0.0
accel_profile = "adaptive"
invert_buttons = false
```

## `[keybinds]`

Key-value pairs of `"Modifier+Key" = "action [args]"`. Modifiers: `Super`
(aliases `Logo`, `Win`), `Shift`, `Ctrl`, `Alt`. Key names are XKB keysym
names (`a`, `Return`, `Tab`, `XF86AudioMute`, …).

The default table is kept: TOML entries shadow same-key defaults
(first match wins). The complete action list lives in
[`actions.md`](actions.md).

```toml
[keybinds]
"Super+Q" = "spawn terminal"
"Super+P" = "spawn menu"
"Super+Tab" = "kill"
"Super+O" = "toggle_floating"
"Super+F" = "fullscreen"
"Super+Shift+M" = "quit"

# Directional layout control
"Super+Left" = "focusdir left"
"Super+Right" = "focusdir right"
"Super+Up" = "focusdir up"
"Super+Down" = "focusdir down"
"Super+Shift+Left" = "swapwindow left"
"Super+Ctrl+Left" = "resizeactive -20 0"
"Super+Ctrl+Right" = "resizeactive 20 0"

# Workspaces 1-10
"Super+1" = "workspace 1"
"Super+Shift+1" = "move_to_workspace 1"

# Opacity of the focused window
"Super+Ctrl+O" = "setopacity 0.85"
"Super+Ctrl+P" = "resetopacity"
```

### Submaps (modes)

A nested table `[keybinds.<name>]` defines a **submap**. While a submap is
active only its binds are matched and every other key press is swallowed, so
it is safe to bind bare letters. An unbound `Escape` leaves the submap as a
safety valve. Use the `mode` action to enter (`mode <name>`) and
`mode default` to return to the normal bindings. `mouse` is reserved for
mouse binds.

```toml
[keybinds]
"Super+R" = "mode resize"
"Super+M" = "mode move"

[keybinds.resize]
"h" = "resizeactive -20 0"
"l" = "resizeactive 20 0"
"k" = "resizeactive 0 -20"
"j" = "resizeactive 0 20"
"Escape" = "mode default"

[keybinds.move]
"h" = "swapwindow left"
"l" = "swapwindow right"
"k" = "swapwindow up"
"j" = "swapwindow down"
"Escape" = "mode default"
```

The active submap survives a reload when a submap with the same name still
exists. It is reset when the session is locked. `zurin -t` reports `mode`
actions pointing at unknown submaps.

## `[keybinds.mouse]`

Mouse bindings for window manipulation.

| Action | Description |
| ------ | ----------- |
| `move` | Interactive move while held |
| `resize` | Interactive resize while held |
| `toggle_floating` | Toggle floating on click |
| `kill` | Close the window under the cursor |

```toml
[keybinds.mouse]
"Super+Left" = "move"
"Super+Right" = "resize"
```

## `[gestures]`

Touchpad gestures. Keys have the form `"<type>:<fingers>:<direction>"` with
`type` = `swipe`/`pinch`, `fingers` = 3/4 (swipe) and directions
`up/down/left/right` (swipe) or `in/out` (pinch). Actions are the same as
for keybinds (a subset makes sense, e.g. `workspace`, `view_next`,
`toggle_floating`).

```toml
[gestures]
"swipe:3:left" = "focusstack -1"
"swipe:3:right" = "focusstack +1"
"swipe:4:left" = "view_prev"
"swipe:4:right" = "view_next"
"pinch:3:out" = "fullscreen"
```

## `[rules]`

Window rules matched against the app id and title. The table key is the
app id **substring**; a rule only applies the fields it explicitly sets, so a
rule that changes opacity cannot accidentally reset floating.

| Field | Type | Description |
| ----- | ---- | ----------- |
| `id` | string | App id substring (legacy; overrides the table key) |
| `app_id` | string | App id as an extended **regex** (overrides `id`) |
| `title` | string | Title as an extended **regex** |
| `floating` | bool | Force floating on/off |
| `tags` / `workspace` | int 1–10 | Assign the window to a workspace |
| `monitor` | string or int | Output name, or monitor index (0-based) |
| `size` | `[w, h]` | Floating content size in pixels |
| `position` | `[x, y]` | Floating position relative to the monitor |
| `center` | bool | Center floating windows |
| `opacity` | float 0.0–1.0 | Per-window opacity override |
| `border` | bool | `false` hides the border |
| `gaps` | bool | `false` disables inner gaps for this window |
| `fullscreen` | bool | Enter fullscreen when mapped |
| `fakefullscreen` | bool | Enter fake fullscreen (fills the work area, keeps tiled/floating) when mapped |
| `window_type` | string | **Match** an X11 window type (XWayland only): `desktop`, `dock`, `toolbar`, `menu`, `utility`, `splash`, `dialog`, `dropdown_menu`, `popup_menu`, `tooltip`, `notification`, `combo`, `dnd`, `normal` |
| `sticky` | bool | Show the window on every workspace |

Rules are applied in file order; `tags` accumulate and later fields override
earlier ones. Unknown fields, invalid regexes, malformed `size`/`position`
and out-of-range `opacity` are reported by `zurin -t` and the offending rule
is dropped.

```toml
[rules]
"firefox"     = { workspace = 2, opacity = 0.95 }
"gimp"        = { floating = true, size = [1200, 800], center = true }
"kitty"       = { border = false, gaps = false }
"mpv"         = { fullscreen = true }
"pavucontrol" = { app_id = "^pavucontrol$", floating = true, position = [100, 100] }
"qBittorrent" = { title = "Add new torrent", floating = true, center = true }
"discord"     = { monitor = "DP-1" }
"openbot"     = { window_type = "dock", floating = true, border = false, gaps = false, sticky = true }
```

## Built-in behaviour (not configurable)

### Picture-in-Picture

Windows whose title is exactly `Picture-in-Picture` or `Picture in picture`
(case-insensitive — Firefox and classic Chromium) are treated as PiP:

- always floating and **sticky** (visible on every workspace);
- anchored to a corner: bottom-right by default, with the
  `[settings.appearance] gaps_out` margin and the normal borders;
- initial size 480×270 (16:9), capped at 40% of the work area;
- `Super`+drag moves it; on release it snaps to the **nearest corner** and
  remembers it (also across monitor moves);
- `togglefloating` on a PiP drops the special behaviour (it becomes a normal
  tiled window).

There is no protocol signal for PiP, so detection is title-based; browsers
that title the window with the page name are not detected.

### Fake fullscreen

The `fakefullscreen` action (and the `fakefullscreen = true` rule) tells the
application it is in fullscreen mode — the xdg_toplevel fullscreen state, or
the XWayland equivalent — **without changing the window's composition**: no
resize, border change, reparenting or stacking. The window keeps its tiled or
floating slot while the app adapts its own UI (hides toolbars, switches video
to fullscreen, …).

- real fullscreen supersedes it and clears the fake state;
- PiP windows ignore a matching `fakefullscreen` rule (their corner anchoring
  takes precedence).

## Hot reload

Zurin watches the config **directory** (so atomic saves are detected) and
reloads 200 ms after the last write. On reload it:

- reparses the whole file; a syntax error keeps the previous configuration;
- reapplies keyboard layout/repeat and `[settings.input]` to all devices;
- rebuilds keybinds, gestures, submaps and rules;
- rearranges every monitor (gaps/borders/opacity take effect);
- respawns `zbg` only if the wallpaper path or mode changed.

`zbus reload` triggers the same path manually.
