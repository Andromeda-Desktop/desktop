# Andromeda Desktop from a USB stick

An image people write to a USB stick and start their computer from, to try Andromeda Desktop. It is made of Arch Linux
packages and the released, signed packages of this repository, by the same recipe for every release. It has no
installer: nothing on it writes to the computer.

- **Make it:** run the workflow `live-image` by hand after a release, or `packaging/live/build.sh OUT` as root on Arch
  Linux with `archiso`. The workflow also starts the image in a virtual machine (`test.py`) and keeps pictures and logs.
- **Hand it out:** the workflow asks who can download it. *nobody* keeps nothing of the image. *team* puts it in a draft
  release, which only people who can write to this repository see. *everyone* puts it in the rolling release, always at
  `https://github.com/Andromeda-Desktop/desktop/releases/latest/download/Andromeda-Desktop-live-x86_64.iso`, with its
  checksum and package list beside it. GitHub takes files below 2 GiB there and counts no downloads against us.
- **What is inside:** `profile/packages.x86_64`. Next to the image comes a list of every package with its version and
  licence.
- **What makes it a live system:** the files under `profile/airootfs`.

## Choices

**The computer stays as it is.** Its own disks are write-protected as soon as they appear (`61-andromeda-live-disks.rules`),
swap partitions are not used, the clock chip is not set, and nothing writes to the firmware's variables. `test.py` compares
a disk before and after. USB drives and SD cards work as usual, so people can copy their files.

**NVIDIA.** The image has the open drivers, nouveau with NVK, and not NVIDIA's own. One image then starts on every card
without a choice at the start, and stays below the 2 GiB that GitHub takes for a file of a release. Cards from the RTX 20 and
GTX 16 series on run well with it, at a part of the speed; older ones stay at their low starting clock. NVIDIA's license
would allow its driver in a Linux system like this one, unchanged and with its license text.

**A card without a working driver** is drawn by the processor (`WLR_RENDERER_ALLOW_SOFTWARE`). The second entry of the menu,
"basic graphics", leaves every graphics driver out. If nothing can draw at all, or the desktop fails three times in a row,
`andromeda-live-watch.service` ends the black screen and `andromeda-live-failed.service` says so in words.

**Secure Boot** has to be off. The image is not signed by Microsoft, so a computer with Secure Boot on refuses the stick
and says so. A signed start needs a reviewed first loader (shim), which can take months.

**No password.** The user `live` has none, and the system asks for none. Nobody can sign in as root or over the network.

**4 GB of memory** are enough for the desktop and a browser. What people save and install while they try stays in memory,
up to half of it, and is gone after they shut down.

## On a real computer

1. Write the image to a stick of 4 GB or more with Fedora Media Writer, balenaEtcher or `dd`. In Rufus, choose *DD image*.
   Everything on the stick is replaced.
2. Turn Secure Boot off in the computer's firmware settings. Where Windows encrypts its drive, have the BitLocker recovery
   key at hand first: Windows may ask for it after this change, until Secure Boot is on again.
3. Start the computer with the stick in it and open its boot menu: F12 on most, F9 on HP, Esc or F8 on ASUS, F11 on MSI,
   the Option key on an Intel Mac.
4. Choose *Try Andromeda Desktop*. If the screen stays black, start again and choose the entry with basic graphics.

## Licences

Everything inside may be passed on unchanged; the list beside the image names each package's licence. What that asks of us:

- **GPL and LGPL programs (Linux, GNU, our own):** whoever gets the image may ask for the source of exactly these versions.
  Ours is this repository at the release's tag. Arch keeps each package's recipe in its package repositories and the source
  archives at sources.archlinux.org. Keep the package list with every published image.
- **Firmware (linux-firmware, sof-firmware):** the makers allow passing it on, unchanged and with their license texts, which
  are in the image under `/usr/share/licenses`. It is not open source.
- **Firefox:** Arch's build, unchanged. Mozilla's rules allow free copies of its own build and ask permission for changed
  ones, so leave its settings alone here.
- **Arch Linux:** may be named as what the system is built from, but not in the name of ours, and its logo stays away. The
  image calls itself Andromeda Desktop everywhere (`os-release`, menus, file name).
- No Widevine, Chrome or NVIDIA driver is inside. Codecs come with FFmpeg and GStreamer as Arch builds them; patents on
  H.264, H.265 and AAC still hold in some countries, as for every Linux system that carries them.
