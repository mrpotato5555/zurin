# Action reference

Actions are strings of the form `name [args...]`. The same syntax is accepted
by:

- `[keybinds]` and `[keybinds.<submap>]` — keyboard binds;
- `[gestures]` — touchpad gestures;
- `zbus dispatch <action>` — runtime control over IPC.

Arguments are space-separated; `spawn` takes the rest of the line verbatim.
Unknown names and bad arguments are reported by `zurin -t` and ignored at
runtime (the rest of the config still loads).

## Window management

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `spawn` | `<command>` \| `terminal` \| `menu` | Run a command detached. `terminal`/`menu` resolve to `[apps]` |
| `kill` / `killclient` | — | Ask the focused window to close |
| `toggle_floating` / `togglefloating` | — | Toggle floating for the focused window |
| `fullscreen` / `togglefullscreen` | — | Toggle fullscreen |
| `fakefullscreen` / `toggle_fake_fullscreen` | — | Toggle fake fullscreen: fills the work area (panels stay visible) while keeping the window tiled or floating |
| `zoom` | — | Swap the focused tiled window towards the master position |
| `setopacity` | `<0.0-1.0>` | Override the focused window's opacity |
| `resetopacity` | — | Drop the focused window's opacity override |

## Focus and movement

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `focusstack` | `[+N\|-N]` | Focus next/previous window in the stack |
| `focusdir` | `left\|right\|up\|down` | Focus the nearest window in that direction (falls back to the adjacent monitor) |
| `swapwindow` | `left\|right\|up\|down` | Swap the focused window with its neighbour (tiled: tree nodes; floating: positions) |
| `resizeactive` | `<dx> <dy>` | Grow/shrink the focused window. Tiled windows adjust the split ratio; floating windows change size in pixels |
| `focusmon` | `left\|right\|up\|down` \| `N` | Focus another monitor |
| `tagmon` | `left\|right\|up\|down` \| `N` | Send the focused window to another monitor |

`focusdir`/`swapwindow` compare window centers and require an overlap on the
perpendicular axis, so diagonally-placed windows are not chosen by accident.
`swapwindow` only acts between two tiled or two floating windows.

## Workspaces

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `workspace` / `view` | `1-10` \| `all` | Switch to a workspace |
| `view_next` / `view_prev` | — | Cycle workspaces |
| `toggleview` | `1-10` | Toggle a workspace in the current view |
| `move_to_workspace` / `tag` | `1-10` | Move the focused window to a workspace |
| `toggletag` | `1-10` | Toggle the focused window's workspace |

## Layout

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `setlayout` | `[N]` | Select layout N (1-based); without argument toggles the previous layout |

## Modes

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `mode` | `<name>` \| `default` | Enter a keybind submap (`[keybinds.<name>]`); `default` leaves it |

While a submap is active only its binds are matched and all other keys are
swallowed; an unbound `Escape` exits the submap. `zurin -t` reports unknown
submap names.

## Screenshot

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `screenshot` | `region` \| `window` \| `output` | Capture to the clipboard; `region` is an interactive selection |

## Session

| Action | Arguments | Description |
| ------ | --------- | ----------- |
| `chvt` | `<N>` | Switch to virtual terminal N |
| `quit` | — | Exit the compositor |

## Examples

```toml
[keybinds]
# Launch and session
"Super+Q" = "spawn terminal"
"Super+P" = "spawn menu"
"Super+Shift+M" = "quit"

# Tiling
"Super+Left" = "focusdir left"
"Super+Right" = "focusdir right"
"Super+Up" = "focusdir up"
"Super+Down" = "focusdir down"
"Super+Shift+Left" = "swapwindow left"
"Super+Ctrl+Left" = "resizeactive -20 0"
"Super+Ctrl+Right" = "resizeactive 20 0"
"Super+O" = "toggle_floating"
"Super+F" = "fullscreen"

# Workspaces
"Super+1" = "workspace 1"
"Super+Shift+1" = "move_to_workspace 1"
"Super+bracketleft" = "view_prev"
"Super+bracketright" = "view_next"

# Modes
"Super+R" = "mode resize"
"Super+Ctrl+O" = "setopacity 0.85"
"Super+Ctrl+P" = "resetopacity"

[keybinds.resize]
"h" = "resizeactive -20 0"
"l" = "resizeactive 20 0"
"k" = "resizeactive 0 -20"
"j" = "resizeactive 0 20"
"Escape" = "mode default"
```

The same names work from scripts:

```bash
zbus dispatch focusdir left
zbus dispatch workspace 3
zbus dispatch setopacity 0.8
zbus dispatch mode resize
```
