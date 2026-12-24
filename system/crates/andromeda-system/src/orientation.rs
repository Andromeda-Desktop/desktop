//! How the display is held, from its accelerometer (kernel iio). Reads sysfs, so it needs no other daemon; systemd's
//! hwdb gives the mount matrix of each known device through udev.

use std::path::{Path, PathBuf};

use anyhow::{Context, Result, anyhow};

/// `Orientation` values: the edge of the display that points up.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
#[repr(u32)]
pub enum Orientation {
    #[default]
    Unknown = 0,
    Normal = 1,
    LeftUp = 2,
    BottomUp = 3,
    RightUp = 4,
}

/// Past this angle from the horizontal an axis counts as pointing up.
const THRESHOLD_DEGREES: f64 = 35.0;

/// A turn reaches the display when this many readings in a row agree: a jolt or a passing tilt does not.
const AGREEING_READS: u32 = 2;

type Matrix = [[f64; 3]; 3];
const IDENTITY: Matrix = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];

/// The accelerometer of the display.
#[derive(Debug)]
pub struct Accelerometer {
    device: PathBuf,
    mount: Matrix,
}

impl Accelerometer {
    /// The accelerometer that moves with the display: a 2-in-1 can have a second one in its base.
    pub fn find(root: &Path) -> Result<Self> {
        let devices = root.join("sys/bus/iio/devices");
        let mut found: Vec<PathBuf> = std::fs::read_dir(&devices)
            .with_context(|| devices.display().to_string())?
            .flatten()
            .map(|e| e.path())
            .filter(|p| ["x", "y", "z"].iter().all(|axis| p.join(format!("in_accel_{axis}_raw")).exists()))
            .collect();
        found.sort();
        found
            .into_iter()
            .find_map(|device| {
                let udev = udev_properties(root, &device);
                (!in_base(&device, &udev)).then(|| Self { mount: mount_matrix(&device, &udev), device })
            })
            .ok_or_else(|| anyhow!("no accelerometer"))
    }

    /// Acceleration along the display's own axes. Only the ratio of the axes counts, so the unit does not matter.
    pub fn read(&self) -> Result<[f64; 3]> {
        let mut raw = [0.0; 3];
        for (value, axis) in raw.iter_mut().zip(["x", "y", "z"]) {
            let read = |name: String| -> Result<f64> {
                let path = self.device.join(name);
                let text = std::fs::read_to_string(&path).with_context(|| path.display().to_string())?;
                text.trim().parse().with_context(|| format!("{}: {text:?}", path.display()))
            };
            let scale =
                read(format!("in_accel_{axis}_scale")).or_else(|_| read("in_accel_scale".into())).unwrap_or(1.0);
            let offset =
                read(format!("in_accel_{axis}_offset")).or_else(|_| read("in_accel_offset".into())).unwrap_or(0.0);
            *value = (read(format!("in_accel_{axis}_raw"))? + offset) * scale;
        }
        Ok(self.mount.map(|row| row[0].mul_add(raw[0], row[1].mul_add(raw[1], row[2] * raw[2]))))
    }
}

/// udev's properties of an iio device (`E:KEY=value` lines of its database entry).
fn udev_properties(root: &Path, device: &Path) -> Vec<(String, String)> {
    let name = device.file_name().and_then(|n| n.to_str()).unwrap_or_default();
    let id = std::fs::read_to_string(device.join("dev"))
        .map_or_else(|_| format!("+iio:{name}"), |number| format!("c{}", number.trim()));
    let text = std::fs::read_to_string(root.join("run/udev/data").join(id)).unwrap_or_default();
    text.lines()
        .filter_map(|line| line.strip_prefix("E:")?.split_once('='))
        .map(|(key, value)| (key.to_owned(), value.to_owned()))
        .collect()
}

fn property<'a>(udev: &'a [(String, String)], key: &str) -> Option<&'a str> {
    udev.iter().find(|(k, _)| k == key).map(|(_, v)| v.as_str())
}

/// Whether the sensor sits in the keyboard half: udev's hwdb says so, or the driver does (`label`, `location`).
fn in_base(device: &Path, udev: &[(String, String)]) -> bool {
    if let Some(location) = property(udev, "ACCEL_LOCATION") {
        return location == "base";
    }
    ["label", "location"].iter().any(|file| {
        std::fs::read_to_string(device.join(file)).is_ok_and(|text| matches!(text.trim(), "accel-base" | "base"))
    })
}

/// udev's hwdb first, as it corrects what the firmware reports.
fn mount_matrix(device: &Path, udev: &[(String, String)]) -> Matrix {
    property(udev, "ACCEL_MOUNT_MATRIX")
        .and_then(parse_matrix)
        .or_else(|| {
            ["in_accel_mount_matrix", "in_mount_matrix", "mount_matrix"]
                .iter()
                .find_map(|file| parse_matrix(&std::fs::read_to_string(device.join(file)).ok()?))
        })
        .unwrap_or(IDENTITY)
}

/// `x1, y1, z1; x2, y2, z2; x3, y3, z3`
fn parse_matrix(text: &str) -> Option<Matrix> {
    let mut matrix = [[0.0; 3]; 3];
    let mut rows = text.trim().split(';');
    for row in &mut matrix {
        let mut values = rows.next()?.split(',');
        for value in row.iter_mut() {
            *value = values.next()?.trim().parse().ok().filter(|v: &f64| v.is_finite())?;
        }
        if values.next().is_some() {
            return None;
        }
    }
    (rows.next().is_none() && matrix.iter().all(|row| row.iter().any(|v| *v != 0.0))).then_some(matrix)
}

/// The edge that points up. Lying flat, or between two edges, keeps `previous`. The signs are the ones the mount
/// matrices in systemd's hwdb are written for: a display that stands upright reads a negative y.
pub fn orientation(accel: [f64; 3], previous: Orientation) -> Orientation {
    let [x, y, z] = accel;
    if !accel.iter().all(|v| v.is_finite()) || accel.iter().all(|v| *v == 0.0) {
        return previous;
    }
    let portrait = x.atan2(y.hypot(z)).to_degrees();
    let landscape = y.atan2(x.hypot(z)).to_degrees();
    match (portrait.abs() > THRESHOLD_DEGREES, landscape.abs() > THRESHOLD_DEGREES) {
        (true, false) if portrait > 0.0 => Orientation::LeftUp,
        (true, false) => Orientation::RightUp,
        (false, true) if landscape > 0.0 => Orientation::BottomUp,
        (false, true) => Orientation::Normal,
        _ => previous,
    }
}

/// Settles readings into the orientation to publish.
#[derive(Debug, Default)]
pub struct Settle {
    shown: Orientation,
    candidate: Orientation,
    agreeing: u32,
}

impl Settle {
    pub fn update(&mut self, accel: [f64; 3]) -> Orientation {
        let read = orientation(accel, self.shown);
        if read == self.candidate {
            self.agreeing = self.agreeing.saturating_add(1);
        } else {
            self.candidate = read;
            self.agreeing = 1;
        }
        // The first orientation has nothing to protect.
        if self.agreeing >= AGREEING_READS || self.shown == Orientation::Unknown {
            self.shown = self.candidate;
        }
        self.shown
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::{Accelerometer, IDENTITY, Orientation, Settle, orientation, parse_matrix};
    use std::fs;
    use std::path::{Path, PathBuf};

    const G: f64 = 9.81;

    fn root(name: &str) -> PathBuf {
        let root = std::env::temp_dir().join(format!("orientation-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        root
    }

    fn sensor(root: &Path, device: &str, raw: [i32; 3], files: &[(&str, &str)]) {
        let dir = root.join("sys/bus/iio/devices").join(device);
        fs::create_dir_all(&dir).unwrap();
        for (axis, value) in ["x", "y", "z"].iter().zip(raw) {
            fs::write(dir.join(format!("in_accel_{axis}_raw")), format!("{value}\n")).unwrap();
        }
        for (name, value) in files {
            fs::write(dir.join(name), value).unwrap();
        }
    }

    fn udev(root: &Path, id: &str, text: &str) {
        let dir = root.join("run/udev/data");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join(id), text).unwrap();
    }

    #[test]
    fn each_edge_up_has_its_orientation() {
        let from = |accel| orientation(accel, Orientation::Unknown);
        assert_eq!(from([0.0, -G, 0.0]), Orientation::Normal);
        assert_eq!(from([G, 0.0, 0.0]), Orientation::LeftUp);
        assert_eq!(from([0.0, G, 0.0]), Orientation::BottomUp);
        assert_eq!(from([-G, 0.0, 0.0]), Orientation::RightUp);
        // Leaning back on a lap, 40 degrees up from the horizontal.
        assert_eq!(from([0.0, -6.3, 7.5]), Orientation::Normal);
    }

    #[test]
    fn flat_or_between_two_edges_keeps_the_last_orientation() {
        for previous in [Orientation::Unknown, Orientation::Normal, Orientation::RightUp] {
            assert_eq!(orientation([0.1, -0.2, G], previous), previous);
            assert_eq!(orientation([0.0, 0.0, -G], previous), previous);
            assert_eq!(orientation([G, -G, 0.0], previous), previous);
            assert_eq!(orientation([0.0; 3], previous), previous);
            assert_eq!(orientation([f64::NAN, -G, 0.0], previous), previous);
        }
    }

    #[test]
    fn one_stray_reading_does_not_turn() {
        let mut settle = Settle::default();
        assert_eq!(settle.update([0.0, -G, 0.0]), Orientation::Normal);
        assert_eq!(settle.update([G, 0.0, 0.0]), Orientation::Normal);
        assert_eq!(settle.update([0.0, -G, 0.0]), Orientation::Normal);
        assert_eq!(settle.update([G, 0.0, 0.0]), Orientation::Normal);
        assert_eq!(settle.update([G, 0.0, 0.0]), Orientation::LeftUp);
        // Put down flat: stays as it was held.
        assert_eq!(settle.update([0.0, 0.0, G]), Orientation::LeftUp);
        assert_eq!(settle.update([0.0, 0.0, G]), Orientation::LeftUp);
    }

    #[test]
    fn a_matrix_needs_nine_numbers() {
        assert_eq!(parse_matrix("1, 0, 0; 0, 1, 0; 0, 0, 1\n"), Some(IDENTITY));
        assert_eq!(parse_matrix("0, -1, 0;1,0,0;0, 0, 1").unwrap()[0], [0.0, -1.0, 0.0]);
        for bad in
            ["", "1, 0; 0, 1", "1, 0, 0; 0, 1, 0", "1,0,0,0;0,1,0;0,0,1", "a,0,0;0,1,0;0,0,1", "0,0,0;0,1,0;0,0,1"]
        {
            assert_eq!(parse_matrix(bad), None, "{bad}");
        }
    }

    #[test]
    fn finds_the_display_sensor_and_turns_its_axes() {
        let root = root("find");
        assert!(Accelerometer::find(&root).is_err());
        // An ambient light sensor and the accelerometer in the base do not count.
        fs::create_dir_all(root.join("sys/bus/iio/devices/iio:device0")).unwrap();
        fs::write(root.join("sys/bus/iio/devices/iio:device0/in_illuminance_raw"), "1\n").unwrap();
        sensor(&root, "iio:device1", [0, 0, 1000], &[("label", "accel-base\n")]);
        assert!(Accelerometer::find(&root).is_err());
        sensor(&root, "iio:device2", [0, 0, 1000], &[("dev", "241:2\n")]);
        udev(&root, "c241:2", "I:1\nE:ACCEL_LOCATION=base\n");
        assert!(Accelerometer::find(&root).is_err());

        sensor(&root, "iio:device3", [-1000, 0, 0], &[("dev", "241:3\n"), ("in_accel_scale", "0.00981\n")]);
        let read = || orientation(Accelerometer::find(&root).unwrap().read().unwrap(), Orientation::Unknown);
        assert_eq!(read(), Orientation::RightUp);
        // The driver's matrix applies without one from the hwdb, which wins.
        fs::write(root.join("sys/bus/iio/devices/iio:device3/in_mount_matrix"), "-1, 0, 0; 0, 1, 0; 0, 0, 1\n")
            .unwrap();
        assert_eq!(read(), Orientation::LeftUp);
        udev(&root, "c241:3", "I:1\nE:ID_PATH=x\nE:ACCEL_MOUNT_MATRIX=0, 1, 0; 1, 0, 0; 0, 0, 1\n");
        assert_eq!(read(), Orientation::Normal);
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_sensor_with_a_scale_per_axis_reads_in_one_unit() {
        let root = root("scale");
        sensor(
            &root,
            "iio:device0",
            [100, -100, 0],
            &[("in_accel_x_scale", "0.01\n"), ("in_accel_y_scale", "0.0981\n"), ("in_accel_z_scale", "0.0981\n")],
        );
        let accel = Accelerometer::find(&root).unwrap().read().unwrap();
        assert!((accel[0] - 1.0).abs() < 1e-9 && (accel[1] + 9.81).abs() < 1e-9);
        assert_eq!(orientation(accel, Orientation::Unknown), Orientation::Normal);
        fs::remove_dir_all(&root).unwrap();
    }
}
