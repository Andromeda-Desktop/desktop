# Credits

Andromeda stands on the work of many open projects. This page names each one, what it does here and its licence. The
notices that come with their code are in [NOTICE](NOTICE), and the licence texts in [licenses/](licenses).

## Where Andromeda began

**[Noctalia](https://github.com/noctalia-dev)** (MIT): the shell began from the Noctalia shell, the compositor from
[Umbriel](https://github.com/noctalia-dev/umbriel) and the portal from
[its portal](https://github.com/noctalia-dev/xdg-desktop-portal-umbriel). Many later fixes and features came from them
too. Thank you to Lemmy, Ly-sec and all contributors, and to MrDowntempo and
[SaberJ2X](https://www.reddit.com/user/SaberJ64/), who drew the Noctalia owl and its mascot Talia. Andromeda has a logo
of its own.

## Code that Andromeda holds or is built from

| Project | What it does here | Licence |
| --- | --- | --- |
| [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) | The base of the compositor, with our patches | MIT |
| [SceneFX](https://github.com/wlrfx/scenefx) | The start of andromedafx, which draws glass, blur and shadows | MIT |
| [libliftoff](https://gitlab.freedesktop.org/emersion/libliftoff) | Puts windows on display planes, with our patches | MIT |
| [greetd](https://git.sr.ht/~kennylevinsen/greetd) | The login manager, with our patches | GPL-3.0-only |
| [Ghostty](https://github.com/ghostty-org/ghostty) (libghostty-vt) | The terminal in Terminal and Files | MIT |
| [Highway](https://github.com/google/highway), [simdutf](https://github.com/simdutf/simdutf), [uucode](https://github.com/jacobsandlund/uucode) | Parts of libghostty-vt | BSD-3-Clause, MIT, MIT |
| [claude-code-acp](https://github.com/kkestell/claude-code-acp) by Haruki Tosa and Kyle Kestell | The start of Terminal's agent sessions | MIT |
| [tree-sitter](https://tree-sitter.github.io) and its [grammars](apps/editor/subprojects) | Colours and outlines in the Text Editor | MIT, INI Apache-2.0 |
| [Luau](https://luau.org/) | The language of plugins | MIT |
| [Material Color Utilities](https://github.com/material-foundation/material-color-utilities) | Colours from the wallpaper | Apache-2.0 |
| [Wuffs](https://github.com/google/wuffs) | Safe picture decoders | Apache-2.0 or MIT |
| [fzy](https://github.com/jhawthorn/fzy) by John Hawthorn | How search ranks what matches | MIT |
| [nanolight](https://github.com/justrach/nanolight) by Rach Pradhan | How search forgives a typo | MIT |
| [WordCraft](https://github.com/storytold/wordcraft) and [craft-libs](https://github.com/storytold/craft-libs) by the ArtCraft team and contributors | The start of the engine that opens, lays out and saves Word files in the Viewer | MIT or Apache-2.0 |
| [BetterOffice](https://github.com/openooxml/betteroffice) by Elia Hilse and the OpenOOXML project | How wide the letters of Word's fonts are, so a page breaks where Word breaks it | Apache-2.0 |
| [Galaxy-Renderer](https://github.com/beltoforion/Galaxy-Renderer) by Ingo Berg | The model of the galaxy | BSD-2-Clause |
| [speaker-tuning-to-easyeffects](https://github.com/antoinecellerier/speaker-tuning-to-easyeffects) by Antoine Cellerier | Reads the speaker tuning of Dolby, Sonitude and Surface drivers | MIT |
| [JSON for Modern C++](https://github.com/nlohmann/json), [toml++](https://github.com/marzer/tomlplusplus), [stb](https://github.com/nothings/stb) | JSON, settings files, resizing pictures | MIT |
| [KDE](https://invent.kde.org/libraries/plasma-wayland-protocols), [GTK](https://gitlab.gnome.org/GNOME/gtk) and [xdg-desktop-portal](https://github.com/flatpak/xdg-desktop-portal) interface files | App menus, title bars, portals | LGPL-2.1-or-later |
| [Wayland](https://wayland.freedesktop.org/), [wlr](https://gitlab.freedesktop.org/wlroots/wlr-protocols) and [Hyprland](https://github.com/hyprwm/hyprland-protocols) protocols | How apps and the desktop talk | MIT and alike, BSD-3-Clause |

The Rust parts link several hundred crates. Each package lists its own, with their licences and texts, in
`rust-crates.txt` (made by [tools/rust-notices.py](tools/rust-notices.py)). The largest are
[Tokio](https://tokio.rs), [zbus](https://github.com/z-galaxy/zbus), [serde](https://serde.rs),
[rten](https://github.com/robertknight/rten), which runs the models, [Lofty](https://github.com/Serial-ATA/lofty-rs)
and, on Arch, [alpm.rs](https://github.com/archlinux/alpm.rs) (GPL-3.0).

## Fonts, icons and data

| Project | What it does here | Licence |
| --- | --- | --- |
| [Tabler Icons](https://tabler.io/icons) by Paweł Kuna | The icons | MIT |
| [Riyan Resdian on Noun Project](https://thenounproject.com/creator/yaicon/) | The plug icon, as Noctalia credits it | See the Noun Project |
| [Outfit](https://github.com/Outfitio/Outfit-Fonts) | The wordmark | OFL-1.1 |
| Amita, Baloo 2, Bebas Neue, Bricolage Grotesque, Cormorant Garamond, Dancing Script, Doto, DSEG7, Fraunces, Great Vibes, Instrument Serif, JetBrains Mono, Kalam, Kaushan Script, Mukta, Nunito, Ranga, Recursive, Sacramento, Space Grotesk, Tillana, Tiro Devanagari Hindi, Unbounded | The clocks of the lock screen and the greetings, by the authors named in [each font's licence](andromeda-ui/assets/fonts/lock) | OFL-1.1 |
| [Noto Serif Devanagari](https://github.com/notofonts/devanagari) by Google | The letters that stand in for Preeti and other old Nepali fonts | OFL-1.1 |
| Inter, Source Sans 3, Source Serif 4 and JetBrains Mono | What Word files are drawn in when no other font has the letters, by the authors named in [each font's licence](andromeda-office/engine/word-fonts/fonts) | OFL-1.1 |
| [Moby Hyphenator II](https://www.gutenberg.org/ebooks/3204) by Grady Ward | English words | Public domain |
| [Unicode and CLDR](https://home.unicode.org) | Emoji, characters and their names | Unicode License v3 |
| [Adobe Glyph List](https://github.com/adobe-type-tools/agl-aglfn) by Adobe | Which letter a glyph of a PDF is | BSD-3-Clause |
| [GeoNames](https://www.geonames.org/) | Cities on the map and in the world clock | CC BY 4.0 |
| [Natural Earth](https://www.naturalearthdata.com/) | Land and borders on the map | Public domain |

## Models

They run on your computer.

| Model | What it does here | Licence |
| --- | --- | --- |
| [PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR) by PaddlePaddle | Reads the text in pictures | Apache-2.0 |
| [Depth Anything V2 Small](https://huggingface.co/depth-anything/Depth-Anything-V2-Small) | Finds what stands in front in a wallpaper | Apache-2.0 |
| [FastConformer](https://huggingface.co/nvidia/stt_en_fastconformer_hybrid_large_streaming_multi) by NVIDIA | Listens: captions and voice typing | CC BY 4.0 |
| Piper voice en_US-ljspeech-medium by [Bryce Beattie](https://brycebeattie.com/files/tts/), from the [LJ Speech](https://keithito.com/LJ-Speech-Dataset/) recordings | Reads aloud | Public domain |

## Libraries and programs from your system

Andromeda uses these from your distribution's own packages, which bring their licences with them.

**Drawing and text:** [Mesa](https://www.mesa3d.org/) or [libepoxy](https://github.com/anholt/libepoxy) (MIT),
[Cairo](https://www.cairographics.org/) (LGPL-2.1 or MPL-1.1), [Pango](https://pango.gnome.org/) (LGPL),
[HarfBuzz](https://harfbuzz.github.io/) (MIT), [FreeType](https://freetype.org/) (FTL or GPL-2.0),
[Fontconfig](https://www.fontconfig.org/) (MIT), [FriBidi](https://github.com/fribidi/fribidi) (LGPL-2.1),
[librsvg](https://gitlab.gnome.org/GNOME/librsvg) (LGPL-2.1), [Pixman](https://www.pixman.org/) (MIT),
[Little CMS](https://www.littlecms.com/) (MIT), and the fonts Inter, Fira Code and Noto (OFL-1.1).

**Screens, input and windows:** [Wayland](https://wayland.freedesktop.org/), [libinput](https://www.freedesktop.org/wiki/Software/libinput/),
[libei](https://gitlab.freedesktop.org/libinput/libei), [libxkbcommon](https://xkbcommon.org/),
[libdrm](https://gitlab.freedesktop.org/mesa/libdrm), libdisplay-info, libseat and XCB (MIT), and
[xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite) (MPL-2.0), which runs X11 apps.

**Pictures, sound and video:** [libwebp](https://developers.google.com/speed/webp) and
[libjxl](https://github.com/libjxl/libjxl) (BSD-3-Clause), [libheif](https://github.com/strukturag/libheif)
(LGPL-3.0), [Glycin](https://gitlab.gnome.org/GNOME/glycin) (MPL-2.0 or LGPL-2.1), [PipeWire](https://pipewire.org/)
and [WirePlumber](https://pipewire.pages.freedesktop.org/wireplumber/) (MIT),
[libsndfile](https://libsndfile.github.io/libsndfile/) (LGPL-2.1), [GStreamer](https://gstreamer.freedesktop.org/)
(LGPL-2.1), [FFmpeg](https://ffmpeg.org/) (GPL-2.0 or GPL-3.0 as distributions build it, LGPL-2.1 in the Mac app),
which reads, cuts and joins videos, [mpv](https://mpv.io/) (GPL-2.0-or-later) and [eSpeak
NG](https://github.com/espeak-ng/espeak-ng) (GPL-3.0).

**Documents, numbers and data:** [Poppler](https://poppler.freedesktop.org/) (GPL-2.0 or GPL-3.0),
[qpdf](https://qpdf.sourceforge.io/) (Apache-2.0), which reads and writes PDFs, [GnuTLS](https://www.gnutls.org/)
(LGPL-2.1), which seals them, [CUPS](https://openprinting.github.io/cups/) (Apache-2.0),
[libqalculate](https://qalculate.github.io/) (GPL-2.0-or-later), [SQLite](https://sqlite.org/) (public domain),
[libxml2](https://gitlab.gnome.org/GNOME/libxml2) and [MD4C](https://github.com/mity/md4c) (MIT),
[libical](https://libical.github.io/libical/) (MPL-2.0 or LGPL-2.1),
[libqrencode](https://github.com/fukuchi/libqrencode) (LGPL-2.1) and [ICU](https://icu.unicode.org/) (Unicode License v3).

**System and security:** [GLib](https://gitlab.gnome.org/GNOME/glib) (LGPL-2.1),
[sdbus-c++](https://github.com/Kistler-Group/sdbus-cpp) (LGPL-2.1 with an exception), [systemd](https://systemd.io/)
(LGPL-2.1), [polkit](https://github.com/polkit-org/polkit) (LGPL-2.0), [Linux-PAM](https://github.com/linux-pam/linux-pam)
(BSD-3-Clause or GPL), [libsecret](https://gitlab.gnome.org/GNOME/libsecret) (LGPL-2.1),
[libsodium](https://doc.libsodium.org/) (ISC), [OpenSSL](https://www.openssl.org/) (Apache-2.0),
[curl](https://curl.se/libcurl/) (curl), [Flatpak](https://flatpak.org/) (LGPL-2.1), [jemalloc](https://jemalloc.net/)
(BSD-2-Clause), [ddcutil](https://www.ddcutil.com/) (GPL-2.0), [gocryptfs](https://nuetzlich.net/gocryptfs/) (MIT) and
[scrcpy](https://github.com/Genymobile/scrcpy) (Apache-2.0).

## Services

Andromeda asks these for data when you use what needs them: [Open-Meteo](https://open-meteo.com/) (weather and places,
CC BY 4.0), [Flathub](https://flathub.org/) and [ODRS](https://odrs.gnome.org/) (apps and reviews),
[exchange-api](https://github.com/fawazahmed0/exchange-api) and [FloatRates](https://www.floatrates.com/) (exchange
rates), [KLIPY](https://klipy.com/) (GIFs) and [Fluent Emoji](https://github.com/microsoft/fluentui-emoji) by
Microsoft (stickers, MIT). Player asks [LRCLIB](https://lrclib.net/) for the words of a song, after you say it may.

## Special thanks

- The **Wayland** community, for the future of Linux desktop graphics
- **niri**, **Hyprland**, **Sway**, **labwc** and **MangoWC**, whose compositors taught us much
- Everyone who has used Andromeda and Noctalia, reported a fault or sent a fix

## Licence

Andromeda is under GPL-3.0-or-later ([LICENSE](LICENSE)). Each project above keeps its own licence. Is one missing, or
credited wrongly? Please [tell us](https://github.com/Andromeda-Desktop/desktop/issues).
