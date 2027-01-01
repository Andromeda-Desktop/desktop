<p align="center">
  <img src="andromeda-ui/assets/andromeda.svg" width="128" alt="Andromeda logo">
</p>

<h1 align="center">Andromeda</h1>

<p align="center">A complete desktop environment for Linux.</p>

<p align="center">
  <img src="docs/screenshots/hero.jpg" alt="The Andromeda desktop with a Files window and the control center">
</p>

Andromeda has its own Wayland compositor, shell, login screen, settings and apps. They are developed in this repository
and installed with one command.

It is an early preview. Expect bugs, and keep another desktop installed.

[Install](#install) · [Apps](#apps) · [Phone app](#phone-app) · [Apps on macOS](#apps-on-macos) · [Report a problem](#report-a-problem) · [Build from source](#build-from-source)

## Features

### Shelf

Shelf holds files, links and text while you move between windows. Drag something to the edge of the screen or onto Shelf
in the dock, switch to another window or workspace, and drag it out again. Shelf also lists your recent files, downloads
and screenshots. `Super` + `.` opens it.

### Link

Link connects an Android phone to the desktop:

- Phone notifications appear with the desktop's own, and you can reply to them.
- Text copied on one device can be pasted on the other.
- Files can be sent in both directions.
- Calls, texts and media can be handled from the desktop.
- The phone's screen opens in a window, and you can control it from there.

The connection is direct and end-to-end encrypted. It needs no account. To set it up, get the [phone app](#phone-app).

### And more

- **Search:** find apps, files, emoji and things you copied earlier, all in one place.
- **Layouts:** make it work like macOS, with a menu bar, or like Windows, with a taskbar and Start menu.
- **Tiling:** let windows arrange themselves, or place them yourself.
- **Captions and voice typing:** see captions for what's playing, and type by talking.
- **Your setup in one file:** export your desktop and import it on another computer.

## Screenshots

| | |
| --- | --- |
| ![Search](docs/screenshots/search.jpg) Search for apps, files, clipboard history and emoji | ![Overview](docs/screenshots/overview.jpg) Overview of all workspaces |
| ![macOS layout](docs/screenshots/macos-layout.jpg) macOS layout, with a menu bar | ![Windows layout](docs/screenshots/windows-layout.jpg) Windows layout, with a taskbar and Start menu |
| ![Light mode](docs/screenshots/light-mode.jpg) Light mode | ![Calendar and wallpaper picker](docs/screenshots/wallpapers.jpg) Calendar and wallpaper picker |

<sub>Wallpapers in the pictures: Andromeda's own, made from ["Andromeda Galaxy (with h-alpha)"](https://commons.wikimedia.org/wiki/File:Andromeda_Galaxy_%28with_h-alpha%29_rotated.jpg)
by Adam Evans ([CC BY 2.0](https://creativecommons.org/licenses/by/2.0/), rebuilt in 3D with drawn stars), and
[Budgie Backgrounds](https://github.com/BuddiesOfBudgie/budgie-backgrounds) (CC0).</sub>

## Install

Andromeda runs on Arch Linux, Ubuntu 26.04, Linux Mint 27, Pop!_OS 26.04, Debian testing/sid and Kali (x86_64). Debian 13 (trixie) is not supported,
because it lacks libglycin-2.

This command detects your system, adds the signed Andromeda repository and installs the desktop:

```sh
curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
```

To read the script before you run it, download it with `curl -fsSLO` and run `bash install.sh`.

Then log out, choose **Andromeda** on the login screen, and log in. The first-run setup opens.

To update, run `sudo pacman -Syu` on Arch or `sudo apt update && sudo apt upgrade` on Ubuntu, Debian and Kali.

### Go back to another desktop

Your other desktop stays installed. Log out and choose it on the login screen.

To remove Andromeda, log in to the other desktop first. On Ubuntu, Linux Mint, Pop!_OS, Debian and Kali:

```sh
sudo apt remove andromeda
sudo apt autoremove
sudo rm /etc/apt/sources.list.d/andromeda.list /etc/apt/keyrings/andromeda.asc
```

On Arch, run `sudo pacman -Rs andromeda` and delete the `[andromeda]` section from `/etc/pacman.conf`.

`autoremove` lists what it takes along and asks first. Your files stay. So do Andromeda's settings, for when you install it again.

### Apps

The command above also installs the apps: Files, Player, Viewer, Calculator, Text Editor, Time, App Store, Notes, Mark-up
and Terminal.

### Phone app

Link needs Android 10 or later.

1. Download [app-release.apk](https://github.com/Andromeda-Desktop/link/releases/latest/download/app-release.apk) and
   install it on the phone.
2. On the desktop, open the control center, go to Devices and press Pair.
3. Scan the code with the phone.

The app is not on Google Play, because it needs clipboard, storage and accessibility access that Play does not allow.

Link also works on other Linux desktops. Packages for Arch, Debian, Ubuntu and Fedora are on the
[Link release page](https://github.com/Andromeda-Desktop/link/releases/latest).

### Extra power saving for laptops

`andromeda-power-git` (Arch) or `andromeda-power` (Ubuntu, Debian, Kali) turns on PCIe ASPM and USB autosuspend. It
changes kernel defaults and can upset some USB devices, so it is not installed by default.

## Apps on macOS

Terminal, Player and Link also run on Apple silicon Macs with macOS 26 or later. This command installs or updates them;
leave out the names you do not want:

```sh
curl -fsSL https://raw.githubusercontent.com/Andromeda-Desktop/desktop/main/tools/macos/install.sh | sh -s terminal player link
```

Or download [Terminal](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Terminal-macos-arm64.zip),
[Player](https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Player-macos-arm64.zip) or
[Link](https://github.com/Andromeda-Desktop/link/releases/latest/download/Andromeda-Link-macos-arm64.zip), open the zip
and drag the app to Applications. The apps are not notarized, so macOS blocks a downloaded copy on first launch. Open
**System Settings > Privacy & Security** and click **Open Anyway**.

## Report a problem

[Open an issue](https://github.com/Andromeda-Desktop/desktop/issues/new/choose) and say what you did, what you expected and what
happened.

After a crash, a report file helps a lot. Open **Settings > Updates and about**, go to Problems and press the button beside the
app that crashed. For any other fault, `andromeda debug report` writes one and shows where it is. The file stays on your
computer until you attach it. Read it first, because it can name the apps you use and issues are public.

## Build from source

```sh
git clone --recursive https://github.com/Andromeda-Desktop/desktop.git
cd desktop
just build
just dev-nested   # opens a test desktop in a window
```

`just package` builds the Arch packages into `pkg/`. `tools/ubuntu-deb.sh` builds the Ubuntu packages in a container
(`tools/ubuntu-deb.sh testing` for Debian). `just --list` shows every build, test and dev command.

## Contributing

Contributions are accepted under GPL-3.0-or-later. Sign off each commit (`git commit -s`) to certify the
[Developer Certificate of Origin](https://developercertificate.org).

### Adding an app

1. Add `apps/<unit>/app.toml` with the desktop app ID, package names, platforms, release and ABI groups,
   session restart requirement, lifecycle status, and any distro-specific runtime requirements. Use `@<unit>`
   for another registry package.
2. Declare the sources, linked libraries, and installed files in Meson or Cargo. Add the Linux subproject to the
   root Meson build and its `parts` choices.
3. Add the Arch package and its install function in `pkg/PKGBUILD` and the Debian package stanza in
   `debian/control`. In the Arch `depends`, each runtime requirement from `app.toml` stands on a line that ends in
   `# registry`; the libraries the app links stand on the other lines.
4. Run `just registry-sync` to refresh runtime dependencies and release tag filters, then run `just registry-check`.
   The release versions come from tags.

A released package that is no app is described the same way in `packaging/units/<unit>.toml`, with the `module` of
`docs/modules.toml` that it belongs to.

## Credits and license

The compositor, shell, portal and login screen began in 2026 as a fork of the
[Noctalia](https://github.com/noctalia-dev) projects (MIT). Andromeda has been developed separately since, with some later
Noctalia fixes and features ported by hand. Thank you to the Noctalia team. Their copyright notices stay in the `LICENSE`
file of each forked directory: `compositor/`, `shell/` and `portal/`.

[CREDITS.md](CREDITS.md) names every project Andromeda builds on, with its license.

Andromeda is licensed under GPL-3.0-or-later. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Releases up to and including
v0.2.8 are MIT.
