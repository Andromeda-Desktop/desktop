//! The part of `LibRaw`'s C interface that develops a photo. `LibRaw` is found when the program runs, so nothing that
//! links to this needs it, and a computer without it still shows the camera's own picture.
#![allow(unsafe_code)]

use crate::calm::Rooted;
use anyhow::{Context, Result, ensure};
use libc::{RTLD_LOCAL, RTLD_NOW, c_char, c_float, c_int, c_uint, c_void, dlopen, dlsym};
use std::ffi::CStr;
use std::ptr::NonNull;

/// Every version whose functions below are the same.
const NAMES: [&CStr; 4] = [c"libraw_r.so.23", c"libraw_r.so.24", c"libraw_r.so.25", c"libraw_r.so.22"];

type Photo = *mut c_void;
type Step = unsafe extern "C" fn(Photo) -> c_int;
type SetInt = unsafe extern "C" fn(Photo, c_int);
type SetFloat = unsafe extern "C" fn(Photo, c_int, c_float);

/// `libraw_processed_image_t`: its bytes follow the header.
#[repr(C)]
struct Header {
    kind: c_int,
    height: u16,
    width: u16,
    colors: u16,
    bits: u16,
    data_size: c_uint,
}
const BITMAP: c_int = 2;

pub struct LibRaw {
    init: unsafe extern "C" fn(c_uint) -> Photo,
    close: unsafe extern "C" fn(Photo),
    open: unsafe extern "C" fn(Photo, *const c_void, usize) -> c_int,
    unpack: Step,
    process: Step,
    image: unsafe extern "C" fn(Photo, *mut c_int) -> *mut Header,
    clear: unsafe extern "C" fn(*mut Header),
    cam_mul: unsafe extern "C" fn(Photo, c_int) -> c_float,
    user_mul: SetFloat,
    gamma: SetFloat,
    bits: SetInt,
    color: SetInt,
    demosaic: SetInt,
    highlight: SetInt,
    plain: SetInt,
}

fn find<T: Copy>(library: NonNull<c_void>, name: &CStr) -> Result<T> {
    const { assert!(size_of::<T>() == size_of::<*mut c_void>()) }
    // SAFETY: the library stays loaded, and `name` ends with a zero.
    let at = unsafe { dlsym(library.as_ptr(), name.as_ptr()) };
    ensure!(!at.is_null(), "LibRaw has no {name:?}");
    // SAFETY: T is a function pointer with the signature LibRaw's header gives that name (the types of `LibRaw`).
    Ok(unsafe { std::mem::transmute_copy::<*mut c_void, T>(&at) })
}

impl LibRaw {
    /// Loads the library; before the sandbox closes the way to it.
    pub fn load() -> Result<Self> {
        let library = NAMES
            .iter()
            // SAFETY: the names end with a zero; LibRaw's initialisers have no needs.
            .find_map(|name| NonNull::new(unsafe { dlopen(name.as_ptr().cast::<c_char>(), RTLD_NOW | RTLD_LOCAL) }))
            .context("LibRaw is not here")?;
        Ok(Self {
            init: find(library, c"libraw_init")?,
            close: find(library, c"libraw_close")?,
            open: find(library, c"libraw_open_buffer")?,
            unpack: find(library, c"libraw_unpack")?,
            process: find(library, c"libraw_dcraw_process")?,
            image: find(library, c"libraw_dcraw_make_mem_image")?,
            clear: find(library, c"libraw_dcraw_clear_mem")?,
            cam_mul: find(library, c"libraw_get_cam_mul")?,
            user_mul: find(library, c"libraw_set_user_mul")?,
            gamma: find(library, c"libraw_set_gamma")?,
            bits: find(library, c"libraw_set_output_bps")?,
            color: find(library, c"libraw_set_output_color")?,
            demosaic: find(library, c"libraw_set_demosaic")?,
            highlight: find(library, c"libraw_set_highlight")?,
            plain: find(library, c"libraw_set_no_auto_bright")?,
        })
    }

    /// The upright photo in sRGB's colours, white balanced as the camera chose.
    pub fn develop(&self, file: &[u8]) -> Result<Rooted> {
        // SAFETY: init has no needs; the photo is closed below, whatever happens.
        let photo = unsafe { (self.init)(0) };
        ensure!(!photo.is_null(), "no memory");
        let result = self.developed(photo, file);
        // SAFETY: from init, closed once.
        unsafe { (self.close)(photo) };
        result
    }

    fn developed(&self, photo: Photo, file: &[u8]) -> Result<Rooted> {
        let went = |what: &str, code: c_int| -> Result<()> {
            ensure!(code == 0, "{what}: {code}");
            Ok(())
        };
        // SAFETY: `photo` is open, `file` outlives it, and the setters take any value.
        unsafe {
            went("open", (self.open)(photo, file.as_ptr().cast(), file.len()))?;
            went("unpack", (self.unpack)(photo))?;
            let light = [0, 1, 2, 3].map(|i| (self.cam_mul)(photo, i));
            if light[0] > 1e-5 && light[1] > 1e-5 && light[2] > 1e-5 {
                (0..).zip(light).for_each(|(i, v)| (self.user_mul)(photo, i, v));
            }
            (self.gamma)(photo, 0, 1.0);
            (self.gamma)(photo, 1, 1.0);
            (self.bits)(photo, 16);
            (self.color)(photo, 1); // sRGB's colours
            (self.demosaic)(photo, 3); // AHD
            (self.highlight)(photo, 2); // what one colour lost, the others tell
            (self.plain)(photo, 1); // no brightening of its own
            went("process", (self.process)(photo))?;
        }
        let mut code = 0;
        // SAFETY: a processed photo; the image is cleared below and copied before.
        let image = unsafe { (self.image)(photo, &raw mut code) };
        let image = NonNull::new(image).with_context(|| format!("no picture: {code}"))?;
        let out = copied(image);
        // SAFETY: from make_mem_image, cleared once.
        unsafe { (self.clear)(image.as_ptr()) };
        out
    }
}

fn copied(image: NonNull<Header>) -> Result<Rooted> {
    // SAFETY: LibRaw filled the header in.
    let head = unsafe { image.as_ref() };
    let (width, height, colors) = (usize::from(head.width), usize::from(head.height), usize::from(head.colors));
    ensure!(head.kind == BITMAP && head.bits == 16 && matches!(colors, 1 | 3), "a picture of another kind");
    let count = width * height * colors;
    ensure!(count > 0 && head.data_size as usize == count * 2, "a picture of another size");
    #[allow(clippy::cast_ptr_alignment)] // the next line says why it is aligned
    // SAFETY: data_size bytes follow the header, which is 16 long, so they are aligned for u16.
    let values = unsafe { std::slice::from_raw_parts(image.as_ptr().cast::<u8>().add(DATA).cast::<u16>(), count) };
    let root: Vec<u16> = (0..=u16::MAX).map(|v| (f64::from(v) * 65535.0).sqrt().round() as u16).collect();
    let root = |v: u16| root[usize::from(v)];
    let rgb = if colors == 3 {
        values.as_chunks::<3>().0.iter().map(|c| c.map(root)).collect()
    } else {
        values.iter().map(|&v| [root(v); 3]).collect()
    };
    Ok(Rooted { width, height, rgb })
}
/// Where the bytes begin: `data` is an array of bytes right after `data_size`.
const DATA: usize = std::mem::offset_of!(Header, data_size) + size_of::<c_uint>();
