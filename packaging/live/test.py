#!/usr/bin/env python3
"""Starts the image in a virtual machine the way a computer starts it from a USB stick, and looks at what comes up.

    packaging/live/test.py IMAGE OUT [SCENARIO...]

Needs QEMU, OVMF and /dev/kvm. OUT gets a folder of pictures and logs for each scenario, and report.json with what was
measured. The image has no door for tests: the machine hands systemd a service of its own (a credential in its SMBIOS
table, systemd.system-credentials(7)) that puts a root shell on the serial port. A real computer has no such table.
"""
import argparse
import base64
import hashlib
import json
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

WIDTH, HEIGHT = 1600, 900
SHELL = """[Unit]
DefaultDependencies=no
After=sysinit.target dbus.socket
[Service]
ExecStart=/bin/bash -c 'echo shell-$$((40 + 2)); exec bash --norc --noprofile --noediting -i'
Environment=TERM=dumb PS1= HOME=/root PATH=/usr/bin
StandardInput=tty-force
StandardOutput=tty
StandardError=tty
TTYPath=/dev/ttyS0
Restart=always
"""
WANT = '[Unit]\nWants=live-test.service\n'


def credential(name, text):
    data = base64.b64encode(text.encode()).decode()
    return ['-smbios', f'type=11,value=io.systemd.credential.binary:{name}={data}']


def png(path, ppm):
    """QEMU writes a PPM; a PNG of the standard library alone keeps this script free of packages."""
    magic, size, depth, pixels = ppm.split(b'\n', 3)
    width, height = map(int, size.split())
    rows = b''.join(b'\0' + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))
    return width, height, pixels


class Machine:
    """One computer with the image on a USB stick, and a disk of its own that nothing may write to."""

    def __init__(self, image, out, *, uefi=True, memory=4096, cpus=4, display=None, stick_speed=None, disk=None,
                 usb_boot=True, secure=False):
        self.out = out
        out.mkdir(parents=True, exist_ok=True)
        self.run = Path(out / 'run')
        self.run.mkdir(exist_ok=True)
        self.report = {}
        args = ['qemu-system-x86_64', '-machine', 'q35,smm=on' if secure else 'q35', '-cpu', 'host', '-enable-kvm', '-smp', str(cpus),
                '-m', str(memory), '-nodefaults', '-rtc', 'base=2026-06-01T12:00:00,clock=vm',
                '-qmp', f'unix:{self.run}/qmp,server=on,wait=off',
                '-chardev', f'socket,id=serial,path={self.run}/serial,server=on,wait=off,logfile={out}/serial.log',
                '-serial', 'chardev:serial',
                '-device', 'qemu-xhci,id=usb', '-device', 'usb-tablet,bus=usb.0', '-device', 'usb-kbd,bus=usb.0',
                '-nic', 'user,model=virtio-net-pci',
                '-audiodev', f'wav,id=sound,path={self.run}/sound.wav', '-device', 'ich9-intel-hda',
                '-device', 'hda-duplex,audiodev=sound', '-display', 'none',
                *credential('systemd.extra-unit.live-test.service', SHELL),
                *credential('systemd.unit-dropin.sysinit.target~live-test', WANT)]
        args += display or ['-device', f'virtio-vga,xres={WIDTH},yres={HEIGHT}']
        if uefi:
            kind = '.secboot' if secure else ''
            variables = self.run / 'vars.fd'
            shutil.copy('/usr/share/OVMF/OVMF_VARS_4M.ms.fd' if secure else '/usr/share/OVMF/OVMF_VARS_4M.fd', variables)
            args += ['-drive', f'if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M{kind}.fd',
                     '-drive', f'if=pflash,format=raw,file={variables}']
            if secure:
                args += ['-global', 'driver=cfi.pflash01,property=secure,value=on']
        limit = f',throttling.bps-read={stick_speed * 1000 * 1000}' if stick_speed else ''
        args += ['-drive', f'id=stick,if=none,format=raw,readonly=on,file={image}{limit}',
                 '-device', 'usb-storage,bus=usb.0,drive=stick,removable=on,bootindex=1']
        if disk:
            args += ['-drive', f'id=disk,if=none,format=raw,file={disk}', '-device', 'ide-hd,drive=disk,bootindex=2']
        self.errors = open(out / 'qemu.log', 'wb')
        self.process = subprocess.Popen(args, stdout=self.errors, stderr=subprocess.STDOUT)
        self.started = time.monotonic()
        self.qmp = self.connect('qmp')
        self.qmp_file = self.qmp.makefile('rb')
        self.qmp_file.readline()
        self.command('qmp_capabilities')
        self.serial = self.connect('serial')
        self.pending = b''

    def connect(self, name):
        for _ in range(100):
            if self.process.poll() is not None:
                raise RuntimeError(f'QEMU ended: {(self.out / "qemu.log").read_text()}')
            try:
                link = socket.socket(socket.AF_UNIX)
                link.connect(str(self.run / name))
                link.settimeout(60)
                return link
            except OSError:
                time.sleep(0.1)
        raise RuntimeError(f'no {name} socket')

    def command(self, name, **arguments):
        self.qmp.sendall(json.dumps({'execute': name, 'arguments': arguments}).encode() + b'\n')
        while True:
            reply = json.loads(self.qmp_file.readline())
            if 'return' in reply:
                return reply['return']
            if 'error' in reply:
                raise RuntimeError(f'{name}: {reply["error"]}')

    def seconds(self):
        return round(time.monotonic() - self.started, 1)

    def frame(self):
        file = self.run / 'frame.ppm'
        self.command('screendump', filename=str(file))
        return file.read_bytes()

    def shot(self, name):
        """A picture; answers whether it shows more than one color."""
        _, _, pixels = png(self.out / f'{name}.png', self.frame())
        print(f'  {self.seconds():6} s  {self.out.name}/{name}', flush=True)
        return len(set(pixels[i:i + 3] for i in range(0, len(pixels), 3 * 997))) > 1

    def keys(self, *names, hold=0.05):
        """One chord: keys('meta_l', 'a')."""
        def events(down, order):
            return [{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': key}}} for key in order]
        self.command('input-send-event', events=events(True, names))
        time.sleep(hold)
        self.command('input-send-event', events=events(False, reversed(names)))
        time.sleep(0.1)

    def type(self, text):
        special = {' ': ['spc'], '.': ['dot'], '-': ['minus'], '/': ['slash'], '\n': ['ret'], ':': ['shift', 'semicolon']}
        for letter in text:
            self.keys(*(special.get(letter) or (['shift', letter.lower()] if letter.isupper() else [letter])), hold=0.02)

    def point(self, x, y):
        self.command('input-send-event', events=[
            {'type': 'abs', 'data': {'axis': 'x', 'value': int(x * 32767 / WIDTH)}},
            {'type': 'abs', 'data': {'axis': 'y', 'value': int(y * 32767 / HEIGHT)}}])

    def click(self, x, y):
        self.point(x, y)
        time.sleep(0.2)
        for down in (True, False):
            self.command('input-send-event', events=[{'type': 'btn', 'data': {'down': down, 'button': 'left'}}])
            time.sleep(0.08)

    def wait_shell(self, timeout=240):
        """Until the serial shell says it is there. Nothing may be sent earlier: the firmware and the menu read it too."""
        end = time.monotonic() + timeout
        self.serial.settimeout(1)
        while time.monotonic() < end:
            try:
                self.pending += self.serial.recv(65536)
            except TimeoutError:
                pass
            if b'shell-42' in self.pending:
                time.sleep(0.5)
                self.serial.sendall(b'stty -echo\n')
                return
            if self.process.poll() is not None:
                raise RuntimeError('the machine ended')
        raise TimeoutError('the system never answered on the serial port')

    def sh(self, script, timeout=60):
        """Runs a root command inside and returns what it printed."""
        mark = f'@@{time.monotonic_ns()}'
        packed = base64.b64encode(script.encode()).decode()
        self.pending = b''
        self.serial.settimeout(30)
        # A serial terminal in line mode takes 4095 bytes a line: a long script goes over in parts.
        self.serial.sendall(b'\nS=\n')
        for i in range(0, len(packed), 900):
            self.serial.sendall(f"S=$S'{packed[i:i + 900]}'\n".encode())
        self.serial.sendall(f'base64 -d <<< "$S" > /run/t; echo; echo "{mark[:2]}""{mark[2:]}"; bash /run/t 2>&1 < /dev/null; '
                            f'echo "{mark[:2]}""{mark[2:]}"\n'.encode())
        end = time.monotonic() + timeout
        self.serial.settimeout(1)
        while self.pending.count(mark.encode()) < 2:
            if time.monotonic() > end:
                raise TimeoutError(f'no answer to: {script[:200]}')
            try:
                self.pending += self.serial.recv(65536)
            except TimeoutError:
                pass
            if self.process.poll() is not None:
                raise RuntimeError('the machine ended')
        return self.pending.decode(errors='replace').replace('\r', '').split(mark)[1].strip('\n')

    def user(self, script, timeout=60):
        """The same as the person at the screen, inside the desktop session."""
        quoted = base64.b64encode(script.encode()).decode()
        return self.sh(f"""runuser -u live -- env -C /home/live HOME=/home/live XDG_RUNTIME_DIR=/run/user/1000 \
DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus bash -c '
set -a; eval "$(systemctl --user show-environment)"; set +a; eval "$(base64 -d <<< {quoted})"'""", timeout)

    def wait_for(self, script, timeout, user=False):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if (self.user if user else self.sh)(f'if {script}; then echo yes; fi').endswith('yes'):
                return True
            time.sleep(1)
        return False

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.errors.close()
        shutil.rmtree(self.run, ignore_errors=True)


def make_disk(path):
    """A computer's own disk: Windows' kind of file system, a Linux one and swap, each with something on it."""
    subprocess.run(['truncate', '-s', '600M', path], check=True)
    table = 'label: gpt\nsize=100M, type=uefi\nsize=200M, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\nsize=200M, type=linux\ntype=swap\n'
    subprocess.run(['sfdisk', '-q', path], input=table, text=True, check=True)
    starts = [int(p['start']) for p in json.loads(subprocess.run(['sfdisk', '--json', path], capture_output=True, text=True,
                                                                check=True).stdout)['partitiontable']['partitions']]
    for start, size, make in [(starts[0], 100, ['mkfs.vfat', '-n', 'SYSTEM']), (starts[1], 200, ['mkfs.ntfs', '-qF', '-L', 'Windows']),
                              (starts[2], 200, ['mkfs.ext4', '-qF', '-L', 'Linux']), (starts[3], 90, ['mkswap', '-q'])]:
        part = Path(f'{path}.part')
        subprocess.run(['truncate', '-s', f'{size}M', part], check=True)
        subprocess.run([*make, str(part)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(['dd', f'if={part}', f'of={path}', 'bs=512', f'seek={start}', 'conv=notrunc', 'status=none'], check=True)
        part.unlink()


def digest(path):
    with open(path, 'rb') as file:
        return hashlib.file_digest(file, 'sha256').hexdigest()


def desktop_up(machine, timeout=240):
    """Waits for the first frame of the desktop's shell and notes when it came, counted from the power button."""
    machine.wait_shell(timeout)
    machine.report['system answers after'] = machine.seconds()
    up = machine.wait_for('systemctl --user -M live@ is-active -q andromeda-shell.service', timeout)
    machine.report['desktop after'] = machine.seconds() if up else None
    return up


def details(machine):
    """What a person would want to know when something looks wrong."""
    for name, script in {
        'journal': 'journalctl -b --no-pager -o short-monotonic | tail -n 4000',
        'failed-units': 'systemctl --failed --no-pager --plain; systemctl --user -M live@ --failed --no-pager --plain',
        'analyze': 'systemd-analyze; systemd-analyze blame --no-pager | head -40; systemd-analyze critical-chain --no-pager',
        'memory': 'free -m; df -h / /run/archiso/cowspace; ps -eo rss,comm --sort=-rss | head -25',
        'system': 'cat /proc/cmdline /etc/os-release; loginctl; lsblk -o NAME,SIZE,RO,RM,TYPE,FSTYPE,MOUNTPOINTS; swapon; lsmod | head -60',
    }.items():
        try:
            (machine.out / f'{name}.txt').write_text(machine.sh(script, 120) + '\n')
        except TimeoutError as error:
            (machine.out / f'{name}.txt').write_text(f'{error}\n')


def watch(machine, seconds, every):
    """Pictures of the start, as someone in front of the screen sees it."""
    end = machine.started + seconds
    while time.monotonic() < end:
        machine.shot(f'start-{int(machine.seconds()):03}')
        time.sleep(every)


def try_uefi(image, out):
    disk = out / 'disk.img'
    out.mkdir(parents=True, exist_ok=True)
    make_disk(disk)
    before = digest(disk)
    machine = Machine(image, out, disk=disk, stick_speed=100)
    try:
        watch(machine, 60, 3)
        up = desktop_up(machine)
        time.sleep(15)
        machine.shot('first-screen')
        details(machine)
        if up:
            # An answer to: does trying change the computer?
            machine.sh('udevadm settle; for p in /dev/sd?[0-9]; do udisksctl mount -b $p; done; sync')
            machine.report['own disk'] = machine.sh("lsblk -rno NAME,RO,MOUNTPOINTS,FSTYPE | grep -v loop")
        # The chip was set to June 2026: it still says so when nothing wrote to it.
        chip = 'cat /sys/class/rtc/rtc0/date'
        early = machine.sh(chip)
        machine.sh('timedatectl set-timezone Asia/Kathmandu; sleep 2')
        machine.report['clock chip'] = {'after the start': early, 'after a new time zone': machine.sh(chip), 'the system says': machine.sh('date')}
        machine.sh('systemctl --no-block poweroff')
        try:
            machine.process.wait(90)
        except subprocess.TimeoutExpired:
            machine.report['shutdown'] = 'did not finish in 90 s'
            machine.shot('shutdown-stuck')
    finally:
        machine.stop()
    machine.report['own disk unchanged'] = digest(disk) == before
    disk.unlink()
    untouched = all(day.startswith('2026-06') for day in (early, machine.report['clock chip']['after a new time zone']))
    return machine.report, up and machine.report['own disk unchanged'] and untouched


def try_bios(image, out):
    machine = Machine(image, out, uefi=False, stick_speed=100)
    try:
        time.sleep(3)
        machine.shot('menu')
        up = desktop_up(machine)
        time.sleep(15)
        machine.shot('first-screen')
        details(machine)
    finally:
        machine.stop()
    return machine.report, up


def wizard(machine):
    """Through the first-run setup, a picture of each page. Enter goes on, except where the page asks for a click."""
    pages = []
    newest = "journalctl -b --no-pager | grep -ao 'setup-wizard\\] page [a-z]*' | tail -n 1 | cut -d' ' -f3"
    for _ in range(16):
        page = machine.sh(newest)
        if not pages or page != pages[-1]:
            time.sleep(1.5)
            pages.append(page)
            machine.shot(f'setup-{len(pages):02}-{page}')
        if machine.sh('test -e /home/live/.local/state/andromeda/shell/.setup-complete && echo done') == 'done':
            break
        if page == 'bring':
            machine.click(WIDTH // 2, 478)  # "Set up as new"
        else:
            machine.keys('ret')
        time.sleep(1.5)
        if page == 'phone' and machine.sh(newest) == page:
            machine.click(985, 622)  # "Set Up Later"
            time.sleep(1.5)
    return pages


def try_tour(image, out):
    """The first minutes of someone who tries it: the setup, a few apps, Nepali, sound, the lock screen, signing out."""
    machine = Machine(image, out)
    report = machine.report
    try:
        if not desktop_up(machine):
            machine.shot('no-desktop')
            details(machine)
            return report, False
        time.sleep(8)
        report['setup pages'] = wizard(machine)
        for second in (3, 6, 9, 12):
            time.sleep(3)
            machine.shot(f'after-setup-{second:02}')
        report['fonts'] = machine.user("fc-match sans-serif; fc-match Inter; fc-match 'Inter Variable'; fc-match monospace; fc-match :lang=ne")
        report['sound'] = machine.user('wpctl status | sed -n "/Audio/,/Video/p" | head -20; pw-play /usr/share/sounds/freedesktop/stereo/complete.oga && echo played')
        for name, command, seconds in [
            ('files', 'systemd-run --user -q andromeda-files', 5),
            ('settings', 'andromeda-shell msg settings-open', 5),
            ('store', 'systemd-run --user -q andromeda-app-store', 8),
            ('install', 'systemd-run --user -q firefox --new-window file:///usr/share/andromeda-live/install.html', 25),
            ('control-center', 'andromeda-shell msg panel-toggle control-center', 3),
        ]:
            report[name] = machine.user(command)
            time.sleep(seconds)
            machine.shot(f'app-{name}')
            machine.keys('esc') if name == 'control-center' else machine.user('andromeda msg window-close')
            time.sleep(2)
        # Nepali, typed on the same keys
        report['layouts'] = machine.user("""printf '\\n[input.keyboard]\\nlayout = "us,np"\\n' >> ~/.config/andromeda/config.toml; sleep 2; andromeda keyboard-layouts
andromeda msg keyboard-layout-next; andromeda keyboard-layouts; systemd-run --user -q andromeda-editor""")
        time.sleep(6)
        machine.keys('ctrl', 'n')
        time.sleep(1)
        machine.type('gdit ')
        machine.type('ahlrepk')
        time.sleep(1)
        machine.shot('nepali')
        machine.user('andromeda msg keyboard-layout-next')
        for action in ('lock', 'logout'):
            report[action] = machine.user(f'andromeda-shell msg session {action}')
            time.sleep(6)
            machine.shot(action)
            machine.keys('ret')
            time.sleep(8)
            machine.shot(f'{action}-then-enter')
            report[f'{action}, then Enter'] = machine.sh(
                'loginctl list-sessions --no-legend; loginctl list-sessions --no-legend | while read -r s _; do loginctl show-session $s -p Name -p LockedHint -p Active -p Class; done')
        details(machine)
        # Wi-Fi without a radio: the kernel's pretend ones, one of them an access point.
        machine.sh('modprobe mac80211_hwsim radios=2; sleep 3; nmcli dev wifi hotspot ifname wlan1 ssid "Himalaya Cafe" password namaste123; sleep 8')
        report['wi-fi'] = machine.sh('nmcli -f SSID,SECURITY dev wifi list ifname wlan0 --rescan yes; rfkill; nmcli dev')
    finally:
        machine.stop()
    fonts = all(name in report['fonts'] for name in ('Inter', 'Devanagari')) and 'Mono' not in report['fonts'].split('\n')[1]
    return report, 'done' in report['setup pages'] and 'played' in report['sound'] and fonts


def try_basic(image, out):
    """The second entry of the menu, on a plain card: no graphics driver, the processor draws."""
    good = True
    report = {}
    for name, uefi in (('uefi', True), ('bios', False)):
        machine = Machine(image, out / name, uefi=uefi, display=['-device', 'VGA'])
        try:
            time.sleep(4 if uefi else 3)
            machine.keys('down')
            machine.shot('menu')
            machine.keys('ret')
            good = bool(desktop_up(machine)) and good
            time.sleep(15)
            machine.shot('first-screen')
            details(machine)
            machine.report['cards'] = machine.sh('ls -l /sys/class/drm/card*/device/driver; cat /proc/cmdline')
        finally:
            machine.stop()
        report[name] = machine.report
    return report, good


def try_nothing(image, out):
    """No graphics at all, only text, as with a card Linux has nothing for: the screen has to say so."""
    machine = Machine(image, out, uefi=False, display=['-device', 'VGA'])
    try:
        time.sleep(3)
        machine.keys('tab')  # the menu lets the line that starts Linux be changed
        machine.type(' nomodeset')
        machine.shot('menu')
        machine.keys('ret')
        machine.wait_shell()
        said = machine.wait_for('systemctl is-active -q andromeda-live-failed.service', 120)
        machine.report['said after'] = machine.seconds()
        time.sleep(4)
        machine.shot('message')
        details(machine)
    finally:
        machine.stop()
    return machine.report, said


def try_secure(image, out):
    """Secure Boot on, with Microsoft's keys: the firmware has to refuse the stick. The picture is for the guide."""
    machine = Machine(image, out, secure=True)
    try:
        for second in (6, 20):
            time.sleep(second - machine.seconds())
            machine.shot(f'refused-{second}')
    finally:
        machine.stop()
    return machine.report, True


SCENARIOS = {'uefi': try_uefi, 'bios': try_bios, 'tour': try_tour, 'basic': try_basic, 'nothing': try_nothing, 'secure': try_secure}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('image', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('--together', type=int, default=1, help='scenarios to run at the same time; their times then mean little')
    parser.add_argument('scenarios', nargs='*', default=list(SCENARIOS))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    report = {'image': args.image.name, 'bytes': args.image.stat().st_size}

    def run(name):
        try:
            result, passed = SCENARIOS[name](args.image, args.out / name)
        except (RuntimeError, TimeoutError, ValueError, subprocess.CalledProcessError) as error:
            result, passed = {'error': str(error)}, False
        result['passed'] = bool(passed)
        print(f'{name}: {"passed" if passed else "FAILED"}\n{json.dumps(result, indent=2)}', flush=True)
        report[name] = result
        (args.out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
        return passed

    with ThreadPoolExecutor(args.together) as pool:
        good = list(pool.map(run, args.scenarios))
    sys.exit(0 if all(good) else 1)


if __name__ == '__main__':
    main()
