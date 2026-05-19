# Zurin

A modular Wayland compositor with Dwindle tiling layout and TOML-based runtime configuration.

## Features

- **Dwindle Layout**: Smart binary tree tiling with cursor-aware window placement
- **Runtime Configuration**: TOML-based configuration with hot-reload support
- **Modular Architecture**: Focus on scalability and customization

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
| Super+D | Open launcher (fuzzel) |
| Super+Tab | Close window |
| Super+(1-0) | Switch workspace |
| Super+Shift+(1-0) | Move to workspace |
| Super+Shift+M | Quit |
| Super+Mouse Left | Move window |
| Super+Mouse Right | Resize window |

## License

See `LICENSES/` directory.

## Contributing

Contributions are welcome! Please submit a pull request and open an issue for bug reports and feature requests.

## Thanks to

- [Hyprland](https://github.com/hyprwm/Hyprland) for the excellent work, which I have appreciated over the last two years as a Hyprland user ❤️
- [DWL](https://codeberg.org/dwl/dwl) for its simplicity, which taught me how to implement basic features of a Wayland compositor
- [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) for the modules that I have used to write this compositor
