#!/usr/bin/env python3
# A GTK 4 window for drag and drop tests: the left half drags <file> out as a file list (text/uri-list), the right
# half takes file drops and prints "dropped <uri>" per file. While a file is dragged out it prints "action <n>": what the
# place under the pointer does with it, 0 when it takes nothing. Usage: dnd_app.py <title> <file>.
# $DND_APP_ID names the app of the window.
import os
import sys

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, Gio, GLib, GObject, Gtk  # noqa: E402


def on_activate(app):
    window = Gtk.ApplicationWindow(application=app, title=sys.argv[1], default_width=480, default_height=240)
    box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, homogeneous=True)
    source = Gtk.Label(label="drag me")
    target = Gtk.Label(label="drop here")
    box.append(source)
    box.append(target)
    window.set_child(box)

    drag = Gtk.DragSource(actions=Gdk.DragAction.COPY)
    if "--web-source" in sys.argv:
        # Like a browser dragging text: the URI identifies a web page, not a local file.
        provider = Gdk.ContentProvider.new_union([
            Gdk.ContentProvider.new_for_bytes("text/uri-list", GLib.Bytes.new(b"https://example.com/\r\n")),
            Gdk.ContentProvider.new_for_bytes("text/plain", GLib.Bytes.new(b"selected browser text")),
        ])
    else:
        files = Gdk.FileList.new_from_list([Gio.File.new_for_path(sys.argv[2])])
        provider = Gdk.ContentProvider.new_for_value(GObject.Value(Gdk.FileList, files))
    drag.connect("prepare", lambda *_: provider)

    def tell_action(dragged, _property=None):
        print(f"action {int(dragged.get_selected_action())}", flush=True)

    drag.connect("drag-begin", lambda _s, dragged: dragged.connect("notify::selected-action", tell_action))
    drag.connect("drag-end", lambda _s, _d, deleted: print(f"drag ended deleted={deleted}", flush=True))
    source.add_controller(drag)
    if "--clipboard-source" in sys.argv:
        click = Gtk.GestureClick()
        click.set_button(1)

        def copy_file(_gesture, _n_press, _x, _y):
            uri = Gio.File.new_for_path(sys.argv[2]).get_uri() + "\r\n"
            value = Gdk.ContentProvider.new_for_bytes("text/uri-list", GLib.Bytes.new(uri.encode()))
            source.get_clipboard().set_content(value)
            print("clipboard ready", flush=True)

        click.connect("released", copy_file)
        source.add_controller(click)

    drop = Gtk.DropTarget.new(Gdk.FileList, Gdk.DragAction.COPY | Gdk.DragAction.MOVE)

    def on_drop(_target, value, _x, _y):
        for file in value.get_files():
            print(f"dropped {file.get_uri()}", flush=True)
        return True

    drop.connect("drop", on_drop)
    target.add_controller(drop)
    window.present()
    print("ready", flush=True)


app_id = os.environ.get("DND_APP_ID", "dev.andromeda.DndTest")
if "DND_APP_ID" in os.environ:
    GLib.set_prgname(app_id)
app = Gtk.Application(application_id=app_id, flags=Gio.ApplicationFlags.NON_UNIQUE)
app.connect("activate", on_activate)
app.run([])
