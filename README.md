# Zurin

A modular Wayland compositor with Dwindle tiling layout and TOML-based runtime configuration.

## Features

- **Dwindle Layout**: Smart binary tree tiling with cursor-aware window placement
- **Runtime Configuration**: TOML-based configuration with functional hot-reload (keybinds, appearance, wallpaper and input settings are reapplied live on save)
- **Modular Architecture**: Focus on scalability and customization
- **Screencast with Consent**: PipeWire screen sharing through the XDG Desktop Portal with a user consent menu and source selection (entire screen, output or window), including an optional "always allow" permission store
- **Interactive Screenshot**: Region/window/output capture (bound to `Super+Shift+S`) with clipboard integration
- **Wallpaper Modes**: fill/fit/tile/center drawing modes with live reload of both path and mode
- **Hardened IPC**: Non-blocking Unix-socket control interface (`zbus`) with peer authentication and per-client timeouts

## Dependencies

### Required

| Package | Version | Description |
|---------|---------|-------------|
| [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) | 0.19+ | Wayland compositor library |
| [wayland](https://wayland.freedesktop.org/) | 1.21+ | Wayland protocol libraries |
| [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols) | 1.32+ | Wayland protocol definitions |
| [xkbcommon](https://xkbcommon.org/) | 1.5+ | Keyboard handling library |
| [libinput](https://gitlab.freedesktop.org/libinput/libinput) | 1.21+ | Input device handling |
| [pixman](https://pixman.org/) | 0.42+ | Pixel manipulation library |
| [libdrm](https://gitlab.freedesktop.org/mesa/drm) | 2.4+ | Direct Rendering Manager |
| [libpipewire](https://pipewire.org/) | 0.3+ | Audio/Video processing graph |
| [libsystemd](https://systemd.io/) | - | System and Service Manager library |

### Optional

| Package | Description |
|---------|-------------|
| xcb, xcb-icccm | Required for XWayland support |

### Runtime

These tools are configured by default but can be changed in `config.toml`.

| Tool | Description |
|------|-------------|
| [kitty](https://sw.kovidgoyal.net/kitty/) | Default terminal emulator |


### Build Tools

- CMake 3.16+
- pkg-config
- GCC or Clang with C11 support
- wayland-scanner



## Building

```bash
# Create build directory
mkdir build && cd build

# Configure (RELEASE)
cmake ..

# Configure (DEBUG)
cmake -DDEBUG_MODE=ON ..

# Configure (with XWayland support)
cmake -DENABLE_XWAYLAND=ON ..

# Build
make -j$(nproc)

# Install
sudo make install
```

## Running

```bash
zurin
```

## Configuration

Edit `config.toml` in the project directory or `~/.config/zurin/config.toml`.

### Default Keybinds

| Keybind | Action |
|---------|--------|
| Super+Q | Open terminal (kitty) |
| Super+P | Open launcher (wmenu) |
| Super+Shift+S | Screenshot region |
| Super+Tab | Close window |
| Super+(1-0) | Switch workspace |
| Super+Shift+(1-0) | Move to workspace |
| Super+Shift+M | Quit |
| Super+Mouse Left | Move window |
| Super+Mouse Right | Resize window |

All keybinds are configurable in `config.toml` (`[keybinds]` and `[keybinds.mouse]`).

### Appearance

Wallpaper rendering mode is set with `wallpaper_mode` under `[settings.appearance]`:

| Value | Mode |
|-------|------|
| 0 | fill (default) |
| 1 | fit |
| 2 | tile |
| 3 | center |

The wallpaper path and mode are watched on config reload: changing either one respawns the wallpaper client live.

### Screenshot

The screenshot actions can be bound to any keybind via the `[keybinds]` table:

```toml
"Super+Shift+S" = "screenshot region"   # interactive region selection
"Super+Shift+W" = "screenshot window"   # focused window
"Super+Shift+O" = "screenshot output"   # focused output
```

`region` opens an interactive selection overlay (slurp style); the captured image is copied to the clipboard. `Super+Shift+S` is bound to `screenshot region` by default.

### Portal consent menu

When an app requests screen sharing, Zurin shows a consent menu and, for window sources, an interactive window picker. The `menu` entry under `[apps]` must point to a dmenu-compatible picker:

```toml
[apps]
menu = "fuzzel --dmenu"   # or "wmenu"
```

The picker reads the options from stdin and prints the selection to stdout.

## IPC

Zurin exposes a control socket at `$XDG_RUNTIME_DIR/zurin.sock`. The `zbus` client is the supported way to talk to it:

```bash
zbus workspaces              # List active workspaces (JSON)
zbus workspace list          # Same as above
zbus workspace set N         # Switch to workspace N
zbus monitors                # List connected monitors (JSON)
zbus clients                 # List open windows (JSON)
zbus apps                    # List configured applications (JSON)
zbus open <app_name>         # Launch an application from [apps]
zbus close <id>              # Close a specific window
zbus focus <id|next|prev>    # Focus a window or move focus
zbus show-focus              # Show details of the focused window (JSON)
```

The socket is created with mode 0600 and every connection is verified with `SO_PEERCRED` (only the same UID is accepted), so a foreign local user cannot drive the compositor even if the socket path leaks.

## License

See `LICENSES/` directory:

- `LICENSE.dwl` — dwl (GPL-3.0)
- `LICENSE.wlroots` — wlroots (MIT)
- `LICENSE.tomlc99` — tomlc99 TOML parser (MIT)
- `LICENSE.stb` — stb_image (public domain / MIT dual-licensed; used under the public-domain terms)

## Contributing

Contributions are welcome! Please submit a pull request and open an issue for bug reports and feature requests.

## Thanks to

- [Hyprland](https://github.com/hyprwm/Hyprland) for the excellent work, which I have appreciated over the last two years as a Hyprland user ❤️
- [DWL](https://codeberg.org/dwl/dwl) for its simplicity, which taught me how to implement basic features of a Wayland compositor
- [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) for the modules that I have used to write this compositor
