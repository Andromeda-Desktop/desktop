# Player for macOS (arm64, macOS 26)

`.github/workflows/check-macos-player.yml` builds the app on a Mac, smoke-tests it
and, for a libdesk-v* or player-v* tag, uploads Andromeda-Player-VERSION-macos-arm64.zip
to that release and Andromeda-Player-macos-arm64.zip to the Latest release. Like the
Terminal it is signed ad hoc and not notarized. Start from a Cocoa Player executable,
not the Linux appd module. A cross-built stage is not evidence of playback. Do not
distribute the fixture or treat the test manifest as a production dependency list.

From the repository root, with the same Linux LLVM and librsvg tools as Terminal:

```
tools/macos/deps.py --media
python3 tools/stage-macos.py /path/to/andromeda-player ~/.cache/andromeda-mac/deps \
  ~/.cache/andromeda-mac/deps/share/licenses/Inventory.json output-directory
```

`tools/macos/player.sh` runs both and builds the launcher. `deps.py --media` builds
FFmpeg and libmpv from the source archives pinned in it, under the LGPL: FFmpeg
without --enable-gpl, --enable-version3 or --enable-nonfree, mpv with -Dgpl=false;
the build stops when FFmpeg's configured licence or mpv's config.h says otherwise.
libplacebo, libass and dav1d come from Homebrew bottles like the toolkit's dependencies.

The output directory must exist. The tool never overwrites an existing Andromeda
Player.app. The prefix supplies lib/, share/fontconfig/conf.avail and
share/licenses/angle/LICENSE as in tools/macos/deps.py. The inventory is a JSON
object keyed by private dylib basename; it may list more than the app loads.
Each value has these fields:

- sha256: lowercase digest of the original, unmodified file under lib/
- source: the corresponding source archive reference (and the bottle, if one)
- licence: SPDX expression; a shipped library needs an alternative without GPL or AGPL
- notice: path relative to share/licenses/ for its license and build notices

The bundle gets the libraries that bundle-libdesk.sh finds in the launcher's and
libmpv's closure; `Contents/Resources/licenses/Inputs.json` lists exactly those
entries, with one notice per library. The recipe checks hashes, closure and SPDX
expressions, not legal clearance. Input digests are not digests of the staged
dylibs: install names are rewritten by bundle-libdesk.sh.

The toolkit's fonts, icons and translations are copied to `Contents/Resources/assets`.
Like the Terminal bundle, this omits desktop wallpapers.

The executable links avformat and avutil and lazily opens
`@executable_path/../Frameworks/libmpv.2.dylib`. Finder's MP3 and MPEG-4
associations are Alternate, never a request to replace the user's default.
app.toml keeps these settings under `candidates.macos-arm64`; its `targets` list
only the Linux staging of tools/stage-app.py.

Run `tools/tests/player_macos_test.sh` with llvm-mc and ld64.lld to exercise the
stager with minimal Mach-O fixtures. `tools/macos/player-smoke.sh` runs on the CI
Mac: a cold Launch Services open of a local H.264/AAC clip, a drawn video frame,
decoded audio, and a second clip opened into the running app. The native check
below covers what CI cannot see or hear.


## Native video check

Build the `andromeda-player` Meson target for Darwin with the same arm64 macOS
26 SDK/toolchain and ANGLE prefix as Terminal, with the reviewed Player pkg-config
headers and media libraries available to that toolchain. The Darwin target links
libdesk statically and does not install the appd module or D-Bus service.

The Cocoa video plane is separate from the UI layer and does not receive input.
It uses an isolated EGL context with the existing ANGLE backend. libmpv callbacks
enqueue at most one UI-thread wake at a time. A display link services pending
draws only while the window is visible, and a draw that fails can retry on one
of the next three visible refreshes. There is no periodic redraw timer.
The Linux Wayland video surface is unchanged. The first slice does not implement
macOS screen-sleep inhibition or platform media controls.

On a clean Apple Silicon Mac without Andromeda installed, test a local H.264/AAC
MP4 from Finder with no network. Check for moving video and audible audio, pause
and resume, resize while paused (including moving between display scales),
switch to another file, close during playback, and reopen from Finder. Check that
controls still accept input while video plays beneath them. Cover or minimize
the playing window, verify there are no video swaps while hidden, then uncover
and check that it presents again. Repeat while paused, resize and move to a
different scale, and confirm that the paused picture redraws without playback
resuming. Record the package
digest, platform version, and what actually ran; loader and fixture checks do
not replace this test.
