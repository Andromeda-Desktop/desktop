# Andromeda Text Editor (development build)

Run from the repository root in a Linux Wayland development session with the
normal libdesk-app dependencies, GCC 14+, Python 3, Meson, Ninja and just.
Build the matching shared libdesk rather than loading an older installed one.

```sh
just build editor
just test editor
./apps/editor/build/andromeda-editor ./README.md
```

For a clean checkout, the focused equivalent is:

```sh
tools/build.sh meson setup apps/editor/build apps/editor --buildtype=debug -Ddebug=false -Dlibdesk-app:shared_app_lib=true
tools/build.sh ninja -C apps/editor/build -j2 andromeda-editor storage_test recovery_client
tools/build.sh meson test -C apps/editor/build --no-rebuild --print-errorlogs editor_storage editor_recovery
tools/build.sh meson setup libdesk-ui/build libdesk-ui --buildtype=debug -Ddebug=false
tools/build.sh ninja -C libdesk-ui/build -j2 text_document_test
tools/build.sh meson test -C libdesk-ui/build --no-rebuild --print-errorlogs text_document
```

Run setup only for new build directories. The launcher and appd module share
the same entry point. This build includes a desktop file and D-Bus service
template, but does not install a package or change file associations. Use the
standalone binary above to test an uninstalled build. A running ordinary Editor
can receive forwarded opens; exit other versions before testing a new one.

Syntax highlighting is optional. With tree-sitter installed, Meson looks for
C, C++, Rust and Python grammar sources under
`/usr/src/tree-sitter/<language>/<version>/parser/src/` (language directories
`c`, `cpp`, `rust`, `python`). Override the base with `-Dgrammar_root=PATH`.
No grammars are downloaded by the build. Without a compatible parser the
document is still editable as plain text.

## Use with Git

From this checkout, with a path that does not contain shell metacharacters:

```sh
GIT_EDITOR="'$PWD/apps/editor/build/andromeda-editor' --wait" git commit
```

Use `andromeda-editor --wait [--] FILE...` for local paths. Prefix a leading
dash with `--`. Each invocation opens its own temporary window from **disk**,
not unsaved changes in other windows. Multiple paths share that window.
Repetitions of the same path are deduplicated. This mode does not restore
prior documents, autosave drafts or change the normal editor's recent list.
It does not require a running editor, a daemon, or an extra socket.

* Press **Ctrl+S** on each requested file, then **Ctrl+W** to close it.
  Saving alone does not release Git. The last requested tab closes the window.
  Closing a tab or the window with unsaved text asks Save, Don't Save or
  Cancel: Save writes the file and closes as above, Don't Save closes without
  saving (status 1), Cancel keeps the tab and the caller waiting.
* **0** means every target was explicitly saved and closed cleanly and its
  saved version was still on disk at the final check. Explicitly saving an
  unchanged, prefilled message counts as accepting it.
* **1** means cancellation or failure. Closing without saving, changing text
  again after saving, saving only to another path, an unavailable GUI, or an
  external edit invalidating a saved version cannot silently accept the edit.
  Process termination may also produce a signal status. Closing is not undo:
  a completed explicit save is not rolled back. A caller ignoring exit codes
  may not distinguish cancellation.
* **2** means invalid arguments. Missing files in an existing directory are
  created only by an explicit save. Read-only or unsupported targets fail.
  Wait mode is a focused external edit, not a general project workspace.

For a manual check, use a disposable Git repository. Stage a file, start a
commit with the command above, type a message and save. Verify the caller is
still waiting. Close the tab and verify the commit subject. Run again with
`git commit --amend` and close without saving: HEAD must not change. Try two
invocations on the same file; a save by one must not silently overwrite an
intervening write by the other.

## File compatibility

UTF-8 with or without BOM and BOM-marked UTF-16 LE/BE are supported. Unchanged
files preserve LF, CRLF, CR, mixed endings and the presence or absence of a
final newline. Mixed endings remain literal; conversion is not offered as a
lossless operation. Malformed sequences, embedded NUL and unknown codec tags
are rejected; there is no code-page guessing or comprehensive binary detection.
Files over 100 MB are read-only in chunks, without UTF-16 chunk support. Symlink
and hard-link replacement is refused. Explicit writes use version and digest
checks plus a sibling-file publication step. Filesystems without atomic exchange
can refuse replacement; use Save As. Do not rely on this build to preserve
special permissions or arbitrary metadata.

The recovery suite uses real worker completion and separate test processes,
not a GUI. Physical input, accessibility, GPU timing, packaging and upgrades
need independent validation.
