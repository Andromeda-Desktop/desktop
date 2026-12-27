//! Whether a folder is on a drive that a person can pull out: a USB stick or disk, a memory card.

use std::fs;
use std::io;
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};

/// Waits until the drive holds all that was written to `dir`, when it is one that can be pulled out.
pub fn settle(dir: &Path) -> io::Result<()> {
    if can_be_pulled(dir) {
        rustix::fs::syncfs(fs::File::open(dir)?)?;
    }
    Ok(())
}

/// Phones and network folders are no block devices, so they never count. Nor does the drive the system runs from.
pub fn can_be_pulled(dir: &Path) -> bool {
    let dev = |path: &Path| fs::metadata(path).map(|meta| meta.dev());
    let (Ok(dir), Ok(root)) = (dev(dir), dev(Path::new("/"))) else { return false };
    dir != root && pulled_out(Path::new("/sys"), dir, root)
}

fn pulled_out(sys: &Path, dev: u64, root: u64) -> bool {
    let of = |dev| {
        let mut found = Vec::new();
        let device = format!("dev/block/{}:{}", rustix::fs::major(dev), rustix::fs::minor(dev));
        disks(&sys.join(device), &mut found);
        found
    };
    let running = of(root);
    of(dev).iter().any(|disk| !running.contains(disk) && comes_out(disk))
}

/// The disks behind a block device: the one a partition is on, and those under an encrypted or joined device.
fn disks(device: &Path, found: &mut Vec<PathBuf>) {
    let Ok(device) = fs::canonicalize(device) else { return };
    let disk = match device.parent() {
        Some(parent) if device.join("partition").exists() => parent.to_path_buf(),
        _ => device,
    };
    let mut below = fs::read_dir(disk.join("slaves")).into_iter().flatten().flatten().peekable();
    if below.peek().is_none() {
        found.push(disk);
        return;
    }
    for device in below {
        disks(&device.path(), found);
    }
}

/// `removable` is 0 for a USB hard disk and for a card in a built-in reader, so where the disk hangs counts as well.
fn comes_out(disk: &Path) -> bool {
    let says = |file: &str, value: &str| fs::read_to_string(disk.join(file)).is_ok_and(|text| text.trim() == value);
    let on_usb = disk.components().any(|part| {
        let name = part.as_os_str().to_string_lossy();
        name.strip_prefix("usb").is_some_and(|bus| !bus.is_empty() && bus.bytes().all(|b| b.is_ascii_digit()))
    });
    on_usb || says("removable", "1") || says("device/type", "SD")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;

    #[test]
    fn sticks_usb_disks_and_cards_come_out_and_the_running_disk_does_not() {
        let root = tempfile::tempdir().expect("tmp");
        let sys = root.path();
        fs::create_dir_all(sys.join("dev/block")).expect("mkdir");
        // name, where the disk hangs, removable, type, its number; each has one partition with the next number.
        let disk = |at: &str, removable: &str, kind: &str, minor: u32| {
            let (dir, name) = (sys.join("devices").join(at), Path::new(at).file_name().expect("name").to_owned());
            let part = dir.join(format!("{}1", name.to_string_lossy()));
            fs::create_dir_all(part.join("slaves")).expect("mkdir");
            fs::create_dir_all(dir.join("device")).expect("mkdir");
            fs::create_dir_all(dir.join("slaves")).expect("mkdir");
            fs::write(dir.join("removable"), format!("{removable}\n")).expect("write");
            fs::write(dir.join("device/type"), format!("{kind}\n")).expect("write");
            fs::write(part.join("partition"), "1\n").expect("write");
            symlink(&dir, sys.join(format!("dev/block/8:{minor}"))).expect("link");
            symlink(&part, sys.join(format!("dev/block/8:{}", minor + 1))).expect("link");
            part
        };
        disk("pci0/ata1/block/sda", "0", "0", 0);
        disk("pci0/usb2/2-1/block/sdb", "1", "0", 16);
        let backup = disk("pci0/usb12/12-1/block/sdc", "0", "0", 32);
        disk("platform/mmc_host/mmc0/block/mmcblk0", "0", "SD", 48);
        disk("platform/mmc_host/mmc1/block/mmcblk1", "0", "MMC", 64);
        let locked = sys.join("devices/virtual/block/dm-0");
        fs::create_dir_all(locked.join("slaves")).expect("mkdir");
        symlink(&backup, locked.join("slaves/sdc1")).expect("link");
        symlink(&locked, sys.join("dev/block/252:0")).expect("link");

        let dev = rustix::fs::makedev;
        let system = dev(8, 1);
        let out = |dev| pulled_out(sys, dev, system);
        assert!(!out(dev(8, 1)), "the system disk");
        assert!(out(dev(8, 17)), "a partition of a stick");
        assert!(out(dev(8, 16)), "a stick with no partitions");
        assert!(out(dev(8, 33)), "a USB hard disk");
        assert!(out(dev(252, 0)), "an encrypted USB hard disk");
        assert!(out(dev(8, 49)), "a card in a built-in reader");
        assert!(!out(dev(8, 65)), "built-in flash memory");
        assert!(!out(dev(0, 53)), "a phone or a network folder");
        assert!(!pulled_out(sys, dev(8, 17), dev(8, 16)), "the stick the system runs from");
    }
}
