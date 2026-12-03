# Z ecosystem design system

This document is the single source of truth for the visual language shared by
the Z ecosystem (Zurin, Zbar and Zmenu). The three projects are independent
repositories with independent builds, so this is a **specification, not shared
code**: each project implements the same rules locally and the rules must
agree.

## Palette: Pure Black + Blue

The scheme is a pure black canvas with blue as the only accent. Backgrounds
are never tinted; blue is reserved for borders, focus and interactive
affordances.

| Token | Value | Use |
| ----- | ----- | --- |
| `bg` | `#000000` | Window background, bar background, menu background |
| `surface` | `#0F0F0F` | Raised surfaces (input fields, popups) |
| `surface_alt` | `#1A1A1A` | Selection background when blue is too loud |
| `fg` | `#E6E6E6` | Primary text |
| `fg_muted` | `#9CA3AF` | Secondary text, inactive widgets |
| `accent` | `#3B82F6` | Focused border, active indicator, accent |
| `accent_dim` | `#1E3A5F` | Unfocused border, inactive accent |
| `accent_soft` | `#16305A` | Selection / hover background |
| `urgent` | `#EF4444` | Urgent or error state |
| `warning` | `#F59E0B` | Warning state |
| `success` | `#22C55E` | Success state |

Defaults per project:

| Project | Key | Default |
| ------- | --- | ------- |
| Zurin | `active_border_color` | `#3B82F6FF` |
| Zurin | `inactive_border_color` | `#1E3A5FFF` |
| Zurin | background / root | `#000000FF` |
| Zurin | urgent | `#EF4444FF` |
| Zbar | `border_color` | `#3B82F6` |
| Zbar | `background_color` | `#000000` |
| Zmenu | `bg_color` | `#000000` |
| Zmenu | `border_color` | `#3B82F6` |

Text on top of a blue accent uses `fg` (`#E6E6E6`) or pure white; never place
`fg_muted` on `accent`.

## Colour format

The canonical textual colour format is **`#RRGGBBAA`** (red, green, blue,
alpha — the order used by Zurin's 32-bit values). Every project accepts the
same inputs:

| Input | Meaning |
| ----- | ------- |
| `#RRGGBB` | opaque, alpha = `FF` |
| `#RRGGBBAA` | explicit alpha |
| `RRGGBB` / `RRGGBBAA` | same, without the `#` |
| `0xRRGGBB` / `0xRRGGBBAA` | same, C-style prefix |

Rules that all parsers follow:

1. Alpha comes **last**. `#AARRGGBB` is not accepted; a parser that used to
   read it that way must reject or re-interpret it as `#RRGGBBAA`.
2. A missing alpha means fully opaque.
3. Invalid input is reported (stderr and/or `ERR:` reply) and the previous
   value is kept; never silently fall back to transparent black.
4. Output (`get appearance`, IPC replies) is `#RRGGBB` when opaque and
   `#RRGGBBAA` when translucent, round-tripping through the input rules.
5. Values are compared with `#RRGGBB`/`#RRGGBBAA` case-insensitively; output
   is uppercase.

## Shared conventions

These already hold across the ecosystem and must keep holding:

- **Socket**: `$XDG_RUNTIME_DIR/<tool>.sock`, `0600`, `SO_PEERCRED` UID check,
  one JSON object or `OK`/`ERR: ...` line per request, newline-delimited.
- **Config**: TOML, one file per tool under `~/.config/<tool>/config.toml`,
  every section optional, unknown keys reported.
- **Errors**: human messages to stderr; IPC errors as `ERR: <reason>`.
- **Exit codes**: `0` success, `1` failure, `2` usage error.
- **Naming**: tools are `zurin`, `zbar`, `zmenu`; sockets `zurin.sock`,
  `zbar.sock`, `zmenu.sock`; CSS-like keys use `snake_case`.

## Typography and shape

- Bar and menu text: one monospace family (`Monospace`), 14 px for the bar,
  16 px for the menu.
- Corners are square by default; the only round element is the workspace
  indicator dot (radius 5 px).
- Borders: 2 px focused, 1 px unfocused. Gaps: 8 px outer, 5 px inner.

## Scope

This document covers colour, format and protocol conventions. Component
behaviour (layout, widgets, animation) is documented per project.
