//! Well-known programs Linux has no version of, and the apps on Flathub that do the same kind of work.

/// A program: its name, what people type for it (lower case), the apps, the closest first. An app that Flathub does not
/// have is left out when somebody asks.
pub struct Program {
    pub name: &'static str,
    typed: &'static [&'static str],
    pub apps: &'static [&'static str],
}

const fn program(name: &'static str, typed: &'static [&'static str], apps: &'static [&'static str]) -> Program {
    Program { name, typed, apps }
}

const PROGRAMS: &[Program] = &[
    program(
        "Photoshop",
        &["photoshop", "adobe photoshop"],
        &["org.gimp.GIMP", "org.kde.krita", "org.darktable.Darktable"],
    ),
    program(
        "Lightroom",
        &["lightroom", "adobe lightroom", "capture one"],
        &["org.darktable.Darktable", "com.rawtherapee.RawTherapee"],
    ),
    program("Illustrator", &["illustrator", "adobe illustrator"], &["org.inkscape.Inkscape"]),
    program("CorelDRAW", &["coreldraw", "corel draw"], &["org.inkscape.Inkscape"]),
    program("InDesign", &["indesign", "adobe indesign"], &["net.scribus.Scribus"]),
    program(
        "Premiere Pro",
        &["premiere", "premiere pro", "adobe premiere", "adobe premiere pro"],
        &["org.kde.kdenlive", "org.shotcut.Shotcut", "org.openshot.OpenShot"],
    ),
    program(
        "Final Cut Pro",
        &["final cut", "final cut pro"],
        &["org.kde.kdenlive", "org.shotcut.Shotcut", "org.openshot.OpenShot"],
    ),
    program("iMovie", &["imovie"], &["org.openshot.OpenShot", "org.shotcut.Shotcut", "org.kde.kdenlive"]),
    program("After Effects", &["after effects", "adobe after effects"], &["fr.natron.Natron", "org.blender.Blender"]),
    program("Audition", &["adobe audition"], &["org.audacityteam.Audacity", "org.ardour.Ardour"]),
    program(
        "Acrobat",
        &["acrobat", "adobe acrobat", "acrobat reader", "adobe reader"],
        &["org.kde.okular", "org.gnome.Papers", "com.github.xournalpp.xournalpp"],
    ),
    program(
        "Microsoft Office",
        &["microsoft office", "ms office", "office 365", "microsoft 365"],
        &["org.libreoffice.LibreOffice", "org.onlyoffice.desktopeditors"],
    ),
    program("Word", &["microsoft word", "ms word"], &["org.libreoffice.LibreOffice", "org.onlyoffice.desktopeditors"]),
    program(
        "Excel",
        &["excel", "microsoft excel", "ms excel"],
        &["org.libreoffice.LibreOffice", "org.onlyoffice.desktopeditors", "org.gnumeric.Gnumeric"],
    ),
    program(
        "PowerPoint",
        &["powerpoint", "microsoft powerpoint"],
        &["org.libreoffice.LibreOffice", "org.onlyoffice.desktopeditors"],
    ),
    program("Outlook", &["outlook", "microsoft outlook"], &["org.mozilla.Thunderbird", "org.gnome.Evolution"]),
    program(
        "OneNote",
        &["onenote", "microsoft onenote"],
        &["net.cozic.joplin_desktop", "com.github.xournalpp.xournalpp", "md.obsidian.Obsidian"],
    ),
    program("Evernote", &["evernote"], &["net.cozic.joplin_desktop", "md.obsidian.Obsidian"]),
    program("Visio", &["visio", "microsoft visio"], &["com.jgraph.drawio.desktop", "org.gnome.Dia"]),
    program("Notepad++", &["notepad++"], &["org.kde.kate", "com.github.dail8859.NotepadNext"]),
    program(
        "Paint",
        &["microsoft paint", "ms paint", "mspaint", "paint.net"],
        &["com.github.PintaProject.Pinta", "org.kde.kolourpaint", "com.github.maoschanz.drawing"],
    ),
    program("iTunes", &["itunes"], &["org.strawberrymusicplayer.strawberry", "org.gnome.Rhythmbox3", "org.kde.elisa"]),
    program("GarageBand", &["garageband"], &["io.lmms.LMMS", "org.ardour.Ardour"]),
    program("Logic Pro", &["logic pro"], &["org.ardour.Ardour", "com.bitwig.BitwigStudio"]),
    program("Ableton Live", &["ableton", "ableton live"], &["com.bitwig.BitwigStudio", "io.lmms.LMMS"]),
    program("FL Studio", &["fl studio"], &["io.lmms.LMMS", "com.bitwig.BitwigStudio"]),
    program("Sibelius", &["sibelius"], &["org.musescore.MuseScore"]),
    program("AutoCAD", &["autocad"], &["org.librecad.librecad", "org.freecad.FreeCAD"]),
    program("SolidWorks", &["solidworks"], &["org.freecad.FreeCAD"]),
    program("SketchUp", &["sketchup"], &["org.freecad.FreeCAD", "org.blender.Blender"]),
    program("Maya", &["autodesk maya"], &["org.blender.Blender"]),
    program("3ds Max", &["3ds max"], &["org.blender.Blender"]),
    program("Cinema 4D", &["cinema 4d"], &["org.blender.Blender"]),
    program("WinRAR", &["winrar"], &["io.github.peazip.PeaZip", "org.gnome.FileRoller"]),
    program("uTorrent", &["utorrent"], &["org.qbittorrent.qBittorrent", "com.transmissionbt.Transmission"]),
    program("Camtasia", &["camtasia"], &["com.obsproject.Studio", "org.kde.kdenlive"]),
    program("Quicken", &["quicken"], &["org.gnucash.GnuCash", "org.kde.kmymoney"]),
    program(
        "Epic Games Launcher",
        &["epic games", "epic games launcher", "epic games store"],
        &["com.heroicgameslauncher.hgl", "net.lutris.Lutris"],
    ),
];

/// The ones most people who come from Windows or a Mac ask about.
const OFTEN: [&str; 4] = ["Photoshop", "Microsoft Office", "Outlook", "Premiere Pro"];

pub fn often() -> impl Iterator<Item = &'static Program> {
    OFTEN.iter().filter_map(|name| PROGRAMS.iter().find(|p| p.name == *name))
}

/// From this many typed letters on, the start of a program's name is enough: "photos" is still an everyday word.
const START: usize = 7;

/// The program `query` names. The caller looks first for an app with that very name.
pub fn program_for(query: &str) -> Option<&'static Program> {
    let query = query.split_whitespace().collect::<Vec<_>>().join(" ").to_lowercase();
    let find = |fits: &dyn Fn(&str) -> bool| PROGRAMS.iter().find(|p| p.typed.iter().any(|t| fits(t)));
    find(&|typed| typed == query)
        .or_else(|| (query.chars().count() >= START).then(|| find(&|typed| typed.starts_with(&query))).flatten())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::catalogue::valid_id;

    #[test]
    fn a_program_is_known_by_its_names_and_their_start() {
        let name = |q: &str| program_for(q).map(|p| p.name);
        assert_eq!(name("Photoshop"), Some("Photoshop"));
        assert_eq!(name(" adobe  photoshop "), Some("Photoshop"));
        assert_eq!(name("photosh"), Some("Photoshop"));
        assert_eq!(name("photos"), None, "an everyday word names no program");
        assert_eq!(name("adobe acro"), Some("Acrobat"));
        assert_eq!(name("word"), None);
        assert_eq!(name(""), None);
    }

    #[test]
    fn the_table_is_sound() {
        assert_eq!(often().count(), OFTEN.len());
        for p in PROGRAMS {
            assert!(!p.typed.is_empty() && !p.apps.is_empty(), "{}", p.name);
            assert!(p.typed.iter().all(|t| *t == t.to_lowercase()), "{}", p.name);
            assert!(p.apps.iter().all(|a| valid_id(a)), "{}", p.name);
        }
        let mut typed: Vec<_> = PROGRAMS.iter().flat_map(|p| p.typed).collect();
        let all = typed.len();
        typed.sort();
        typed.dedup();
        assert_eq!(typed.len(), all, "one program per name");
    }
}
