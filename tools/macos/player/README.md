# Unsigned Player candidate (arm64, macOS 26)

This is an offline staging step, not a supported target or a release. Start from a
Cocoa Player executable, not the Linux appd module. A cross-built stage is not
evidence of playback. Do not distribute the fixture or treat the test manifest
as a production dependency list.

From the repository root, with the same Linux LLVM and librsvg tools as Terminal:

```
python3 tools/stage-macos.py /path/to/andromeda-player /path/to/prefix reviewed.json output-directory
```

The output directory must exist. The tool never overwrites an existing Andromeda
Player.app. The prefix supplies lib/, share/fontconfig/conf.avail and
share/licenses/angle/LICENSE as in tools/macos/deps.py. Provide a reviewed JSON
object keyed by **every** private dylib basename (including transitive dependencies).
Each value has these fields:

- sha256: lowercase digest of the original, unmodified file under lib/
- source: the corresponding source revision or source archive reference
- notice: path relative to share/licenses/ for its license and build notices

The media owner must supply the actual pinned FFmpeg/libmpv build, notices, patches
and distribution review. There is no automatic download or Homebrew fallback.
The recipe checks hashes and closure, not legal clearance. Input digests are not
digests of the staged dylibs: install names are rewritten by bundle-libdesk.sh.

The toolkit's fonts, icons and translations are copied to `Contents/Resources/assets`.
Like the Terminal bundle, this omits desktop wallpapers.

The executable links avformat and avutil and lazily opens
`@executable_path/../Frameworks/libmpv.2.dylib`. Finder's MP3 and MPEG-4
associations are Alternate, never a request to replace the user's default.
The app definition retains linux-native as its only supported target.

Run `tools/tests/player_macos_test.sh` with llvm-mc and ld64.lld to exercise the
stager with minimal Mach-O fixtures. Before enabling the target, prove the actual
Cocoa build, native video surface, Finder cold and running opens, relocation,
offline playback and track switching on a clean Mac. Audit receipt and runtime
loads, then sign nested code and the bundle, notarize and verify Gatekeeper
through the release owner separately.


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
not replace this test. Keep this install unsigned and private until the native
checks pass and the release owner arranges signing and notarization.

## Player build check

This one-off probe is for a PR from `player/macos-ci-probe` to
`player/macos-video` in the same repository. Keep it separate from release CI.
It checks GitHub's merge commit against the integrated d8147094 base.
The workflow records the merge and parent revisions, host, SDK, input digest,
launcher digest and private dependency graph. Only text evidence is uploaded.

The build uses the existing arm64 macOS 26 cross file, ANGLE, source-built
Cairo and libdesk dependency preparer. The Homebrew build tools and runner SDK
are not frozen. `ci-inputs.json` pins CI bottle archives, **not** a reviewed
distribution inventory. To refresh, take the ordered closure of `deps.py`'s
roots plus mpv from one Homebrew formula snapshot, excluding mpv's CLI-only
yt-dlp and separate MoltenVK runtime. Record the arm64_tahoe (or all) bottle
SHA-256 values in dependency order, and Cairo's upstream version and digest.
Check the resulting graph before updating. The original Terminal invocation
still resolves its own roots.

This check compiles Player, runs the scheduling, document-routing and staging tests,
then inspects a temporary copy of the real executable and private dylibs
after relocation. Missing imports, missing libmpv API exports and external
load paths fail the check. It neither launches the modified binary nor signs
it. Finder, rendered video, audio and distribution still require the native
checks and separate reviewed inputs above.
