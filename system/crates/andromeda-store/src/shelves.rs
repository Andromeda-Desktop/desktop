//! How the store lays out its apps: seven places, and the jobs people come for with the apps that do them.

use std::cmp::Reverse;
use std::collections::HashSet;

use crate::catalogue::{App, Catalogue};

pub const PLACES: [&str; 7] = ["create", "work", "talk", "play", "learn", "build", "tools"];

/// The one place an app stands in, by its freedesktop categories.
pub fn place(app: &App) -> &'static str {
    let has = |names: &[&str]| app.categories.iter().any(|c| names.contains(&c.as_str()));
    if has(&["Game"]) {
        "play"
    } else if has(&[
        "InstantMessaging",
        "Chat",
        "Email",
        "VideoConference",
        "Telephony",
        "IRCClient",
        "ContactManagement",
    ]) {
        "talk"
    } else if has(&["Graphics", "AudioVideoEditing", "Sequencer", "Recorder", "Midi", "Mixer", "Publishing"]) {
        "create"
    } else if has(&["Development", "IDE"]) {
        "build"
    } else if has(&["Education", "Science"]) {
        "learn"
    } else if has(&["Office"]) {
        "work"
    } else {
        "tools"
    }
}

/// A job people come to the store for. Its name on screen belongs to the window, which has the translations.
pub struct Task {
    pub id: &'static str,
    pub place: &'static str,
    /// The first ones Flathub has are the choice; the rest stand in for one that left.
    pub apps: &'static [&'static str],
}

const fn task(id: &'static str, place: &'static str, apps: &'static [&'static str]) -> Task {
    Task { id, place, apps }
}

/// How many apps a comparison holds.
pub const COMPARED: usize = 3;

pub const TASKS: &[Task] = &[
    task(
        "edit-photos",
        "create",
        &["org.gimp.GIMP", "org.darktable.Darktable", "org.kde.digikam", "com.rawtherapee.RawTherapee"],
    ),
    task(
        "draw-and-paint",
        "create",
        &["org.kde.krita", "org.mypaint.MyPaint", "org.inkscape.Inkscape", "com.github.PintaProject.Pinta"],
    ),
    task(
        "cut-a-video",
        "create",
        &["org.kde.kdenlive", "org.shotcut.Shotcut", "org.openshot.OpenShot", "org.pitivi.Pitivi"],
    ),
    task(
        "make-music",
        "create",
        &["io.lmms.LMMS", "org.musescore.MuseScore", "org.hydrogenmusic.Hydrogen", "org.ardour.Ardour"],
    ),
    task("build-in-3d", "create", &["org.blender.Blender", "org.freecad.FreeCAD", "io.github.guillaumechereau.Goxel"]),
    task(
        "record-sound",
        "create",
        &["org.audacityteam.Audacity", "org.gnome.SoundRecorder", "org.tenacityaudio.Tenacity"],
    ),
    task("lay-out-a-page", "create", &["net.scribus.Scribus", "org.libreoffice.LibreOffice", "org.inkscape.Inkscape"]),
    task(
        "record-the-screen",
        "create",
        &["com.obsproject.Studio", "io.github.seadve.Kooha", "com.dec05eba.gpu_screen_recorder"],
    ),
    task(
        "write-a-document",
        "work",
        &["org.libreoffice.LibreOffice", "org.onlyoffice.desktopeditors", "org.gottcode.FocusWriter"],
    ),
    task(
        "sign-a-pdf",
        "work",
        &["com.github.xournalpp.xournalpp", "org.kde.okular", "com.github.jeromerobert.pdfarranger"],
    ),
    task(
        "take-notes",
        "work",
        &["md.obsidian.Obsidian", "net.cozic.joplin_desktop", "com.logseq.Logseq", "org.gnome.Notes"],
    ),
    task(
        "plan-your-day",
        "work",
        &["io.github.alainm23.planify", "io.github.mrvladus.List", "com.super_productivity.SuperProductivity"],
    ),
    task(
        "keep-track-of-money",
        "work",
        &["org.gnucash.GnuCash", "org.kde.kmymoney", "fr.free.Homebank", "org.nickvision.money"],
    ),
    task("draw-a-diagram", "work", &["com.jgraph.drawio.desktop", "org.gnome.Dia", "org.inkscape.Inkscape"]),
    task("chat-with-friends", "talk", &["org.telegram.desktop", "org.signal.Signal", "com.discordapp.Discord"]),
    task("write-mail", "talk", &["org.mozilla.Thunderbird", "org.gnome.Evolution", "org.gnome.Geary"]),
    task("join-a-video-call", "talk", &["us.zoom.Zoom", "org.jitsi.jitsi-meet", "org.linphone.Linphone"]),
    task("chat-in-groups", "talk", &["im.riot.Riot", "org.gnome.Fractal", "org.kde.neochat"]),
    task(
        "play-a-quick-game",
        "play",
        &["net.supertuxkart.SuperTuxKart", "org.gnome.Mines", "org.gnome.Chess", "org.gnome.Sudoku"],
    ),
    task(
        "play-pc-games",
        "play",
        &["com.valvesoftware.Steam", "com.heroicgameslauncher.hgl", "net.lutris.Lutris", "com.usebottles.bottles"],
    ),
    task(
        "play-old-consoles",
        "play",
        &["org.libretro.RetroArch", "org.DolphinEmu.dolphin-emu", "org.ppsspp.PPSSPP", "org.duckstation.DuckStation"],
    ),
    task(
        "build-a-world",
        "play",
        &["org.luanti.luanti", "org.prismlauncher.PrismLauncher", "net.wz2100.wz2100", "org.freeciv.Freeciv"],
    ),
    task("learn-by-heart", "learn", &["net.ankiweb.Anki", "org.kde.parley", "org.kde.kwordquiz"]),
    task("look-at-the-stars", "learn", &["org.stellarium.Stellarium", "org.kde.kstars", "space.celestia.Celestia"]),
    task("do-maths", "learn", &["org.geogebra.GeoGebra", "io.github.Qalculate", "org.kde.cantor"]),
    task("type-faster", "learn", &["dev.bragefuglseth.Keypunch", "org.kde.ktouch", "org.tuxfamily.klavaro"]),
    task("teach-children", "learn", &["org.kde.gcompris", "org.tuxpaint.Tuxpaint", "org.kde.kanagram"]),
    task("read-wikipedia-offline", "learn", &["org.kiwix.desktop", "com.github.hugolabe.Wike"]),
    task("write-code", "build", &["com.vscodium.codium", "org.gnome.Builder", "dev.zed.Zed", "com.visualstudio.code"]),
    task(
        "keep-versions",
        "build",
        &["com.github.Murmele.Gittyup", "io.github.shiftey.Desktop", "com.axosoft.GitKraken"],
    ),
    task("test-an-api", "build", &["com.usebruno.Bruno", "rest.insomnia.Insomnia", "com.getpostman.Postman"]),
    task(
        "look-into-a-database",
        "build",
        &["io.dbeaver.DBeaverCommunity", "org.sqlitebrowser.sqlitebrowser", "io.beekeeperstudio.Studio"],
    ),
    task("make-a-game", "build", &["org.godotengine.Godot", "org.blender.Blender", "org.mapeditor.Tiled"]),
    task("run-another-system", "build", &["org.gnome.Boxes", "org.virt_manager.virt-manager"]),
    task("browse-the-web", "tools", &["org.mozilla.firefox", "com.brave.Browser", "org.chromium.Chromium"]),
    task("watch-a-film", "tools", &["org.videolan.VLC", "io.mpv.Mpv", "com.github.rafostar.Clapper"]),
    task(
        "listen-to-music",
        "tools",
        &["org.strawberrymusicplayer.strawberry", "org.gnome.Rhythmbox3", "org.kde.elisa", "com.spotify.Client"],
    ),
    task("read-a-book", "tools", &["com.github.johnfactotum.Foliate", "com.calibre_ebook.calibre", "org.kde.okular"]),
    task("keep-passwords", "tools", &["org.keepassxc.KeePassXC", "com.bitwarden.desktop", "org.gnome.World.Secrets"]),
    task("back-up-files", "tools", &["org.gnome.DejaDup", "com.borgbase.Vorta", "io.github.peazip.PeaZip"]),
    task(
        "send-files-nearby",
        "tools",
        &["org.localsend.localsend_app", "app.drey.Warp", "com.github.ADBeveridge.Raider"],
    ),
    task("convert-a-video", "tools", &["fr.handbrake.ghb", "org.kde.kdenlive", "io.gitlab.adhami3310.Footage"]),
];

/// Apps to install in one go. The names belong to the window.
pub struct Set {
    pub id: &'static str,
    /// The first ones Flathub has are the set; the rest stand in for one that left.
    apps: &'static [&'static str],
}

/// How many apps a set holds.
pub const IN_SET: usize = 12;

pub const SETS: &[Set] = &[
    Set {
        id: "student",
        apps: &[
            "org.libreoffice.LibreOffice",
            "net.ankiweb.Anki",
            "org.geogebra.GeoGebra",
            "com.github.johnfactotum.Foliate",
            "org.stellarium.Stellarium",
            "com.github.xournalpp.xournalpp",
            "com.github.hugolabe.Wike",
            "app.drey.Dialect",
            "org.kde.okular",
            "org.kde.ktouch",
            "io.github.Qalculate",
            "org.zotero.Zotero",
            "net.cozic.joplin_desktop",
            "org.kiwix.desktop",
        ],
    },
    Set {
        id: "creator",
        apps: &[
            "org.kde.krita",
            "org.gimp.GIMP",
            "org.inkscape.Inkscape",
            "org.blender.Blender",
            "org.kde.kdenlive",
            "com.obsproject.Studio",
            "org.audacityteam.Audacity",
            "org.darktable.Darktable",
            "net.scribus.Scribus",
            "io.lmms.LMMS",
            "org.musescore.MuseScore",
            "org.fontforge.FontForge",
            "org.kde.digikam",
            "org.mypaint.MyPaint",
        ],
    },
    Set {
        id: "developer",
        apps: &[
            "com.vscodium.codium",
            "org.gnome.Builder",
            "org.geany.Geany",
            "io.qt.QtCreator",
            "org.gnome.gitg",
            "org.gnome.meld",
            "org.gnome.Boxes",
            "org.zealdocs.Zeal",
            "cc.arduino.IDE2",
            "io.dbeaver.DBeaverCommunity",
            "com.usebruno.Bruno",
            "org.remmina.Remmina",
            "org.sqlitebrowser.sqlitebrowser",
            "org.godotengine.Godot",
        ],
    },
    Set {
        id: "home",
        apps: &[
            "org.mozilla.firefox",
            "org.mozilla.Thunderbird",
            "org.videolan.VLC",
            "org.strawberrymusicplayer.strawberry",
            "org.keepassxc.KeePassXC",
            "fr.free.Homebank",
            "com.calibre_ebook.calibre",
            "org.localsend.localsend_app",
            "net.supertuxkart.SuperTuxKart",
            "org.luanti.luanti",
            "org.gnome.Chess",
            "org.gnome.Sudoku",
            "org.gnome.Mines",
            "org.telegram.desktop",
        ],
    },
];

/// The apps of a set that Flathub has, at most `IN_SET`.
pub fn members<'a>(set: &Set, catalogue: &'a Catalogue) -> Vec<&'a App> {
    set.apps.iter().filter_map(|id| catalogue.get(id)).take(IN_SET).collect()
}

/// The apps of a task that Flathub has, at most `COMPARED`. One alone is no choice, so then it has none.
pub fn compared<'a>(task: &Task, catalogue: &'a Catalogue) -> Vec<&'a App> {
    let apps: Vec<&App> = task.apps.iter().filter_map(|id| catalogue.get(id)).take(COMPARED).collect();
    if apps.len() < 2 { Vec::new() } else { apps }
}

/// The apps of a place, or of every place for "". `order` "new": the latest release first. "kept": the makers
/// themselves publish it, then the latest release. "name": by name. `now` hides a release dated in the future.
pub fn browse<'a>(catalogue: &'a Catalogue, wanted: &str, order: &str, now: i64) -> Vec<&'a App> {
    let mut apps: Vec<&App> = catalogue.apps.iter().filter(|a| wanted.is_empty() || place(a) == wanted).collect();
    let released = |a: &App| if a.released > now { 0 } else { a.released };
    match order {
        "new" => apps.sort_by_key(|a| Reverse(released(a))),
        "kept" => apps.sort_by_key(|a| Reverse((a.verified, released(a)))),
        _ => apps.sort_by_cached_key(|a| a.name.to_lowercase()),
    }
    apps
}

/// Categories that nearly every app of a place has; two apps with only these in common have nothing in common.
const BROAD: [&str; 11] = [
    "AudioVideo",
    "Development",
    "Education",
    "Game",
    "Graphics",
    "Network",
    "Office",
    "Science",
    "System",
    "Utility",
    "Qt",
];

/// The apps that go with the ones in `ids`: closest first, none of `ids` or `known` among them.
pub fn similar<'a>(catalogue: &'a Catalogue, ids: &[String], known: &HashSet<String>, limit: usize) -> Vec<&'a App> {
    let mine: Vec<&App> = ids.iter().filter_map(|id| catalogue.get(id)).collect();
    let toolkits = ["Qt", "KDE", "GTK", "GNOME"];
    let closeness = |app: &App| -> usize {
        mine.iter()
            .map(|other| {
                let narrow = |c: &&String| !BROAD.contains(&c.as_str()) && !toolkits.contains(&c.as_str());
                let shared = app.categories.iter().filter(narrow).filter(|c| other.categories.contains(c)).count();
                let words = app.keywords.iter().filter(|k| other.keywords.contains(k)).count().min(4);
                3 * shared + words
            })
            .max()
            .unwrap_or(0)
    };
    let mut found: Vec<(usize, &App)> = catalogue
        .apps
        .iter()
        .filter(|a| !ids.contains(&a.id) && !known.contains(&a.id))
        .map(|a| (closeness(a), a))
        .filter(|(score, _)| *score >= 3)
        .collect();
    found.sort_by_key(|(score, a)| Reverse((*score, a.verified, a.released)));
    found.into_iter().take(limit).map(|(_, a)| a).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::catalogue::valid_id;

    fn app(id: &str, categories: &[&str], verified: bool, released: i64) -> App {
        App {
            id: id.to_owned(),
            name: id.rsplit('.').next().unwrap_or("").to_owned(),
            categories: categories.iter().map(ToString::to_string).collect(),
            verified,
            released,
            ..App::default()
        }
    }

    fn catalogue() -> Catalogue {
        let apps = vec![
            app("org.gimp.GIMP", &["Graphics", "2DGraphics", "RasterGraphics"], true, 50),
            app("org.kde.krita", &["Qt", "KDE", "Graphics", "2DGraphics", "RasterGraphics"], true, 90),
            app("org.x.Vector", &["Graphics", "VectorGraphics"], false, 80),
            app("org.x.Future", &["Graphics"], false, 5000),
            app("org.x.Chat", &["Network", "InstantMessaging"], false, 10),
            app("org.x.Race", &["Game", "Education"], false, 20),
        ];
        Catalogue::of(apps)
    }

    fn ids<'a>(apps: &[&'a App]) -> Vec<&'a str> {
        apps.iter().map(|a| a.id.as_str()).collect()
    }

    #[test]
    fn every_app_stands_in_one_place() {
        let at = |categories: &[&str]| place(&app("a.b", categories, false, 0));
        assert_eq!(at(&["Game", "Education"]), "play");
        assert_eq!(at(&["Network", "Email", "Office"]), "talk");
        assert_eq!(at(&["AudioVideo", "Audio", "Player"]), "tools", "a player plays, it does not make");
        assert_eq!(at(&["AudioVideo", "Sequencer"]), "create");
        assert_eq!(at(&["Office"]), "work");
        assert_eq!(at(&[]), "tools");
        assert!(TASKS.iter().all(|t| PLACES.contains(&t.place)));
    }

    #[test]
    fn a_place_opens_in_the_order_asked_for() {
        let catalogue = catalogue();
        let order = |by: &str| ids(&browse(&catalogue, "create", by, 100));
        assert_eq!(order("new"), ["org.kde.krita", "org.x.Vector", "org.gimp.GIMP", "org.x.Future"]);
        assert_eq!(order("kept"), ["org.kde.krita", "org.gimp.GIMP", "org.x.Vector", "org.x.Future"]);
        assert_eq!(order("name"), ["org.x.Future", "org.gimp.GIMP", "org.kde.krita", "org.x.Vector"]);
        assert_eq!(browse(&catalogue, "", "name", 100).len(), 6);
    }

    #[test]
    fn a_task_compares_what_flathub_has() {
        let catalogue = catalogue();
        let task = |id: &str| TASKS.iter().find(|t| t.id == id).unwrap();
        assert!(compared(task("edit-photos"), &catalogue).is_empty(), "GIMP alone is no choice");
        let three = Task { id: "t", place: "create", apps: &["org.gimp.GIMP", "org.gone.App", "org.kde.krita"] };
        assert_eq!(ids(&compared(&three, &catalogue)), ["org.gimp.GIMP", "org.kde.krita"]);
    }

    #[test]
    fn similar_apps_share_more_than_a_toolkit() {
        let catalogue = catalogue();
        let like = |known: &[&str]| {
            let known = known.iter().map(ToString::to_string).collect();
            ids(&similar(&catalogue, &["org.gimp.GIMP".to_owned()], &known, 5))
        };
        assert_eq!(like(&[]), ["org.kde.krita"]);
        assert!(like(&["org.kde.krita"]).is_empty(), "it is installed already");
        assert!(similar(&catalogue, &[], &HashSet::new(), 5).is_empty());
    }

    #[test]
    fn the_tasks_are_sound() {
        for t in TASKS {
            assert!(t.apps.len() >= 2 && t.apps.iter().all(|a| valid_id(a)), "{}", t.id);
        }
        for set in SETS {
            let apps: HashSet<&str> = set.apps.iter().copied().collect();
            assert!(apps.len() == set.apps.len() && apps.len() > IN_SET, "{}: one app twice, or none to spare", set.id);
            assert!(apps.iter().all(|a| valid_id(a)), "{}", set.id);
        }
        let names: HashSet<&str> = TASKS.iter().map(|t| t.id).collect();
        assert_eq!(names.len(), TASKS.len());
        for place in PLACES {
            assert!(TASKS.iter().filter(|t| t.place == place).count() >= 4, "{place}: one row of tasks");
        }
    }
}
