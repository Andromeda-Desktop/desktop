# Distribution conditionals: keep every Fedora vs openSUSE difference in this single block.
%if 0%{?fedora}
%global pam_variant fedora
%global pkg_ninja ninja-build
%global pkg_glslang glslang
%global pkg_xwayland xorg-x11-server-Xwayland
%global pkg_ffmpeg_devel libavcodec-free-devel libavfilter-free-devel libavformat-free-devel libavutil-free-devel libswresample-free-devel libswscale-free-devel
%global pkg_ffmpeg_bin ffmpeg-free
%global pkg_dbus dbus
%global pkg_polkit polkit
%global pkg_pipewire_utils pipewire-utils
%global pkg_pipewire_pulse pipewire-pulseaudio
%global pkg_gst_base gstreamer1-plugins-base
%global pkg_gst_good gstreamer1-plugins-good
%global pkg_gst_bad gstreamer1-plugins-bad-free
%global pkg_gst_pipewire pipewire-gstreamer
# Fedora ships no gstreamer1-libav or scrcpy without outside repositories.
%global pkg_gst_libav %{nil}
%global pkg_scrcpy %{nil}
%global pkg_fonts_noto google-noto-sans-fonts
%global pkg_fonts_urw urw-base35-fonts
%global pkg_va_driver libva-intel-media-driver
%global pkg_libcap_bin libcap
%global pkg_systemd_oomd systemd-oomd
%global pkg_nm NetworkManager
%global pkg_nm_openvpn NetworkManager-openvpn
%global pkg_glycin_loaders glycin-loaders
%global pkg_xdg_utils xdg-utils
%global pkg_appstream appstream
%global pkg_pam_keyring gnome-keyring-pam
%global pkg_pam_fprintd fprintd-pam
%global pkg_update_backend dnf5 dnf5daemon-server >= 5.4.8.0
%elif 0%{?suse_version}
%global pam_variant suse
%global pkg_ninja ninja
%global pkg_glslang glslang-devel
%global pkg_xwayland xwayland
# Tumbleweed carries ffmpeg 4/7/8/9 side by side; pin ffmpeg-9 to avoid solver ambiguity.
%global pkg_ffmpeg_devel ffmpeg-9-libavcodec-devel ffmpeg-9-libavfilter-devel ffmpeg-9-libavformat-devel ffmpeg-9-libavutil-devel ffmpeg-9-libswresample-devel ffmpeg-9-libswscale-devel
%global pkg_ffmpeg_bin ffmpeg-9
%global pkg_dbus dbus-1
%global pkg_polkit polkit
%global pkg_pipewire_utils pipewire-tools
%global pkg_pipewire_pulse pipewire-pulseaudio
%global pkg_gst_base gstreamer-plugins-base
%global pkg_gst_good gstreamer-plugins-good
%global pkg_gst_bad gstreamer-plugins-bad
%global pkg_gst_pipewire gstreamer-plugin-pipewire
%global pkg_gst_libav gstreamer-plugins-libav
%global pkg_scrcpy scrcpy
%global pkg_fonts_noto google-noto-sans-fonts
%global pkg_fonts_urw urw-base35-fonts
%global pkg_va_driver intel-media-driver
%global pkg_libcap_bin libcap-progs
%global pkg_systemd_oomd systemd
%global pkg_nm NetworkManager
%global pkg_nm_openvpn NetworkManager-openvpn
%global pkg_glycin_loaders glycin-loaders
%global pkg_xdg_utils xdg-utils
%global pkg_appstream AppStream
%global pkg_pam_keyring gnome-keyring-pam
%global pkg_pam_fprintd fprintd-pam
%global pkg_update_backend zypper util-linux
%else
%{error:Unsupported RPM distribution; expected Fedora or openSUSE Tumbleweed}
%endif

# dwz splits shared DWARF into a separate file that build-id lookups (tools/trace-report.py) lack.
%global _find_debuginfo_dwz_opts %{nil}
%if 0%{?rpm_check}
%global _enable_debug_packages 0
%global debug_package %{nil}
%endif

# Private libraries live in /usr/lib/{andromeda,noctalia,ladspa}; do not publish or require them globally.
%global __provides_exclude_from ^/usr/lib/(andromeda|noctalia|ladspa)/
%global __requires_exclude ^(libandromeda-desk\\.so|libwlroots-0\\.20\\.so|libliftoff\\.so).*

# Scan staged ELF files for dlopen'd sonames recorded in lazy-sonames.txt.
%{!?andromeda_src: %global andromeda_src %{_builddir}/%{buildsubdir}}
%global _local_file_attrs andromeda_lazy
%global __andromeda_lazy_path ^/usr/(bin|lib)/
%global __andromeda_lazy_magic ELF
%global __andromeda_lazy_requires %{andromeda_src}/packaging/rpm/lazy-requires.sh %{_builddir}/andromeda-build

%{!?andromeda_version: %global andromeda_version 0~git0}
%{!?andromeda_core: %global andromeda_core 0}
%{!?andromeda_app: %global andromeda_app %{nil}}
%{!?andromeda_only: %global andromeda_only %{nil}}
%{!?libdesk_abi: %global libdesk_abi unknown}

# Resolve which subpackages this invocation produces (matches pkg/PKGBUILD and debian/control splits).
%global want_andromeda 0
%global want_compositor 0
%global want_shell 0
%global want_portal 0
%global want_system 0
%global want_power 0
%global want_greeter 0
%global want_greetd 0
%global want_preview 0
%global want_kit 0
%global want_libdesk 0
%global want_files 0
%global want_player 0
%global want_viewer 0
%global want_calculator 0
%global want_wallpaper 0
%global want_time 0
%global want_store 0
%global want_editor 0
%global want_notes 0
%global want_markup 0
%global want_terminal 0

%{lua:
local core = rpm.expand("%{andromeda_core}") == "1"
local app = rpm.expand("%{andromeda_app}")
local only = rpm.expand("%{andromeda_only}")
local core_pkgs = {"compositor", "shell", "portal", "system", "power", "greeter", "greetd", "preview"}
local app_pkgs = {"files", "player", "viewer", "calculator", "wallpaper", "time", "store", "editor", "notes", "markup", "terminal"}

local function enable(name)
  rpm.define("want_" .. name .. " 1")
end

if app ~= "" then
  if app == "libdesk" then
    enable("kit")
    enable("libdesk")
    for _, p in ipairs(app_pkgs) do enable(p) end
  else
    enable(app)
  end
elseif only ~= "" then
  for unit in string.gmatch(only, "%S+") do enable(unit) end
else
  enable("andromeda")
  for _, p in ipairs(core_pkgs) do enable(p) end
  if not core then
    enable("kit")
    enable("libdesk")
    for _, p in ipairs(app_pkgs) do enable(p) end
  end
end
}

Name:           andromeda
Version:        %{andromeda_version}
Release:        1%{?dist}
Summary:        Andromeda desktop
License:        GPL-3.0-or-later AND GPL-3.0-only AND LGPL-2.1-or-later AND MIT AND Apache-2.0 AND BSD-2-Clause AND BSD-3-Clause AND ISC AND MPL-2.0 AND Zlib AND OFL-1.1 AND Unicode-3.0 AND CC-BY-4.0 AND CDLA-Permissive-2.0
URL:            https://github.com/Andromeda-Desktop/desktop

BuildRequires:  git
BuildRequires:  ca-certificates
BuildRequires:  curl
BuildRequires:  xz
BuildRequires:  patch
BuildRequires:  gcc-c++
BuildRequires:  meson
BuildRequires:  %{pkg_ninja}
BuildRequires:  cmake
BuildRequires:  python3
BuildRequires:  pkgconf
BuildRequires:  cargo >= 1.94
BuildRequires:  rust >= 1.94
BuildRequires:  systemd-rpm-macros
BuildRequires:  hwdata
BuildRequires:  stb-devel
BuildRequires:  cups-devel
BuildRequires:  %{pkg_glslang}
BuildRequires:  %{pkg_xwayland}
BuildRequires:  %{pkg_ffmpeg_devel}
BuildRequires:  pkgconfig(vulkan)
BuildRequires:  pkgconfig(lcms2)
BuildRequires:  pkgconfig(wayland-server)
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-egl)
BuildRequires:  pkgconfig(wayland-protocols)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(libinput)
BuildRequires:  pkgconfig(libei-1.0)
BuildRequires:  pkgconfig(libeis-1.0)
BuildRequires:  pkgconfig(pixman-1)
BuildRequires:  pkgconfig(libdrm)
BuildRequires:  pkgconfig(libdisplay-info)
BuildRequires:  pkgconfig(gbm)
BuildRequires:  pkgconfig(egl)
BuildRequires:  pkgconfig(glesv2)
BuildRequires:  pkgconfig(epoxy)
BuildRequires:  pkgconfig(libudev)
BuildRequires:  pkgconfig(libsystemd)
BuildRequires:  pkgconfig(libseat)
BuildRequires:  pkgconfig(libliftoff)
BuildRequires:  pkgconfig(xcb)
BuildRequires:  pkgconfig(xcb-ewmh)
BuildRequires:  pkgconfig(xcb-icccm)
BuildRequires:  pkgconfig(xcb-render)
BuildRequires:  pkgconfig(xcb-shape)
BuildRequires:  pkgconfig(xcb-composite)
BuildRequires:  pkgconfig(xcb-res)
BuildRequires:  pkgconfig(xcb-xfixes)
BuildRequires:  pkgconfig(xcb-dri3)
BuildRequires:  pkgconfig(xcb-present)
BuildRequires:  pkgconfig(xcb-shm)
BuildRequires:  pkgconfig(xcb-xinput)
BuildRequires:  pkgconfig(xcb-errors)
BuildRequires:  pkgconfig(xcb-renderutil)
BuildRequires:  pkgconfig(jemalloc)
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(pango)
BuildRequires:  pkgconfig(freetype2)
BuildRequires:  pkgconfig(fontconfig)
BuildRequires:  pkgconfig(harfbuzz)
BuildRequires:  pkgconfig(librsvg-2.0)
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(gio-unix-2.0)
BuildRequires:  pkgconfig(sdbus-c++)
BuildRequires:  pkgconfig(libpipewire-0.3)
BuildRequires:  pkgconfig(wireplumber-0.5)
BuildRequires:  pkgconfig(gstreamer-1.0)
BuildRequires:  pkgconfig(gstreamer-plugins-base-1.0)
BuildRequires:  pkgconfig(fribidi)
BuildRequires:  pkgconfig(libcurl)
BuildRequires:  pkgconfig(libical)
BuildRequires:  pkgconfig(libjxl)
BuildRequires:  pkgconfig(libqalculate)
BuildRequires:  pkgconfig(libqrencode)
BuildRequires:  pkgconfig(libsodium)
BuildRequires:  pkgconfig(libwebp)
BuildRequires:  pkgconfig(zxing) >= 2.3
BuildRequires:  pkgconfig(libxml-2.0)
BuildRequires:  pkgconfig(md4c)
BuildRequires:  pkgconfig(mpv)
BuildRequires:  pkgconfig(nlohmann_json)
BuildRequires:  pkgconfig(polkit-agent-1)
BuildRequires:  pkgconfig(polkit-gobject-1)
BuildRequires:  pkgconfig(poppler-glib)
BuildRequires:  pkgconfig(libqpdf)
BuildRequires:  pkgconfig(gnutls)
BuildRequires:  pkgconfig(sndfile)
BuildRequires:  pkgconfig(sqlite3)
BuildRequires:  pkgconfig(tomlplusplus)
BuildRequires:  pkgconfig(libxcrypt)
BuildRequires:  pkgconfig(glycin-2)
BuildRequires:  pkgconfig(pam)
BuildRequires:  pkgconfig(dbus-1)
BuildRequires:  pkgconfig(openssl)
BuildRequires:  pkgconfig(tree-sitter) >= 0.25
BuildRequires:  pkgconfig(flatpak)

Requires:       andromeda-compositor >= %{version}-%{release}
Requires:       andromeda-shell >= %{version}-%{release}
Requires:       xdg-desktop-portal-andromeda >= %{version}-%{release}
Requires:       andromeda-greeter >= %{version}-%{release}
Requires:       andromeda-system >= %{version}-%{release}
Requires:       andromeda-link
Requires:       andromeda-link-window
Requires:       andromeda-preview >= %{version}-%{release}
Requires:       andromeda-files
Requires:       andromeda-player
Requires:       andromeda-viewer
Requires:       andromeda-calculator
Requires:       andromeda-editor
Requires:       andromeda-time
Requires:       andromeda-store
Requires:       andromeda-notes
Requires:       andromeda-markup
Requires:       andromeda-wallpaper
Requires:       andromeda-terminal
Requires:       andromeda-picture-text-models
Requires:       andromeda-depth-model
Requires:       gnome-keyring
Requires:       %{pkg_pam_keyring}
%if "%{pkg_scrcpy}" != ""
Requires:       %{pkg_scrcpy}
%endif
Requires:       android-tools
Requires:       %{pkg_pipewire_pulse}
Requires:       pulseaudio-utils
Suggests:       andromeda-power

%description
The Andromeda compositor, shell, portal, greeter, system services and apps.

%if %{want_compositor}
%package compositor
Summary:        Andromeda Wayland compositor
Requires:       %{pkg_libcap_bin}
Requires:       xwayland-satellite
Requires:       %{pkg_systemd_oomd}
Suggests:       orca

%description compositor
Andromeda Wayland compositor.
%endif

%if %{want_shell}
%package shell
Summary:        Andromeda desktop shell
Conflicts:      noctalia-desktop
Obsoletes:      noctalia-desktop
Requires:       hicolor-icon-theme
Requires:       sound-theme-freedesktop
Requires:       git
Requires:       curl
Requires:       %{pkg_gst_base}
Requires:       %{pkg_gst_good}
Requires:       %{pkg_gst_bad}
Requires:       %{pkg_gst_pipewire}
Requires:       andromeda-system
Requires:       andromeda-markup
Recommends:     %{pkg_va_driver}
Recommends:     %{pkg_fonts_noto}
Suggests:       ddcutil
Suggests:       fprintd
Suggests:       %{pkg_pam_fprintd}

%description shell
Andromeda desktop shell.
%endif

%if %{want_portal}
%package -n xdg-desktop-portal-andromeda
Summary:        xdg-desktop-portal backend for Andromeda
Requires:       xdg-desktop-portal

%description -n xdg-desktop-portal-andromeda
xdg-desktop-portal backend for Andromeda.
%endif

%if %{want_system}
%package system
Summary:        Andromeda system services
Requires:       rpm
Requires:       %{pkg_update_backend}
Requires:       %{pkg_dbus}
Requires:       %{pkg_polkit}
Requires:       upower
Requires:       power-profiles-daemon
Requires:       flatpak
Requires:       espeak-ng
Requires:       libespeak-ng.so.1()(64bit)
Requires:       (libraw_r.so.23()(64bit) or libraw_r.so.24()(64bit) or libraw_r.so.25()(64bit) or libraw_r.so.22()(64bit))
Requires:       %{pkg_pipewire_utils}
Suggests:       %{pkg_nm}
Suggests:       %{pkg_nm_openvpn}
Suggests:       fwupd
Suggests:       snapper

%description system
org.andromeda.System1, Software Update, app installs from Flathub, file
operations and speech.
%endif

%if %{want_power}
%package power
Summary:        Andromeda static kernel power policy
BuildArch:      noarch
Requires:       systemd
Recommends:     intel-lpmd

%description power
PCIe ASPM, runtime PM, USB autosuspend, HDA power save, and Intel lpmd on
the CPUs Intel tunes it for.
%endif

%if %{want_greeter}
%package greeter
Summary:        Andromeda login for greetd
Requires:       andromeda-greetd
Conflicts:      noctalia-greeter-desktop
Obsoletes:      noctalia-greeter-desktop

%description greeter
The greetd config, session script and PAM files that run the shell's greeter mode.
%endif

%if %{want_greetd}
%package greetd
Summary:        greetd with a GDM-style hand-off
Provides:       greetd = 0.10.3
Conflicts:      greetd
Obsoletes:      greetd

%description greetd
The greeter stays on screen until the user session took its own VT, so no console or black frame shows at login.
%endif

%if %{want_preview}
%package preview
Summary:        Andromeda Quick Look
Requires:       %{pkg_gst_bad}
%if "%{pkg_gst_libav}" != ""
Requires:       %{pkg_gst_libav}
%endif
Requires:       mpv
Requires:       %{pkg_ffmpeg_bin}
Requires:       bubblewrap
Requires:       %{pkg_glycin_loaders}
Requires:       %{pkg_fonts_urw}
Conflicts:      gnome-sushi
Obsoletes:      andromeda <= 0.2.8

%description preview
Previews, thumbnailers and the sandboxed media helper used by Files and Viewer.
%endif

%if %{want_kit}
%package kit
Summary:        Andromeda Kit
Provides:       andromeda-kit-abi = %{libdesk_abi}
Obsoletes:      andromeda-libdesk < %{version}-%{release}

%description kit
The shared app toolkit and the app zygote (andromeda-appd).
%endif

%if %{want_libdesk}
%package libdesk
Summary:        Andromeda Kit (transitional package)
Requires:       andromeda-kit = %{version}-%{release}

%description libdesk
An empty package that brings andromeda-kit. It can be removed.
%endif

%if %{want_files}
%package files
Summary:        Andromeda Files
Requires:       andromeda-kit-abi = %{libdesk_abi}
Requires:       andromeda-preview
Requires:       %{pkg_xdg_utils}
Suggests:       gocryptfs
Suggests:       gvfs-mtp
Suggests:       gvfs-gphoto2
Suggests:       exfatprogs
Suggests:       dosfstools
Suggests:       ntfs-3g
Obsoletes:      andromeda <= 0.2.8

%description files
File manager, file pickers and FileManager1.
%endif

%if %{want_player}
%package player
Summary:        Andromeda Player
Requires:       andromeda-kit-abi = %{libdesk_abi}
Requires:       mpv
Requires:       %{pkg_ffmpeg_bin}
Obsoletes:      andromeda <= 0.2.8

%description player
Media player and library.
%endif

%if %{want_viewer}
%package viewer
Summary:        Andromeda Viewer
Requires:       andromeda-kit-abi = %{libdesk_abi}
Requires:       andromeda-preview
Requires:       %{pkg_glycin_loaders}
Obsoletes:      andromeda <= 0.2.8

%description viewer
Image and PDF viewer.
%endif

%if %{want_calculator}
%package calculator
Summary:        Andromeda Calculator
Requires:       andromeda-kit-abi = %{libdesk_abi}

%description calculator
Calculator with live preview, history and the launcher math.
%endif

%if %{want_wallpaper}
%package wallpaper
Summary:        Andromeda Wallpaper
Requires:       andromeda-kit-abi = %{libdesk_abi}
Obsoletes:      andromeda-shell < 2026.12.35~

%description wallpaper
The wallpaper picker.
%endif

%if %{want_time}
%package time
Summary:        Andromeda Time
Requires:       andromeda-kit-abi = %{libdesk_abi}
Requires:       tzdata

%description time
Your day on one line, and the time where your people are.
%endif

%if %{want_store}
%package store
Summary:        Andromeda App Store
Requires:       andromeda-kit-abi = %{libdesk_abi}
Requires:       andromeda-system
Requires:       %{pkg_appstream}

%description store
Find, compare and install apps.
%endif

%if %{want_editor}
%package editor
Summary:        Andromeda Text Editor
Requires:       andromeda-kit-abi = %{libdesk_abi}

%description editor
Text and code editor with drafts that survive a crash.
%endif

%if %{want_notes}
%package notes
Summary:        Andromeda Notes
Requires:       andromeda-kit-abi = %{libdesk_abi}

%description notes
Notes kept as Markdown files.
%endif

%if %{want_markup}
%package markup
Summary:        Andromeda Mark-up
Requires:       andromeda-kit-abi = %{libdesk_abi}

%description markup
Arrows, text, blur and backgrounds on a screenshot.
%endif

%if %{want_terminal}
%package terminal
Summary:        Andromeda Terminal
Requires:       andromeda-kit-abi = %{libdesk_abi}

%description terminal
Terminal emulator on libghostty-vt.
%endif

%prep
# Built directly from the synced working tree with rpmbuild --build-in-place.

%build
%if 0%{?rpm_check}
export CFLAGS="${CFLAGS:-} -g0"
export CXXFLAGS="${CXXFLAGS:-} -g0"
%endif
export PKG_BUILD_DIR=%{_builddir}/andromeda-build
export PKG_STAGE_DIR=%{_builddir}/stage
export PKG_PAM_VARIANT=%{pam_variant}
export RPM_CHECK=%{?rpm_check}
export ANDROMEDA_CORE=%{?andromeda_core}
%if "%{andromeda_core}" == "0"
unset ANDROMEDA_CORE
%endif
export ANDROMEDA_APP=%{?andromeda_app}
export ANDROMEDA_ONLY=%{?andromeda_only}
pkg/pkg-build.sh rpm build

%install
rm -rf %{buildroot} %{_builddir}/stage
export PKG_BUILD_DIR=%{_builddir}/andromeda-build
export PKG_STAGE_DIR=%{_builddir}/stage
export PKG_PAM_VARIANT=%{pam_variant}
export RPM_CHECK=%{?rpm_check}
export ANDROMEDA_CORE=%{?andromeda_core}
%if "%{andromeda_core}" == "0"
unset ANDROMEDA_CORE
%endif
export ANDROMEDA_APP=%{?andromeda_app}
export ANDROMEDA_ONLY=%{?andromeda_only}
pkg/pkg-build.sh rpm install
packaging/rpm/stage-files.sh %{_builddir}/stage %{buildroot} packaging/rpm/presets %{_builddir}

%if %{want_compositor}
%post compositor
%systemd_post systemd-oomd.service systemd-oomd.socket

%preun compositor
%systemd_preun systemd-oomd.service systemd-oomd.socket

%postun compositor
%systemd_postun_with_restart systemd-oomd.service systemd-oomd.socket
%endif

%if %{want_shell}
%post shell
systemd-sysusers andromeda-askpass.conf || :
chgrp andromeda-askpass /usr/bin/andromeda-askpass
chmod 2755 /usr/bin/andromeda-askpass
%endif

%if %{want_greetd}
%post greetd
systemd-sysusers greetd.conf || :
# Do not start or restart greetd here: switching mid-session replaces the running desktop or fights another DM.
%endif

%if %{want_greeter}
%post greeter
old=/var/lib/noctalia-greeter new=/var/lib/andromeda-greeter
if [ -d "$old" ] && [ ! -L "$old" ]; then
  if [ -d "$new" ]; then
    for entry in "$new"/* "$new"/.[!.]*; do
      if [ -e "$entry" ] || [ -L "$entry" ]; then
        rmdir "$entry" 2> /dev/null && continue
        target=$old/${entry##*/}
        rmdir "$target" 2> /dev/null || :
        if [ -e "$target" ] || [ -L "$target" ]; then
          target=$target.andromeda
        fi
        mv -n -T "$entry" "$target"
      fi
    done
    rmdir "$new" || :
  fi
  if [ ! -d "$new" ]; then
    mv -T "$old" "$new" && ln -s andromeda-greeter "$old" || echo 'the greeter keeps its state in /var/lib/noctalia-greeter' >&2
  fi
fi
if [ "$1" -eq 1 ]; then
  if systemctl is-enabled --quiet display-manager.service 2> /dev/null; then
    echo 'a display manager is already enabled; to use the Andromeda greeter: sudo systemctl enable -f greetd.service'
  else
    systemctl enable greetd.service > /dev/null 2>&1 && echo 'greetd enabled: the Andromeda greeter starts at next boot' || :
  fi
fi
%endif

%if %{want_system}
%post system
/usr/lib/andromeda/andromeda-update-helper --seed-migrations
%systemd_post andromeda-system.service andromeda-update-recover.service andromeda-memory.service andromeda-update-tonight.timer
%systemd_user_post andromeda-system-session.service andromeda-store-trials.timer andromeda-update-check.timer
systemctl start --no-block andromeda-memory.service 2> /dev/null || :
systemctl start andromeda-update-tonight.timer 2> /dev/null || :
udevadm control --reload 2> /dev/null || :
udevadm trigger --action=add --subsystem-match=pci --attr-match='class=0x03*' 2> /dev/null || :

%preun system
%systemd_preun andromeda-system.service andromeda-update-recover.service andromeda-memory.service andromeda-update-tonight.timer
%systemd_user_preun andromeda-system-session.service andromeda-store-trials.timer andromeda-update-check.timer

%postun system
# Never restart andromeda-update-helper.service or andromeda-update-recover.service during an rpm transaction.
%systemd_postun_with_restart andromeda-system.service
%systemd_postun andromeda-update-tonight.timer

%transfiletriggerin system -- /usr/share/andromeda/migrations
/usr/lib/andromeda/andromeda-update-helper --run-migrations || \
  echo "andromeda-system: a migration failed; the next update tries it again" >&2

%transfiletriggerin system -- /usr/bin /usr/lib/andromeda /usr/lib/xdg-desktop-portal-andromeda
/usr/lib/andromeda/andromeda-restart-replaced || :
%endif

%if %{want_power}
%post power
%systemd_post intel_lpmd.service
systemd-tmpfiles --create andromeda-power.conf 2> /dev/null || :
udevadm control --reload 2> /dev/null || :
udevadm trigger --action=add --subsystem-match=pci --subsystem-match=usb 2> /dev/null || :

%preun power
%systemd_preun intel_lpmd.service
%endif

%if %{want_kit}
%post kit
%systemd_user_post andromeda-appd.service

%preun kit
%systemd_user_preun andromeda-appd.service
%endif

%if %{want_files}
%post files
%systemd_user_post andromeda-files-reconnect.service

%preun files
%systemd_user_preun andromeda-files-reconnect.service
%endif

%if %{want_andromeda}
%post
%systemd_user_post andromeda-audio-park.service andromeda-index.socket andromeda-index.service

%preun
%systemd_user_preun andromeda-audio-park.service andromeda-index.socket andromeda-index.service

%files -f %{_builddir}/files-andromeda
%endif

%if %{want_compositor}
%files compositor -f %{_builddir}/files-andromeda-compositor
%endif
%if %{want_shell}
%files shell -f %{_builddir}/files-andromeda-shell
%endif
%if %{want_portal}
%files -n xdg-desktop-portal-andromeda -f %{_builddir}/files-xdg-desktop-portal-andromeda
%endif
%if %{want_system}
%files system -f %{_builddir}/files-andromeda-system
%endif
%if %{want_power}
%files power -f %{_builddir}/files-andromeda-power
%endif
%if %{want_greeter}
%files greeter -f %{_builddir}/files-andromeda-greeter
%endif
%if %{want_greetd}
%files greetd -f %{_builddir}/files-andromeda-greetd
%endif
%if %{want_preview}
%files preview -f %{_builddir}/files-andromeda-preview
%endif
%if %{want_kit}
%files kit -f %{_builddir}/files-andromeda-kit
%endif
%if %{want_libdesk}
%files libdesk
%endif
%if %{want_files}
%files files -f %{_builddir}/files-andromeda-files
%endif
%if %{want_player}
%files player -f %{_builddir}/files-andromeda-player
%endif
%if %{want_viewer}
%files viewer -f %{_builddir}/files-andromeda-viewer
%endif
%if %{want_calculator}
%files calculator -f %{_builddir}/files-andromeda-calculator
%endif
%if %{want_wallpaper}
%files wallpaper -f %{_builddir}/files-andromeda-wallpaper
%endif
%if %{want_time}
%files time -f %{_builddir}/files-andromeda-time
%endif
%if %{want_store}
%files store -f %{_builddir}/files-andromeda-store
%endif
%if %{want_editor}
%files editor -f %{_builddir}/files-andromeda-editor
%endif
%if %{want_notes}
%files notes -f %{_builddir}/files-andromeda-notes
%endif
%if %{want_markup}
%files markup -f %{_builddir}/files-andromeda-markup
%endif
%if %{want_terminal}
%files terminal -f %{_builddir}/files-andromeda-terminal
%endif

%changelog
* Wed Dec 30 2026 Andromeda Desktop <dev@andromeda-desktop.org> - 0~git0-1
- Initial RPM packaging for Fedora 45 and openSUSE Tumbleweed.
