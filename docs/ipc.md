# IPC reference (zbus)

Zurin exposes a line-based control socket at
`$XDG_RUNTIME_DIR/zurin.sock`. The `zbus` client is the supported way to talk
to it, but any program that can connect to a Unix socket can use the
protocol.

## Security model

- The socket is created with mode `0600` and every accepted connection is
  verified with `SO_PEERCRED`: only clients with the same UID are served.
- Commands that change state (`dispatch`, `spawn`, `reload`, window/workspace
  changes, …) are rejected with `ERR: locked` while the session is locked.
- One-shot connections have a 5 s timeout; subscribers are exempt.

## Protocol

Send one command per line (`\n`-terminated). Responses are one JSON object or
an `OK`/`ERR: ...` line. A one-shot connection is closed after the reply; a
`subscribe` connection stays open and receives one JSON event per line.

```bash
$ zbus version
{"version":"0.1.0","protocol":2,"capabilities":["show_focus_id","status_locked","clients_monitor","clients_focused","events_config","events_layout","events_gaps","events_opacity","events_move","workspaces_all","screenshot_file","wallpaper","persistent","input"]}
```

The `protocol` field is bumped when commands or events change incompatibly.
`capabilities` lists additive features so clients can enable functionality
without guessing from the protocol number.

## Commands

### Queries

| Command | Reply |
| ------- | ----- |
| `workspaces` | `[{"id":1,"name":"1","monitor":"eDP-1","active":true}, ...]` (with clients or viewed) |
| `workspaces all` | every tag per monitor with `active` and `occupied` |
| `monitors` | `[{"name":..., "width":..., "refresh":..., "scale":..., "focused":...}]` |
| `clients` | `[{"id":"0x...","title":...,"appid":...,"workspace":N,"monitor":"eDP-1","focused":bool,"floating":bool,"fullscreen":bool,"fakefullscreen":bool,"sticky":bool,"pip":bool}]` |
| `apps` | `["terminal","browser", ...]` |
| `show-focus` | Focused window details (`id`, geometry, tags, monitor, state) or `{}` |
| `version` | `{"version":"0.1.0","protocol":2,"capabilities":[...]}` |
| `status` | Mode, layout, gaps, border, config path, monitor/client counts, `locked` |
| `get mode` | `{"mode":"resize"}` |
| `get gaps` | `{"in":5,"out":10}` |
| `get layout` | `{"layout":"[@]"}` |
| `get border` | `{"border":2}` |
| `get opacity [id\|active]` | `{"id":"0x...","opacity":0.5,"override":true}` |

### Control

| Command | Description |
| ------- | ----------- |
| `open <app>` | Launch a configured `[apps]` entry |
| `close <id>` | Ask a window to close |
| `focus <id\|next\|prev\|left\|right\|up\|down>` | Focus a window or direction |
| `workspace <n\|next\|prev>` / `workspace set <n>` | Switch workspace |
| `dispatch <action> [args...]` | Run any action from [`actions.md`](actions.md) |
| `spawn <command>` | Run a shell command detached |
| `reload` | Reload the TOML config (same path as the file watcher) |
| `gaps set <in> <out>` / `gaps reset` | Override gaps; reset restores the TOML values |
| `opacity <id\|active> <0.0-1.0>` | Set a window opacity override |
| `opacity reset <id\|active>` | Drop the override (back to global active/inactive) |
| `move <id> <monitor>` | Move a window to a monitor (output name) |
| `monitor focus <name>` | Focus a monitor |
| `screenshot <region\|window\|output> [file <path>]` | Capture; without `file` it goes to the clipboard, with it the PNG is written to `path` |
| `wallpaper set <path> [fill\|fit\|tile\|center]` | Change the wallpaper at runtime (mode optional; runtime-only, reverts on reload) |
| `type <text>` | Type UTF-8 text into the focused client (fails with a clear error when a character is not on the active layout) |
| `key <combo>` | Press a key/chord: `Return`, `Tab`, `super+q`, `ctrl+shift+t` (key names via xkbcommon; `super`/`logo`/`mod4` accepted) |
| `pointer move <x> <y>` | Warp the cursor to absolute layout coordinates (clamped); replies `{"x":..,"y":..}` |
| `pointer click [left\|right\|middle]` | Click under the cursor (move first; errors when no surface is focused) |
| `pointer scroll <lines\|up\|down>` | Vertical scroll (positive = down) |
| `persistent` | Opt-in: keep the connection open for sequential commands (one reply line each, 5s idle timeout) |

Input injection notes: events go to the **focused client**, intentionally
bypassing the compositor keybind machinery — use `dispatch` to trigger
keybinds. All input commands are rejected with `ERR: locked` while the
session is locked.

### Events: `subscribe`

`subscribe [event...]` switches the connection to streaming mode. Without
arguments every event is sent; with arguments only the listed classes:

`workspace`, `focus`, `open`, `close`, `title`, `urgent`, `state`, `mode`,
`monitor`, `config`, `layout`, `gaps`, `opacity`, `move`, `all`.

```bash
zbus subscribe workspace focus
OK subscribed
{"event":"workspace_changed","monitor":"eDP-1","workspace":3}
{"event":"client_focused","id":"0x55...","title":"kitty","appid":"kitty"}
```

| Event | Fields |
| ----- | ------ |
| `workspace_changed` | `monitor`, `workspace` (first selected tag, 1-based) |
| `client_focused` | `id`, `title`, `appid` |
| `client_opened` | `id`, `title`, `appid` |
| `client_title` | `id`, `title`, `appid` |
| `client_urgent` | `id`, `title`, `appid` |
| `client_closed` | `id` |
| `client_state` | `id`, `floating`, `fullscreen`, `fakefullscreen`, `sticky` |
| `mode_changed` | `mode` (`"default"` when no submap is active) |
| `monitor_added` / `monitor_removed` | `name` |
| `config_reloaded` | — (after `reload`) |
| `layout_changed` | `layout` (symbol), `monitor` |
| `gaps_changed` | `in`, `out` |
| `client_opacity` | `id`, `opacity`, `override` |
| `client_moved` | `id`, `workspace`, `monitor` |

Events are only generated when at least one client is subscribed. Slow
subscribers are disconnected when their queued output exceeds the internal
buffer limit instead of stalling the compositor.

## Examples

### Status bar (poll-free)

```bash
zbus subscribe workspace focus open close title mode |
while IFS= read -r event; do
    # render/update your bar with $event
    echo "$event"
done
```

A bar can query the initial state with `workspaces`, `monitors`, `clients`
and then keep it up to date from the event stream.

### Scripted layout

```bash
zbus dispatch setlayout 1
zbus dispatch focusdir right
zbus dispatch swapwindow left
zbus dispatch resizeactive 20 0
zbus dispatch toggle_floating
```

### Runtime appearance

```bash
zbus gaps set 0 0          # fullscreen-like tiling
zbus gaps reset
zbus opacity active 0.9
zbus opacity reset active
```

### Opening applications by name

```toml
[apps]
editor = "code"
```

```bash
zbus open editor
```

## Implementing a client

The protocol is intentionally simple:

1. `connect()` to `$XDG_RUNTIME_DIR/zurin.sock`;
2. send the command plus `\n`;
3. read until `\n` (one-shot) or read events continuously (subscriber);
4. an optional first `persistent` command keeps the connection open for
   sequential commands (one reply line each, 5s idle timeout) — useful for
   pooling clients that send many commands.

`src/clients/zbus.c` is a ~200-line reference implementation; the sibling
`zbar` status bar uses the same socket for polling queries and event
subscriptions.
