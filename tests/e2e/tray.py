"""tray.py: a tray for tests. Prints a line with what each item shows, and passes on clicks read from its input."""

import json
import sys

from gi.repository import Gio, GLib

WATCHER = "org.kde.StatusNotifierWatcher"
ITEM = "org.kde.StatusNotifierItem"
MENU = "com.canonical.dbusmenu"
XML = f"""<node><interface name="{WATCHER}">
<method name="RegisterStatusNotifierItem"><arg type="s" direction="in"/></method>
<property name="IsStatusNotifierHostRegistered" type="b" access="read"/>
</interface></node>"""

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
items = []


def say(**what):
    print(json.dumps(what), flush=True)


def call(path, interface, method, args, done=None):
    bus.call(items[-1], path, interface, method, args, None, 0, 2000, None, done)


def shown(_, result):
    values = bus.call_finish(result).unpack()[0]
    ((width, height, pixels),) = values["IconPixmap"]
    bus.watch_name = Gio.bus_watch_name_on_connection(bus, items[-1], 0, None, lambda *_: say(gone=True))
    say(title=values["Title"], width=width, height=height, pixels=bytes(pixels).hex())


def called(_, sender, __, ___, ____, args, invocation):
    items.append(sender)
    invocation.return_value(None)
    call("/StatusNotifierItem", "org.freedesktop.DBus.Properties", "GetAll", GLib.Variant("(s)", (ITEM,)), shown)


def layout(_, result):
    _, (_, _, children) = bus.call_finish(result).unpack()
    say(menu={props["label"]: number for number, props, _ in children})


def command(stream, _):
    words = stream.readline().split()
    if not words:
        return False
    if words[0] == "click":
        call("/StatusNotifierItem", ITEM, "Activate", GLib.Variant("(ii)", (0, 0)))
    elif words[0] == "menu":
        call("/MenuBar", MENU, "GetLayout", GLib.Variant("(iias)", (0, -1, [])), layout)
    else:
        choice = GLib.Variant("(isvu)", (int(words[1]), "clicked", GLib.Variant("i", 0), 0))
        call("/MenuBar", MENU, "Event", choice)
    return True


interface = Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0]
bus.register_object("/StatusNotifierWatcher", interface, called, lambda *_: GLib.Variant("b", True), None)
Gio.bus_own_name_on_connection(bus, WATCHER, 0, lambda *_: say(ready=True), None)
GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, command)
GLib.MainLoop().run()
