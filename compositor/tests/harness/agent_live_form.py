"""A window an agent works in: it logs what it hears. Arguments: log file, GTK version, title."""

import sys

import gi

path, version, title = sys.argv[1:]
four = version == "4.0"
gi.require_version("Gtk", version)
from gi.repository import GLib, Gtk

log = open(path, "a", buffering=1)


def say(*words):
    print(*words, file=log)


Gtk.init() if four else Gtk.init([])
for motion in ("gtk-cursor-blink", "gtk-enable-animations"):
    Gtk.Settings.get_default().set_property(motion, False)
window = Gtk.Window(title=title, decorated=False, default_width=560, default_height=400)
fixed = Gtk.Fixed()
(window.set_child if four else window.add)(fixed)
places = {}


def put(name, widget, x, y, width, height):
    widget.set_size_request(width, height)
    fixed.put(widget, x, y)
    places[name] = (x + width // 2, y + height // 2)


entry = Gtk.Entry()
entry.connect("changed", lambda e: say("entry", e.get_text()))
put("entry", entry, 20, 20, 200, 40)
button = Gtk.Button(label="Save")
button.connect("clicked", lambda _: say("saved"))
put("button", button, 240, 20, 80, 40)
menu = Gtk.MenuButton(label="Menu")
if four:
    item = Gtk.Button(label="Item")
    item.connect("clicked", lambda _: say("item"))
    menu.set_popover(Gtk.Popover(child=item))
else:
    popup = Gtk.Menu()
    item = Gtk.MenuItem(label="Item")
    item.connect("activate", lambda _: say("item"))
    popup.append(item)
    popup.show_all()
    menu.set_popup(popup)
put("menu", menu, 340, 20, 90, 40)
slider = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
slider.set_draw_value(False)
slider.connect("value-changed", lambda s: say("slider", int(s.get_value())))
put("slider", slider, 20, 80, 200, 40)
places["slider-start"] = (32, 100)
rows = Gtk.Label(label="\n".join(map(str, range(200))))
scroller = Gtk.ScrolledWindow(child=rows)
scroller.get_vadjustment().connect("value-changed", lambda a: say("scrolled", int(a.get_value())))
put("scroller", scroller, 20, 140, 200, 200)
opener = Gtk.Button(label="Ask")
dialogs = []


def ask(_):
    dialog = Gtk.Window(title=f"{title}-question", modal=True, transient_for=window, default_width=200, default_height=100)
    answer = Gtk.Button(label="Yes")
    answer.connect("clicked", lambda _: (say("yes"), dialog.destroy()))
    (dialog.set_child if four else dialog.add)(answer)
    dialogs.append(dialog)
    dialog.present() if four else dialog.show_all()


opener.connect("clicked", ask)
put("opener", opener, 240, 80, 80, 40)
window.present() if four else window.show_all()


def tell():
    for name, (x, y) in places.items():
        say("at", name, x, y)
    say("ready")


GLib.timeout_add(500, tell)
GLib.MainLoop().run()
