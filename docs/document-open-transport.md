# Document Open transport contract

This fixture exercises the existing `org.freedesktop.Application.Open(as, a{sv})`
receiver on a disposable session bus, including D-Bus service activation before
the selected app starts. It checks URI order, byte preservation, one call per
batch, and precedence and non-inheritance of startup data. Build and run
`meson test -C <andromeda-app-kit-build> single_instance document_open_bus` on Linux.

No sender, default handler, compositor focus, workspace, app window behavior, or
fallback rules change here. A native receipt means the handler got the request,
not that it displayed a document or acquired focus. Startup data can request normal compositor activation. It confers no additional
authority to select, move or raise a different window.

## Gate for a sender pilot

1. Freeze the exact selected desktop entry and a nonempty, ordered URI batch.
   This is not bare application activation, an explicit desktop action, or
   `FileManager1.ShowItems` (reveal). Never infer a handler from a title, app-ID
   hint or window class.
2. Use standard `Open` for an eligible explicitly selected D-Bus application.
   Serialize a launch's optional startup data once, unchanged. Across separate
   deliveries of one gesture, pass foreground data to at most one accepted
   dispatch. An acknowledgement only means transport acceptance.
3. Fallback to the same entry only with positive evidence of non-delivery
   (validation before dispatch, or a proven bus-level non-delivery). Timeout,
   disconnect after dispatch, generic errors or ambiguous responses are not
   permission to try again. A recipient can report failure after acting.
4. Keep the normal paths for portal/sandbox/Flatpak/Snap, terminal and custom
   launch commands, legacy Exec and clients that ignore startup data. Keep
   quoting, encoding and `%f/%u` vs `%F/%U` behavior. Don't substitute another
   default handler or forward platform-specific identities across a boundary.

The sender tests must cover these outcomes with a real disposable bus and an
explicitly chosen handler. In particular, simulate an accepted-but-delayed
reply and assert no second Open and no fallback Exec. These cases are not
covered by the receiver-only fixture.
