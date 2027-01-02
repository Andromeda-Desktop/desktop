# Security

## Session locking

Andromeda keeps the current desktop visible while an `ext-session-lock-v1` client prepares a mapped lock surface for every active output. The client has up to 250 milliseconds to provide those surfaces, and key presses in that time reach no application. Andromeda then switches every output to the lock scene and reports the session as locked only after each active output has presented a secure frame.

If a client stalls or omits an output, the handoff continues after the deadline with an opaque compositor-owned blank. Its RGB color comes from `[colors].backdrop`; its alpha is always fully opaque. A client that exits after the secure handoff leaves this blank in place, so the desktop cannot be exposed by a crashed locker.

While the session is locked, no capture sees the desktop or the lock screen. Running screen and window captures (screencopy, export-dmabuf, image-copy) receive black frames and resume at unlock. A new window capture stops at once.

## Clipboard access for command-line programs

Programs that read or set the clipboard through the data-control protocols (`wl-paste`, `wl-copy`, and tools built on arboard or wl-clipboard-rs) can do so while a window of the same application has keyboard focus. A program inside a Terminal tab shares the Terminal's application identity, so it can paste images and copy text while that Terminal window is focused. Application identity is the app id of the program's systemd unit; a program outside any application unit never gets access this way.

When focus moves to another application, those programs see no selection, receive no data from earlier offers, and cannot set the clipboard. When one tries to copy, a notice names its application and offers to allow that one copy. The copy is cancelled when you close the notice or do not answer within 20 seconds; the application is then not asked about again until you have used one of its windows. The middle-click selection is cancelled without a notice. Trusted tools, such as the shell, the portal, Andromeda Link, and binaries granted in Settings, keep access regardless of focus. While the session is locked, only trusted tools can use the clipboard.

## X11 desktop input

X11 applications can request control of the pointer and keyboard through XTest. Steam uses this for its desktop controller mappings. Andromeda receives these requests through its native EIS backend and asks for permission before allowing desktop input.

Press Enter to allow the requesting application for the current Andromeda session. Any other non-modifier key or pointer click denies it. Allow and deny decisions last until Andromeda restarts. Input received through this XTest emulation path cannot approve another permission prompt.

While the session is locked, Andromeda releases held emulated keys and buttons and discards further emulated input. That input is not replayed after unlock. Physical input devices continue to work on the lock screen.

This requires Xwayland built with libei support. No Steam preload library, device permission change, or RemoteDesktop portal implementation is required for this XTest input path.

## Input capture

**Not available yet.** The compositor's part below is done, but `xdg-desktop-portal-andromeda` does not offer the portal, so applications such as Deskflow cannot use it.

With a matching portal backend, Andromeda supports version 2 of `org.freedesktop.portal.InputCapture`. Applications can request capture for keyboard and pointer sharing, then activate it by crossing an approved screen-edge barrier. Actual input events use the standard EI transport.

| Feature                                                 | Support                                                                   |
| ------------------------------------------------------- | ------------------------------------------------------------------------- |
| Keyboard events and modifiers                           | Supported                                                                 |
| Pointer motion, buttons, and scrolling                  | Supported                                                                 |
| Keyboard-only or pointer-only sessions                  | Supported; capability masks `1`, `2`, or `3`                              |
| Logical screen zones and exterior edge barriers         | Supported, including negative output positions and scaled outputs         |
| `CreateSession2`, `Start`, enable, disable, and release | Supported                                                                 |
| Permission persistence and restore tokens               | Optional explicit approval, for the application lifetime or until revoked |
| Clipboard sharing through the capture session           | Not supported                                                             |
| Touchscreen, tablet, and touchpad gesture capture       | Not supported                                                             |
| RemoteDesktop portal input injection                    | Not provided by InputCapture                                              |

When an application starts a new capture session, Andromeda displays its own permission prompt. Press Enter on a backend keyboard to allow that session once. If the application requests permission persistence, press **R** to remember approval for the lifetime shown in the prompt: while the application runs, or until revoked. Any other non-modifier key or pointer click denies it. Wayland virtual keyboards and emulated EI input cannot approve or remember capture. The application label is supplied by the requester; its name alone never restores permission.

Remembered approval is available to any application using the standard restore-token flow, including applications with an unidentified label. Applications must save and supply the token returned by the portal. Invalid, expired, or revoked tokens and requests for additional capabilities require fresh approval. Applications that do not request persistence continue to ask for each new session. Remembering input permission does not grant clipboard access.

Inspect and revoke grants with:

```sh
andromeda input-capture-permissions
andromeda input-capture-revoke <id>
andromeda input-capture-revoke all
```

Revocation stops sessions using the grant. Application-lifetime grants expire when the application's D-Bus connection disappears. Durable grants survive restarts and are stored privately in `$XDG_STATE_HOME/andromeda/input-capture-permissions.json`, defaulting to `~/.local/state/andromeda/input-capture-permissions.json`. Treat restore tokens as private credentials; the permission listing never exposes them.

Enabling a session arms its barriers. Capture begins only when Andromeda detects a permitted crossing. While a capability is captured, its events go to the approved EI receiver instead of local clients. Press **Ctrl+Alt+Escape** on a backend keyboard to stop capture and restore local control. The application must enable the session again before another crossing can activate capture.

Locking, VT/session deactivation, transport failure, and session closure stop capture. Output geometry changes disable capture and invalidate its barriers. Touchscreen and tablet input also restore local control. Pointer constraints, held pointer buttons, and compositor grabs prevent a barrier from taking over an existing interaction. Held input is released during handoff so it cannot remain pressed after capture ends. Lock-screen input is never exported.

Install matching versions of Andromeda and the portal backend. The portal frontend must support InputCapture; version 2 calls require a frontend exposing version 2. The integration checks exercise the real `xdg-desktop-portal` 1.22.1 frontend. No configuration option or additional libei package is needed in Andromeda.

For Deskflow with multiple monitors, use version 1.27 or newer. Deskflow 1.26 can submit duplicate barrier IDs and fail to arm capture.

## Global shortcuts

Apps get keys that work while another window has focus (push-to-talk, recorder controls) through the GlobalShortcuts portal. A key reaches an app this way only after one of these:

- You approve the app's shortcuts on the compositor page. Only Enter on a physical keyboard approves; any other key, a click or a virtual keyboard denies. Long lists span several pages.
- Your config assigns the shortcut:

```toml
[global_shortcuts."com.obsproject.Studio"]
"start-recording" = "Mod+Shift+R"
"pause" = ""        # disables the shortcut
```

Compositor keybinds always win over a global shortcut, and two apps never share a trigger: the app approved first keeps it. A pressed shortcut and its release never reach the focused window. Lock, a keyboard shortcuts inhibitor, input capture and the approval page end held shortcuts at once.

Approvals are stored privately in `$XDG_STATE_HOME/andromeda/global-shortcuts.json` (default `~/.local/state/andromeda/global-shortcuts.json`). A file that cannot be read is reported and never overwritten. Inspect and revoke with:

```sh
andromeda global-shortcuts
andromeda global-shortcuts-revoke <app-id>
andromeda global-shortcuts-revoke all
```

## Sandboxed Wayland clients

Andromeda supports version 1 of the [Wayland security-context protocol](https://wayland.app/protocols/security-context-v1). It is always enabled.

A sandbox engine can create a restricted Wayland connection and label it with the sandbox engine, application, and instance. Andromeda then limits the protocols available through that connection. This does not create the sandbox. The only permission prompt is for [overlays](#overlays).

### Restricted capabilities

Restricted clients retain the protocols needed for ordinary windows, rendering, focused input, clipboard use, output discovery, idle inhibition, and activation. Andromeda withholds compositor-wide authority, including:

- Screen and window capture
- Direct access to the input-capture bridge
- Virtual input and input-method ownership
- Clipboard-manager access
- Session locking
- Gamma and output configuration
- Global workspace and window control
- Creation of nested security contexts

Trusted host services such as xdg-desktop-portal can mediate privileged operations for a sandboxed application.

Android apps (sandbox engine `Droiduin`) can also attach a window to the window of the app that opened it (`zxdg_importer_v2`), so that a question one app asks for another shows over it. Attaching takes a random handle that only the other app can give away.

New protocols remain hidden from restricted clients until they receive a security review.

### Overlays

Restricted clients can use layer shell, for example a game overlay that draws above a fullscreen game. The first layer surface of each application waits for consent: an **Allow screen overlay?** panel names the application ID, and the surface stays hidden until you answer.

| Key                  | Result                                                                              |
| -------------------- | ----------------------------------------------------------------------------------- |
| **Enter**            | Allow the application for this Andromeda session.                                   |
| **R**                | Allow it until you revoke it. Only a physical keyboard can choose this.            |
| Any other key, click | Deny it for this session. Its layer surfaces close; the application keeps running. |

The lock screen hides the panel without an answer, and the panel returns after unlock. A `[[security_context_rule]]` that lists `zwlr_layer_shell_v1` skips the panel. Remembered applications are stored in `$XDG_STATE_HOME/andromeda/layer-shell-permissions.json`.

```sh
andromeda layer-shell-permissions                # remembered applications
andromeda layer-shell-revoke org.flatpak/com.example.App   # or: all
```

A revoke forgets the answer for this session too and closes the application's layer surfaces, so its next surface asks again. Applications are named `sandbox_engine/app_id`.

### Per-application grants

Use `[[security_context_rule]]` when a sandboxed application genuinely needs a protocol without a portal equivalent:

```toml
[[security_context_rule]]
match.sandbox_engine = 'org\.flatpak'
match.app_id = 'org\.example\.Launcher'
allow_globals = ["zwlr_layer_shell_v1"]
```

A sandboxed application never gets the privileged protocols, whatever a rule lists: the clipboard managers (`ext_data_control_manager_v1`, `zwlr_data_control_manager_v1`), screen capture, the virtual keyboard and pointer, and the shell's own. Run a clipboard manager outside a sandbox.

| Selector               | Description                                                |
| ---------------------- | ---------------------------------------------------------- |
| `match.sandbox_engine` | Exact regular-expression match against the sandbox engine. |
| `match.app_id`         | Exact regular-expression match against the application ID. |

`allow_globals` lists additional Wayland globals to expose. Every matching rule contributes its values.

Selectors are optional. A rule without selectors applies to every restricted client, so avoid broad grants. Patterns match the complete value rather than a substring. Either selector takes one pattern or an array of them, and any one of them matching is enough.

Rules are additive and cannot remove the base protocol set. `wp_security_context_manager_v1` remains blocked even if listed. Changes apply only to new connections, so restart an application after changing its grants.

Invalid entries are ignored with a configuration warning.

### Security boundary

The protocol restricts one Wayland connection. It does not restrict files, processes, devices, networking, D-Bus, X11, or other host interfaces.

For the restriction to matter, the sandbox must expose only its restricted Wayland socket. It must also control access to:

- Andromeda IPC through `$ANDROMEDA_SOCKET`
- Host D-Bus services
- X11 through `$DISPLAY`
- Devices and other host resources

The sandbox engine supplies the application metadata, so a grant is only as trustworthy as that engine. Clients connected through the ordinary Wayland socket are not told apart from each other by a rule; the privileged protocols go only to Andromeda's own programs and the ones you approve.

Treat security contexts as one part of a sandbox boundary, not as complete application isolation.
