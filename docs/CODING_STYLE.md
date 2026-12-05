# Coding style

Short, opinionated, and not optional inside Vanguard-specific code.
Code inherited from the ETLegacy Mod SDK keeps its original style; do
not reformat it just to match this guide. New files and Vanguard-specific
additions follow the rules below.

## Language

  - **Mod modules** (`cgame`, `ui`, `qagame`): C89 only — no designated
    initialisers, no `//` comments, no variable-length arrays,
    declarations at the start of a block. ETLegacy loads these modules
    only as native libraries (the QVM loader is compiled out in
    `src/qcommon/vm.c`), so this is no longer a QVM-compiler limit; it
    is kept because the upstream SDK is C89 and cmake builds qagame with
    `C_STANDARD 90`.
  - **Code outside the mod modules** (tools, the separate WolfGuard
    agent in its own repo): use what that project specifies.

When in doubt, write C89. It always works.

## Naming

| Construct                     | Convention                |
|-------------------------------|---------------------------|
| New public functions          | `vg_DoTheThing` (PascalCase, `vg_` prefix) |
| New static / file-local funcs | `vg_doTheThing` or `do_the_thing` |
| Types (structs, enums)        | `vg_thing_t`              |
| Macros                        | `VG_THING`                |
| WolfGuard-facing API          | `WG_*`, `wg_*` (already established) |

The `vg_` prefix is mandatory on anything Vanguard adds. It makes
diffs against the upstream SDK trivial to audit and prevents
collisions when merging upstream changes.

## Formatting

  - Tabs for indentation in `.c` / `.h`. Tab width 4 for display.
  - One opening brace on the same line as `if` / `for` / `while`,
    on a new line for function definitions:

        void vg_DoTheThing(int x)
        {
            if (x > 0) {
                ...
            }
        }

  - Always use braces, even for single-line bodies.
  - 100-column soft limit. Break at logical points, not mid-expression.
  - One blank line between functions. Two between major sections.

## Headers

  - Header guards in screaming-snake-case matching the path:

        #ifndef VANGUARD_GAME_VG_FOO_H
        #define VANGUARD_GAME_VG_FOO_H
        ...
        #endif

  - Forward-declare structs in headers; include only what the header
    itself needs. Implementation `#include`s go in the `.c` file.
  - Every new file starts with a short comment block: filename, one
    line of purpose, license note if non-trivial.

## Comments

  - `/* ... */` only. `//` is C99 and not valid C89.
  - Comment **why**, not what. The code says what.
  - Doxygen-style is welcome on public APIs; not required elsewhere.
  - Document a public `vg_*` function once, in its header
    (`g_vanguard.h` etc.), not again at the definition. When behaviour
    changes, update that comment in the same commit — a stale contract
    comment is worse than none.
  - Older comments cite audit notes as `docs/notes/<NAME>.md`. Those
    notes were kept outside the repository and are not available;
    treat such references as historical. Put rationale that must
    survive into the comment itself or into `docs/`.

## Error handling

  - Return non-zero on success, zero on failure — *unless* you are
    matching an existing SDK convention in the same module, in which
    case follow that. Consistency within a file beats consistency with
    this doc.
  - Use `wg_result_t`-style enums where there are more than two
    outcomes worth distinguishing.
  - Never silently swallow an error from the engine API. Log it via
    `G_Printf` / `Com_Printf` at minimum.

## Player-visible text (i18n)

  - Every new text a player sees must be translatable (English and
    German, docs/I18N.md): `vg_Tr("literal fmt", ...)` /
    `VG_N_` + `vg_TrStr` on the server, `__()` in cgame/ui, `_()` in
    menus. `vg_Admin_Reply` / `vg_Admin_Announce` translate their
    format themselves.
  - Write whole sentences; never glue English fragments ("un" +
    "locked", "player" + "s").
  - Run `python3 tools/vg_i18n_extract.py` and add the German
    `msgstr` to `assets/locale/de.po`; CI fails otherwise.

## Don't

  - Don't use `goto` for anything other than the classic single
    cleanup label at function bottom (and even there, prefer
    restructuring).
  - Don't `#define` constants that should be `enum` or `static const`.
  - Don't add new global variables. If you really need persistent
    state, attach it to `level` or `g_entities` like the SDK does.
  - Don't include WolfGuard headers from `cgame` or `ui`. WolfGuard is
    server-side only.


---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).
