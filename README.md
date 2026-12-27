<p align="center">
  <img src="andromeda-ui/assets/andromeda.svg" width="128" alt="Andromeda logo">
</p>

<h1 align="center">Andromeda</h1>

<p align="center">A calm, glass desktop for Linux, with your phone built in.</p>

<p align="center">
  <img src="docs/screenshots/hero.jpg" alt="The Andromeda desktop with a Files window and the control center">
</p>

| | |
| --- | --- |
| ![Search](docs/screenshots/search.jpg) **Search:** apps, files, clipboard and emoji from one box | ![Overview](docs/screenshots/overview.jpg) **Overview:** every workspace at a glance |
| ![macOS layout](docs/screenshots/macos-layout.jpg) **macOS layout:** menu bar at the top | ![Windows layout](docs/screenshots/windows-layout.jpg) **Windows layout:** taskbar and Start menu |
| ![Light mode](docs/screenshots/light-mode.jpg) **Light and dark:** one switch, every app follows | ![Wallpapers](docs/screenshots/wallpapers.jpg) **Calendar and wallpapers:** glass panels over your wallpaper |

<sub>Wallpapers in the pictures: Andromeda's own, made from ["Andromeda Galaxy (with h-alpha)"](https://commons.wikimedia.org/wiki/File:Andromeda_Galaxy_%28with_h-alpha%29_rotated.jpg)
by Adam Evans ([CC BY 2.0](https://creativecommons.org/licenses/by/2.0/), rebuilt in 3D with drawn stars), and
[Budgie Backgrounds](https://github.com/BuddiesOfBudgie/budgie-backgrounds) (CC0).</sub>

---

Andromeda is a complete Wayland desktop. The compositor, shell, apps and phone link are designed together, so every
surface follows one design and feels like one system.

> **Status:** early preview. Expect rough edges, and keep another desktop installed.

Andromeda is an independent desktop. Its compositor, shell, portal and login screen began from the MIT-licensed code of
the [Noctalia](https://github.com/noctalia-dev) projects in 2026 and have been developed as a separate project since, with
some later Noctalia fixes and features ported by hand. Thank you to the Noctalia team.

## Download

| What | Get it |
| --- | --- |
| **Andromeda desktop** (Arch, Ubuntu 26.04, Debian testing, Kali) | One command, see [Install](#install). The apps (Files, Player, Viewer, Terminal) are separate packages, see [Apps](#apps). |
| **Terminal for macOS** (Apple silicon, macOS 26+) | [Andromeda-Terminal-macos-arm64.zip](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Terminal-macos-arm64.zip), see [Terminal on macOS](#terminal-on-macos) |
| **Player for macOS** (Apple silicon, macOS 26+) | [Andromeda-Player-macos-arm64.zip](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Player-macos-arm64.zip), installed like the [Terminal on macOS](#terminal-on-macos) |
| **Link phone app** (Android 10+) | [app-release.apk](https://github.com/Andromeda-Desktop/link/releases/latest/download/app-release.apk), see [Phone app](#phone-app) |
| **Link for other desktops** | [macOS](https://github.com/Andromeda-Desktop/link/releases/latest/download/Andromeda-Link-macos-arm64.zip); Arch, deb and rpm packages on the [Link release page](https://github.com/Andromeda-Desktop/link/releases/latest) |

These links always point to the newest build.

## Features

- Wayland compositor with a single-pass glass blur on panels, dock and bar (adjustable in Settings)
- Dynamic island at the top of the screen for clock, media, volume, notifications, calls and timers
- Universal search (Super key): apps, files, clipboard and emoji with inline previews
- Android phone integration: shared clipboard and files, notification replies, media control, calls, phone finder, screen mirroring
- Unified Settings app for displays, input, appearance, power, network, sound and users
- Bundled apps (Files, Player, Viewer) built on the same toolkit and design
- Power management: app freezing in power saver, focused-app priority, per-app battery usage

## Install

Andromeda supports Arch Linux, Ubuntu 26.04, Debian testing/sid and Kali (x86_64). Each release publishes signed packages
for all of them. Debian 13 (trixie) is not supported: it lacks libglycin-2.

Run this one command. It detects your system, adds the Andromeda repository and installs the desktop:

```sh
curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
```

To read the script before you run it, download it with `curl -fsSLO` and run `bash install.sh`.

### After installing

Log out, choose **Andromeda** on the login screen, and log in. The first-run setup opens.

To update, run `sudo pacman -Syu` on Arch or `sudo apt update && sudo apt upgrade` on Ubuntu, Debian and Kali.

### Apps

Files, Player, Viewer, Calculator, Text Editor, Time, App Store, Notes and Terminal come from the same repository. Install the ones you want:

```sh
sudo pacman -S andromeda-files-git andromeda-player-git andromeda-viewer-git andromeda-calculator-git andromeda-editor-git andromeda-time-git andromeda-store-git andromeda-notes-git andromeda-terminal-git   # Arch
sudo apt install andromeda-files andromeda-player andromeda-viewer andromeda-calculator andromeda-editor andromeda-time andromeda-store andromeda-notes andromeda-terminal # Ubuntu, Debian, Kali
```

Optional: `andromeda-power-git` (Arch) or `andromeda-power` (Ubuntu, Debian, Kali) turns on extra laptop power saving (PCIe ASPM, USB autosuspend). It changes kernel
defaults and can upset some USB devices, so it is not installed by default.

## Build from source

```sh
git clone --recursive https://github.com/Andromeda-Desktop/desktop.git
cd desktop
just build
just dev-nested   # opens a test desktop in a window
```

`just package` builds the Arch packages into `pkg/`. `tools/ubuntu-deb.sh` builds the Ubuntu packages in a container (`tools/ubuntu-deb.sh testing` for Debian).

## Apps on macOS

Terminal, Player and Link run on Apple silicon Macs with macOS 26 or later. Install or update the ones you want from
the Terminal app (name any of `terminal`, `player`, `link`):

```sh
curl -fsSL https://raw.githubusercontent.com/Andromeda-Desktop/desktop/main/tools/macos/install.sh | sh -s terminal player link
```

Or download [Terminal](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Terminal-macos-arm64.zip),
[Player](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Player-macos-arm64.zip) or
[Link](https://github.com/Andromeda-Desktop/link/releases/latest/download/Andromeda-Link-macos-arm64.zip), open the zip
and drag the app to Applications. The apps are not notarized: on first launch macOS blocks a downloaded copy. Open
**System Settings > Privacy & Security** and click **Open Anyway**.

## Phone app

Download [app-release.apk](https://github.com/Andromeda-Desktop/link/releases/latest/download/app-release.apk) and
install it on your phone (Android 10 or later). Open the control center, go to Devices, press Pair, and scan the code. The app is not on Google Play, because it needs clipboard, storage and accessibility access
that Play does not allow.

## Contributing

Run `just --list` to see every build, test and dev command.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE) and [NOTICE](NOTICE). [CREDITS.md](CREDITS.md) names every project Andromeda
builds on, with its licence. Releases up to and including v0.2.8 are MIT.

Andromeda began as a fork of the [Noctalia](https://github.com/noctalia-dev) projects (MIT). Their copyright notices
stay in the `LICENSE` file of each forked directory: `compositor/`, `shell/` and `portal/`.

Contributions are accepted under GPL-3.0-or-later. Sign off each commit (`git commit -s`) to certify the
[Developer Certificate of Origin](https://developercertificate.org).
