# AGENTS.md

Machine-facing invariants for the Zurin repository. Human docs start at
[`docs/README.md`](docs/README.md).

## Repo layout

- `src/` — one file per concern (`window.c`, `input.c`, `monitor.c`, …);
  `src/layout/dwindle.c` owns the tiling tree; `src/actions.c` owns action
  parsing; `src/ipc.c` owns the control socket; `src/toml/config.c` owns all
  TOML parsing.
- `include/zurin.h` — single header with types, globals and prototypes.
- `src/clients/` — standalone helpers (`zbg`, `zbus`) built as separate
  executables; they must not include compositor internals.
- `docs/` — the reference documentation. `config.toml` in the repo root is
  both the default sample and a live user config; avoid changing behaviour
  through it.

## Generated files — never edit by hand

- `include/protocols/*.h` and `build/protocols/*` are produced by
  `wayland-scanner` from `protocols/` and `wayland-protocols`.
- `src/toml/toml.c`, `src/toml/toml.h`, `include/stb_image_write.h` and
  `include/image.h` are vendored third-party code. Keep their licenses in
  `LICENSES/`.

## Docs sync rules

Change behaviour and docs in the same commit:

- new/changed action ⇒ `docs/actions.md` + `docs/configuration.md`;
- new/changed IPC command or event ⇒ `docs/ipc.md` (and bump
  `IPC_PROTOCOL_VERSION` in `src/ipc.c` on incompatible changes);
- new config key ⇒ `docs/configuration.md`; keys with a fixed set should be
  added to the `warn_unknown_keys()` list in `src/toml/config.c`;
- new defaults ⇒ update the table in `docs/configuration.md`.

## Config parser invariants

- For keybind-like tables, TOML entries are stored **before** the static
  defaults (`[TOML | defaults]`) because matching is first-wins; the TOML
  prefix is `count - default_*_count`.
- Semantic errors must go through `config_error()` so `zurin -t` fails.
- Unknown keys inside fixed-set tables are reported with
  `warn_unknown_keys()`.
- `Rule.set` is a bitmask: only explicitly present rule fields may be
  applied; never reset state from an unset field.
- Payload-owning actions keep their allocation in `Arg.v` and are released
  by `action_free_arg()`; add new cases there when adding such an action.

## IPC invariants

- The socket stays fully non-blocking; never call blocking I/O on it.
- One-shot clients close after the reply; `subscribe` clients stay open with
  no idle timeout and bounded reply buffers (slow clients are dropped).
- `ipc_emit_*()` helpers must remain no-ops when no client is subscribed.
- Keep peer authentication (`SO_PEERCRED`, mode 0600) and the `locked`
  guards on mutating commands.

## Style

- C11, `-Wall -Wextra` clean; match the surrounding brace/comment style.
- Prefer extending existing files over new abstractions; no new runtime
  dependencies without a strong reason.
- The codebase uses English comments and identifiers; commit messages follow
  Conventional Commits.

## Verification gate

Run before finishing:

```bash
cmake -S . -B build            # only when CMakeLists changed
cmake --build build -j$(nproc)
./build/zurin -t -c config.toml
```

Optional headless smoke test (starts, accepts IPC, exits cleanly):

```bash
XDG_RUNTIME_DIR=$(mktemp -d) WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
  timeout 3 ./build/zurin -c config.toml
```
