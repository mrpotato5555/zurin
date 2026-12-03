# Zurin: Documentation

Zurin is a modular Wayland compositor with a dwindle tiling layout and a
TOML-based runtime configuration. This directory is the reference for
building, configuring and controlling it.

## I want to...

| I want to...                                        | Read                                                 |
| --------------------------------------------------- | ---------------------------------------------------- |
| Build, install and run Zurin                        | [`building.md`](building.md)                         |
| Validate a config file before starting              | [`building.md#validating-a-config`](building.md#validating-a-config) |
| Configure the compositor (TOML reference)           | [`configuration.md`](configuration.md)               |
| Know what a keybind action does                     | [`actions.md`](actions.md)                           |
| Control Zurin from a script, bar or other program   | [`ipc.md`](ipc.md)                                   |
| Understand how the code is organised                | [`architecture.md`](architecture.md)                 |
| Match the visual language of the Z ecosystem        | [`design-system.md`](design-system.md)               |
| Contribute code or docs                             | [`../AGENTS.md`](../AGENTS.md)                       |

## Docs

- [`building.md`](building.md): dependencies, CMake options, install, running
  from a TTY or display manager, config validation, portal setup.
- [`configuration.md`](configuration.md): every TOML table with defaults and
  examples — env, apps, autostart, monitors, appearance, keyboard, input,
  keybinds (including submaps), mouse binds, gestures, window rules, and the
  hot-reload semantics.
- [`actions.md`](actions.md): the complete action reference shared by
  keybinds, gestures and `zbus dispatch`.
- [`ipc.md`](ipc.md): the `zurin.sock` protocol — commands, events,
  `subscribe`, security model and examples.
- [`architecture.md`](architecture.md): module map, event flow, scene layers,
  dwindle tree, focus/opacity, hot reload, IPC and portal internals.
- [`design-system.md`](design-system.md): the shared Pure Black + Blue palette,
  the canonical colour format and the cross-project conventions Zbar and Zmenu
  also follow.

## For AI agents

- Start with [`../AGENTS.md`](../AGENTS.md) for the repo invariants, then this
  index.
- Keep the docs in sync when changing behaviour: new action ⇒ `actions.md` +
  `configuration.md`; new IPC command/event ⇒ `ipc.md`; new config key ⇒
  `configuration.md`.
- Verification gate: `cmake --build build && ./build/zurin -t`.
