# Interface strings

Every string a person or an agent reads in put.gd comes from one English catalog,
[`src/strings/en/`](../../src/strings/en/). That covers windows, the tray,
notifications, `Error.message` text from the resident and the workers, `putgd-cli`
output, the GNOME extension, the file-manager plugins, the AppImage launcher, the
install script and the MCP helper's failure text. How each string reads is set by
[interface wording](voice.md). This page covers where strings live, how they reach each
program, and how to add or change one.

## The catalog

The catalog is one TOML file per area, `src/strings/en/<area>.toml`. The areas are `cli`,
`core`, `editor`, `encrypt`, `filemanager`, `gnome`, `history`, `mcp`, `packaging`,
`platform`, `record`, `resident`, `settings`, `storage`, `tray` and `ui`. Every id in a
file starts with that file's area.

An entry looks like this:

```toml
[tray.update.body]
text = "put.gd %{version} is available. Download it in Settings → General → Updates."
params = {version = "string"}
context = "Notification body under tray.update.title. version is a CalVer string."
```

| Field | Meaning |
| --- | --- |
| `text` | The English. |
| `one`, `other`, `count` | A plural instead of `text`: the singular, the plural, and the `int` or `number` param that picks between them. |
| `params` | Each `%{name}` in the text and its type: `string`, `path`, `code`, `int`, `number` or `size`. |
| `context` | Who reads the string and where. Required. |
| `translate = false` | A brand, a code snippet or an identity that something outside put.gd reads. It always comes from the compiled English, never from `en.cat`. |
| `used_by` | The programs that get the entry: `cpp` (the default), `gnome`, `shell`, `c` and `mcp`. |

The format and its rules are in the docstring of
[`tools/strings/generate.py`](../../tools/strings/generate.py), which refuses a catalog
that breaks them.

## The generator

`tools/strings/generate.py` reads the catalog at build time. It uses only Python's
standard library (`tomllib`, so Python 3.11 or later), and `cmake/Strings.cmake` runs it.
Its output is byte-identical on every run, and it rewrites only the files whose bytes
changed, so a wording change recompiles only the code that includes that area. It emits:

- **A C++ header per area,** `putgd/strings/<area>.h` in the build tree. It has one typed
  accessor per entry, `putgd::strings::<area>::<topic>::<name>(params...)`. The accessor
  holds the compiled English and its slot in `en.cat`. The compiler checks every id and
  argument. Executables link with `--gc-sections`, so each binary keeps only the strings
  it uses.
- **`catalog.cpp`,** compiled into the `putgd_strings` library. It holds each area's
  first slot and the build's fingerprint.
- **`en.cat`,** the catalog file the programs read at run time.
- **`strings.js`, `strings.sh`, `putgd-strings.h` and `strings.py`,** for the programs that
  don't use Qt (see [below](#programs-without-qt)).

## Loading `en.cat`

The packages install `en.cat` to `<prefix>/share/putgd/strings/en.cat`. That covers the
DEB, RPM, pacman/AUR and the AppImage. The build tree has its own copy at
`build/<preset>/share/putgd/strings/en.cat`, so programs run from the build find it the
same way.

Each process loads the file once, on its first lookup. It looks for
`share/putgd/strings/en.cat` beside the executable's real path, then in up to three of its
parent folders. That finds `<prefix>/bin`, `<prefix>/lib/putgd`, `<prefix>/libexec/putgd/<helper>`
and an AppImage's mount. `PUTGD_STRINGS_DIR` overrides the search. Lookups work before
`QCoreApplication` exists and from static initializers. After the first lookup, a lookup
does no file search and no explicit file reading (the mapped pages are read in by the kernel as
needed), and it never throws.

Before using the file, put.gd checks its size, magic, format version, every offset,
UTF-8 and a SHA-256 checksum. It also checks the build fingerprint, which is a hash of
the id, forms, params and English of every translatable C++ entry (entries marked
`translate = false` are left out). If any check fails, the process uses the
English compiled into it, which is the same text. It writes one log line:
`English string catalog not used (<state>, <path>): using the built-in English`. The
state is one of `missing`, `unreadable`, `path_too_long`, `too_large`, `truncated`, `bad_size`,
`bad_magic`, `bad_version`, `wrong_build`, `bad_offsets`, `bad_utf8` and `bad_checksum`.
An overlong override omits the path from the warning. Nonzero reserved header bytes
count as `bad_version`. An `en.cat` from another build is refused when its fingerprint or slot count differs
(`wrong_build`). A build whose translatable entries are unchanged makes the same fingerprint,
and its file is accepted, because the text is the same. The first lookup can run
before the resident's log is open. When it does, the resident writes the line again once
the log opens. The resident collects stderr from supervised helpers, including
`putgd-ui`, through `HelperOutput`. Those processes do not open separate persistent logs.

## Programs without Qt

| Program | What it gets | How it gets there |
| --- | --- | --- |
| GNOME Shell extension | `strings.js`: `str('area.topic.name', {name: value})` | Installed beside `extension.js` in `share/gnome-shell/extensions/putgd@put.gd/`. `tools/releases/release_bundle.py` generates the same file for the extension ZIP. The AppImage's per-user copy is refreshed when any of its files changes, `strings.js` included. |
| AppImage launcher (`AppRun`) | `strings.sh`, a POSIX `sh` function: `putgd_str area.topic.name name=value` | Installed to `usr/share/putgd/strings/` in the AppImage only. If it is missing, `AppRun` still starts and prints the ids. |
| Nautilus, Caja and Peony plugins | `putgd-strings.h`: one `PUTGD_STR_<ID>` macro per entry (`_ONE` and `_OTHER` for a plural) and `putgd_str_format()` | Compiled in. Nothing is read at run time. |
| MCP helper | `tools/mcp/share_mcp/strings.py`: `strings.text('area.topic.name', name=value)` | Committed, because the helper runs from source. Check it with the [catalog commands](#checking-a-change). |
| Install script | The text inside `packaging/install.sh` | `packaging/install.sh` is generated from `packaging/install.sh.in` by `tools/strings/substitute.py` and committed. put.gd-site serves it straight from this repository. Check it with the [catalog commands](#checking-a-change). See [install script](#the-install-script). |

Each of these fills `%{name}` in one pass and never scans a filled-in value again.
`size` params print put.gd's KB/MB/GB label and aren't available in shell or C. `number`
params are C++ only.

## What stays out of the catalog

- **Log lines** stay English and literal. The scanner classifies a literal by the log call
  it goes through, never by its text.
- **Codes and keys** are identities, not prose. That covers failure codes, JSON and IPC
  keys, SQL, regular expressions, CSS, D-Bus names, URLs, flags and test fixtures.
- **Identities read outside put.gd** stay in the catalog with `translate = false`. Examples
  are the product name, Hyprland bind descriptions, the recording bar's window title and
  the file-manager script names that put.gd finds by name. They have one form and are
  never read from `en.cat`.
- **MCP tool descriptions** and the helper's instructions stay English in
  `tools/mcp/share_mcp/server.py`. They are an agent API. Only the failure text the
  helper builds itself comes from the catalog.
- **`viewer.html`** keeps its own `WORDS` table. The encrypted-link viewer is pinned by
  hash (see [encrypted links](encrypted-links.md)), and a page in the recipient's
  browser can't read `en.cat`.
- **`.desktop` and AppStream files** stay in their own formats, which have their own way
  to carry translations.

## `Error.message` stays English

An `Error.message` is built from the catalog where the error happens. It then stays
canonical English for every reader: `putgd-cli` JSON, the MCP helper, logs and the rows
History stores. Agents decide on `Error.code` and read `message` as English, so a
message never changes with the desktop's language. For the same reason, an `int` param
prints plain digits ("1234"). Locale grouping ("1,234") is the `number` type, for counts
a window shows. When a real translation arrives, the UI will translate from a message id
and arguments carried over IPC, and `Error.message` will still be English.

When an error offers a recovery action, `recoveryError` in
[`src/core/Recovery.h`](../../src/core/Recovery.h) takes the reason and next step as
separate catalog sentences. The inspector and clients still get the full
`Error.message`. The optional `details.recovery.reason` and
`details.recovery.nextStep` travel with it through storage workers and History.
An album row beside a recovery action can show the reason alone. Old records
without these fields keep their complete message, even if a file name contains
“Select Edit page” or “Try again”. Never infer an action from those words.

## How to add or change a string

### Changing wording

Edit the entry's `text` (or `one` and `other`) in `src/strings/en/<area>.toml`, following
[interface wording](voice.md). Keep the id. Change its params only together with every
call site; the compiler finds them. If the English moves to a new place in a window,
update the `context`.

### Adding a string

1. **Pick the area** that owns the code: `tray` for `src/ui/Tray*`, `settings` for the
   Settings pages, `resident` for `src/app`, and so on. The first line of each area file
   names the code it covers, and every area already has its file.
2. **Pick an id,** `area.topic.name`. It needs three or more segments of lower-case
   letters, digits and single underscores. The topic is usually the class or feature
   (`tray.update`, `history.drag`); the name says what the string is (`title`, `body`,
   `left_out_files`). Each segment starts with a letter. A segment can't be a reserved
   word: C++ keywords and the names in `CPP_RESERVED` in `tools/strings/generate.py`
   (such as `linux`, `errno`, `major`). An entry can't also be the start of another id.
3. **Write the whole sentence** with `%{name}` placeholders. Declare each one in `params`:

   | Type | Use it for | Prints |
   | --- | --- | --- |
   | `string` | Text: a name, a reason, another entry's text | As given |
   | `path` | A file or folder path | As given |
   | `code` | A literal token the user sees, such as `{filename}` in a naming template | As given |
   | `int` | A count or number in an `Error.message`, the CLI or a log-like line | Plain digits: `1234` |
   | `number` | A count a window shows (C++ only) | The user's locale: `1,234` |
   | `size` | A byte count (not for shell or C) | `1.5 MB`, 1024-based |

   Write `%{name}`, never Qt's `%1`. A bare `{name}` is refused: pass the token as a
   `code` param.
4. **Add a plural** when a count changes the noun. Write `one`, `other` and
   `count = "<param>"`, where the param is an `int` or a `number`. The count can select
   grammar without appearing in either form, as in “Copied file” and “Copied files”.
   Every other param must appear in both forms. An entry with `translate = false` can't be plural. A
   substituted script can't use plurals either, because it has no count to choose with.
5. **Write the `context`:** who reads it, where, and what each param holds.
6. **Use it.** In C++, include `putgd/strings/<area>.h` and call the accessor:

   ```cpp
   #include "putgd/strings/tray.h"
   notify(putgd::strings::tray::update::title(), putgd::strings::tray::update::body(version));
   ```

   For any other program, add its name to `used_by` and use its form from the
   [table above](#programs-without-qt). `used_by` replaces the default `cpp`, so an entry
   C++ also uses lists both, as in `used_by = ["cpp", "gnome"]`. After a change to an `mcp` entry, regenerate the
   committed module:

   ```sh
   python3 tools/strings/generate.py --catalog src/strings/en --python tools/mcp/share_mcp/strings.py
   ```

A window or dialog title is a topic entry passed to `core.window.title`
(`%{topic} — put.gd`). The topic stays usable on its own as a heading.

### Lists

Join phrases into a sentence with `putgd::strings::list(items, Conjunction::And)`, `Or`
or `None` (`src/core/StringsList.h`). It writes "a and b", "a, b and c" or "a, b, c" from
the `core.list` entries. Each item must already be whole text from the catalog, or a
name. `putgd::strings::chained` ("2 and 4 and 5") exists only for the messages that have
always read that way; new text uses `list`.

### No gluing and no sentence surgery

- Don't build a sentence from pieces with `+`, `<<`, `append` or a chain of `.arg()`
  fragments. A catalog entry can't start or end with whitespace. Write each variant as
  its own whole entry.
- Don't cut, re-case or re-punctuate catalog text to fit it into another sentence: no
  chopping the full stop, lowering the first letter or cutting at the first clause. If one
  message sits inside another, give it its own clause form as a separate entry.
- Don't decide anything by comparing or searching the words shown. Decide on codes and
  state. That covers a widget's text, tooltip or title compared with, or searched for, a
  literal or a catalog string.

Treat stored messages and external text, including Qt file errors, as opaque.
Show the original text after a complete sentence when no clause exists.
A Uguu server refusal is a separate case. The worker quotes a short external
reply with a single final period. It removes a trailing period from that reply
before formatting the quote. The reply comes from the server, outside the catalog.

### The install script

Edit `packaging/install.sh.in`, never `packaging/install.sh`. In the template, a marker
names a `shell` entry of the `packaging` area:

| Marker | Becomes |
| --- | --- |
| `@'area.topic.name'@` | The English as one single-quoted shell word |
| `@"area.topic.name name=expr ..."@` | One double-quoted word, each `%{name}` replaced by the shell expression `expr` (no spaces, quotes or `@`), such as `$1` |
| `@=area.topic.name@` | The English as it is, inside a quoted here-document |

Lines that start with `#@` are notes, left out of the script. Then regenerate and commit
both files:

```sh
python3 tools/strings/substitute.py --catalog src/strings/en packaging/install.sh.in packaging/install.sh
```

Values that aren't text, such as `arch_libcrypto`, are also edited in the template.

### Checking a change

CMake runs the generator and the compiler checks the C++ accessors.
The release contracts run [the message composition guard](../../tests/ci/test_message_composition.py).
It checks for the punctuation, case changes and searches for English advice that
used to alter messages. `tools/strings/legacy-surgery.tsv` now lists only matches on
data such as DNS names, decimal points, OCR input and widget identifiers. Each row
gives the path, SHA-1 of the matched code, a reason starting with `not prose:` and an
optional occurrence count.
Delete an entry with its site.

Run the remaining checks directly from the repository root.

```sh
python3 tools/strings/generate.py --catalog src/strings/en --check tools/mcp/share_mcp/strings.py
python3 tools/strings/substitute.py --catalog src/strings/en --check packaging/install.sh.in packaging/install.sh
python3 tools/strings/scan.py --prose
```

The first two commands fail on stale generated files. The scanner lists potential
prose for review. It does not enforce the historical inventories in
`tools/strings/allow.tsv`, `allow-widget-text.tsv` or `legacy-self-parse.tsv`.
The [removed tests record](https://github.com/putgd/test-harness/blob/trunk/docs/testing/removed-tests.md) explains which checks
left CI in #2534 and #2539. For wording and layout checks, follow the
[UI catalog workflow](ui-catalog.md). Nightly and stable builds run the render
checks. Ordinary pull requests do not.

### Branches from before the catalog

A branch that started before the catalog still has literals. `tools/strings/migrate.py`
moves them:

1. Rebase onto `nightly`, then plan the literals the branch added:

   ```sh
   python3 tools/strings/migrate.py --rebase src/ui/MyWindow.cpp src/app/MyService.cpp
   ```

   It plans and rewrites C and C++ literals only. Move a literal in the GNOME extension,
   a shell script or the MCP helper by hand, even when its file is named. With no paths,
   it scans everything shipped. It writes a plan,
   `tools/strings/inventory.json`, that gives each literal an id, `%{name}` params named
   from its `.arg()` calls and a guessed type. Literals it can't rewrite safely (glued
   sentences, plurals, re-cased or self-parsed text) are marked `refuse`.
   `plural-candidate` marks a number before a plural noun.
2. Read the plan. Fix the ids, the param types (`int`, `number` or `size`) and the English
   where needed.
3. Apply it:

   ```sh
   python3 tools/strings/migrate.py --apply
   ```

   This rewrites each planned literal as its accessor call, adds the `#include`, and
   appends the entries to `src/strings/en/<area>.toml`. Entries it refuses stay in the plan
   and are printed. Fix those by hand, using the rules above.
4. `python3 tools/strings/migrate.py --plan PATH...` makes a fresh plan for the given
   files, and `--check` checks that every plan entry still matches exactly one literal.
5. Write a `context` worth reading for each new entry. Build, then run
   `python3 tools/ci/contracts.py release`. Don't commit `tools/strings/inventory.json` or
   `tools/strings/text-dump/`. They are working files; the migration's own records are
   in put.gd-evidence.
