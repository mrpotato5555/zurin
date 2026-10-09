# Building and running Zurin

## Dependencies

### Required

| Package | Version | Description |
| ------- | ------- | ----------- |
| [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) | 0.19+ | Wayland compositor library |
| [wayland](https://wayland.freedesktop.org/) | 1.21+ | Wayland protocol libraries |
| [wayland-protocols](https://wayland.freedesktop.org/) | 1.32+ | Protocol definitions |
| [xkbcommon](https://xkbcommon.org/) | 1.5+ | Keyboard handling |
| [libinput](https://wayland.freedesktop.org/libinput/doc/latest/) | 1.21+ | Input device handling |
| [pixman](https://pixman.org/) | 0.42+ | Pixel manipulation |
| [libdrm](https://gitlab.freedesktop.org/mesa/drm) | 2.4+ | Direct Rendering Manager |
| [libpipewire](https://pipewire.org/) | 0.3+ | Screen-cast media graph |
| sd-bus provider | — | One of systemd, elogind or basu (portal features) |

### Optional

| Package | Description |
| ------- | ----------- |
| xcb, xcb-icccm | XWayland support (enabled by default) |

### Build tools

- CMake 3.16+
- pkg-config
- GCC or Clang with C11 support
- `wayland-scanner`

## Building

```bash
cmake -S . -B build          # release build
cmake -S . -B build -DDEBUG_MODE=ON       # debug logging + assertions
cmake -S . -B build -DENABLE_XWAYLAND=OFF # without XWayland
cmake --build build -j$(nproc)
sudo cmake --install build
```

CMake options:

| Option | Default | Effect |
| ------ | ------- | ------ |
| `ENABLE_XWAYLAND` | `ON` | Build X11 application support |
| `DEBUG_MODE` | `OFF` | `-O0 -g`, `DEBUG` define (verbose status on stdout) |
| `BUILD_ZBUS` | `ON` | Build the `zbus` IPC client |

The build also produces two helper binaries:

- `zbg` — the layer-shell wallpaper client used by `[settings.appearance]`;
- `zbus` — the control client for the IPC socket.

## Running

From a TTY:

```bash
zurin
```

Zurin sets `WAYLAND_DISPLAY`, `XDG_CURRENT_DESKTOP=zurin` and the usual
toolkit environment variables for child processes. To start it with a command
whose stdout is forwarded to the compositor log:

```bash
zurin -s "waybar"
```

### Command line

| Flag | Meaning |
| ---- | ------- |
| `-c <path>` | Use a specific config file (also honoured on normal startup) |
| `-t` | Validate the config and exit (see below) |
| `-d` | Debug logging |
| `-v` | Print the version |
| `-s <cmd>` | Run a startup command |

### Validating a config

`zurin -t` parses the config, reports every syntax and semantic problem
(unknown actions, bad colors, invalid regexes, unknown keys, `mode` targets
that do not exist, …) and exits non-zero if anything is wrong. It never
touches the backend, so it is safe to run anywhere:

```bash
zurin -t                    # resolves the config like a normal start
zurin -t -c ./config.toml   # validate a specific file
```

Use it in scripts, editors and CI to catch mistakes before restarting the
session.

## Config file resolution

The first existing file wins:

1. `$XDG_CONFIG_HOME/zurin/config.toml`
2. `~/.config/zurin/config.toml`
3. `./config.toml` (development fallback)
4. `/etc/zurin/config.toml`

The resolved path is shown at startup and by `zurin -t`.

## Portal (screen sharing)

Zurin embeds an `xdg-desktop-portal` backend implementing the `ScreenCast`
interface. Install the portal definitions and make sure a desktop portal
service is running:

```bash
sudo cmake --install build   # installs extra/zurin.portal and zurin-portals.conf
```

`[apps] menu` must point at a dmenu-compatible picker (reads options from
stdin, prints the selection to stdout) used for the consent menu and the
window picker.

## Display manager / session startup

Zurin is a full session: it creates the Wayland socket, sets the session
environment and runs `[autostart]`. To start it from a display manager,
create a desktop entry that execs `zurin` (optionally with `-s`), or launch it
from your login shell. The session type exported to clients is
`XDG_SESSION_TYPE=wayland`, `XDG_CURRENT_DESKTOP=zurin`.

## Troubleshooting

- **A keybind does nothing** — run `zurin -t`; unknown actions and bad
  arguments are reported with the key name.
- **Config edits do not apply** — the config directory is watched and reloads
  200 ms after the last write; check the log for parse errors (a failed parse
  keeps the previous config).
- **Screen sharing fails** — the portal backend needs PipeWire and a running
  `xdg-desktop-portal`; check `Zurin: Portal` lines in the log.
- **IPC commands return `ERR: locked`** — the session is locked; control
  commands are disabled until it is unlocked.
