# Screenshots and recording

The approved picture is `capture.webp` beside this file. This note says who owns what and how the parts meet.

## Owners
- **Held screens:** `StillCapture` in the compositor. `capture_still` of `dsk_shell_v1` holds the next frame of every screen and hands the shell the same buffers, with the windows and their places. The object is the lifetime: a shell that dies releases the screens.
- **Taking a picture:** `CaptureSession` in `shell/src/capture/capture_session_owner`. Its states are `Idle`, `Stilling`, `Selecting`, `Reading` and `Delivering`, and the timer of the new bar adds one; one pure `transition()` changes them. Each session has an id, and a reply with another id is dropped.
- **Recording:** `recording::transition()` and `ScreenRecorder`. A recording and a screenshot never touch each other's state.
- **Bar and selection:** `capture_overlay` and `capture_bar`. The bar takes its modes from one list; a recording is a mode in it.
- **Mark-up:** an app of its own. `AnnotationDocument`, `annotation_raster` and `annotation_frame` are the only drawing model.
- **Codes and colors:** `code_reader` and `color_reader`, functions without a window. The bar and the preview show their buttons.
- **Clipboard and files:** `ClipboardService` and `ScreenshotService`. No other part writes the clipboard or the Screenshots folder.

## One path of a picture
Print, `capture_still`, selection, crop on the graphics chip, clipboard offered at once, encode on worker threads, file and history. With the mark-up window the picture goes out with the effect `OpenEditor` and comes back with the event `Deliver`.

## How the parts meet
- **A window** is named by its `ext_foreign_toplevel_handle_v1` identifier everywhere: `WindowTarget::identifier`, the `window` event of `dsk_still_v1` and the portal's restore data. It is known before the still and stays valid after it.
- **Pictures for a recording** come from our screen cast portal. The bar has already asked which area, window or screen, so the recorder names the source and no second question opens. Only the owner of the shell's bus name gets this, and only for a screen cast; every other caller still comes through the portal's frontend.
- **A surface that stays out of captures** uses `set_capture_excluded` of `dsk_surface_v1`, version 35. `set_secure` paints black instead and is for private content.
- **The frame around a picture** is drawn by `annotation_frame`. `screenshot_backdrop` goes with the old editor.
- **Sound** is AAC, or Opus where no AAC encoder is installed. A recording never goes silent without telling the user.

## Cases every part handles
- HDR screens, two screens with different scale, a screen that is unplugged or changes its mode, the lock, a full disk, a restart of the shell.
- The lock screen is never captured.
- Private windows stay out of every picture and recording.
- No work on the desktop's main thread takes longer than 2 ms.
