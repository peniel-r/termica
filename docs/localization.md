# Localization

termica shows its menus, dialogs, toasts, the command palette, the approval
card and the tab menu in the language you choose. English and Spanish are
built in.

## Choosing a language

```lua
config.window.language = "auto"   -- the default: the Windows display language
config.window.language = "es"     -- Spanish
config.window.language = "en"     -- English
```

Only the primary subtag counts: `"es-MX"` and `"es-ES"` both select
Spanish. A language termica has no catalog for falls back to English. The
setting reloads live.

`TERMICA_LANGUAGE` overrides the setting for one launch (tests use it), for
example `$env:TERMICA_LANGUAGE = 'es'; termica`.

## What is translated

| Translated | Stays in English |
|---|---|
| Toasts, message boxes and save dialogs | Configuration errors (`invalid window.opacity`, ...), which name config keys |
| Command palette: action labels, hints, empty states | `termica` command-line output (`doctor`, `ctl`, `mux`, `themes`) |
| Tab menu, approval card and queue, notification inbox | IPC and MCP replies to agents and scripts |
| Paste review, close confirmation, project trust prompt | Log files and `--selftest` output |
| Search overlay status, shell start-up errors in a pane | Saved data: ledger states, file formats, session names |

Lua code can translate its own chrome strings with `termica.tr(text)` and
read the language with `termica.language()` (see
[scripting.md](scripting.md)).

## Adding or fixing a translation

A user catalog is a gettext `.po` file in your config folder:

```text
%APPDATA%\termica\locales\<language>.po
```

Start from `locales/termica.pot` in the release zip (or the repository),
which lists every message, and fill in each `msgstr`:

```po
msgid "Copied to clipboard"
msgstr "In die Zwischenablage kopiert"

msgid "Saved %d lines to %s"
msgstr "%d Zeilen in %s gespeichert"
```

- A user catalog adds to the built-in one for that language and overrides
  its entries, so a `locales/es.po` with a few entries changes only those.
- An empty `msgstr` keeps the English text.
- A translation must keep the msgid's `%` conversions (`%s`, `%d`, `%zu`,
  ...) in the same order. termica drops any entry where they differ and
  logs how many it dropped, so a catalog can never change how a message is
  formatted. `%n` is never accepted.
- Plural forms (`msgid_plural`) and contexts (`msgctxt`) are not read:
  termica has a separate msgid for the singular and the plural.
- The file may be at most 1 MiB. Changes apply when the language is next
  selected: on a restart, or when `config.window.language` changes.

## For contributors

Wrap user-facing text in `TR("...")` (or `TRN(n, "singular", "plural")`
for a count), and mark table entries that are translated later with
`N_("...")`. Then:

```powershell
python tools/i18n.py           # regenerate locales/termica.pot and src/config/i18n_es.c
python tools/i18n.py --check   # what CI runs: complete, safe and up to date
python tools/i18n.py --missing es
```

`locales/es.po` is the source of the built-in Spanish catalog; edit it and
regenerate. A new built-in language is a new `locales/<language>.po` plus
its name in `BUILTIN` in `tools/i18n.py` and in `src/config/i18n.c`.
