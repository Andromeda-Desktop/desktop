#!/usr/bin/env python3
"""Owns org.freedesktop.NetworkManager on the bus in DBUS_SYSTEM_BUS_ADDRESS with one AP-capable Wi-Fi device, and
appends each activation call and each secret agent registration ("Agent <sender>") to argv[1]. org.test.MockNM.AskSecrets
makes NM call the agent's GetSecrets (no interaction) and returns the agent's error name, or "ok". AskVpn(right) asks
the agent for a VPN's password like NetworkManager does while it connects, again with hints after each wrong one, and
returns what was typed, or the agent's error name."""
import os
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NM = "org.freedesktop.NetworkManager"
BASE = "/org/freedesktop/NetworkManager"
PROPS = "org.freedesktop.DBus.Properties"


class Object(dbus.service.Object):
    def __init__(self, bus, path, props):
        super().__init__(bus, path)
        self.props = props

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return self.props[interface][name]

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        return self.props.get(interface, {})

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass


class Profile(Object):
    def __init__(self, bus, path, settings):
        super().__init__(bus, path, {})
        self.settings = settings

    @dbus.service.method(NM + ".Settings.Connection", out_signature="a{sa{sv}}")
    def GetSettings(self):
        return self.settings


class Manager(Object):
    def __init__(self, bus, log):
        super().__init__(bus, BASE, {NM: {"ActiveConnections": dbus.Array([], signature="o")}})
        # MOCK_NM_PRIMARY=<connection type>: report a connected-global primary connection of that type.
        if primary := os.environ.get("MOCK_NM_PRIMARY"):
            self.props[NM].update({"State": dbus.UInt32(70), "PrimaryConnectionType": primary, "WirelessEnabled": True})
        self.bus, self.log, self.profiles, self.actives, self.activations = bus, log, [], [], 0
        Object(bus, BASE + "/Devices/1", {
            NM + ".Device": {"DeviceType": dbus.UInt32(2)},
            NM + ".Device.Wireless": {"WirelessCapabilities": dbus.UInt32(0x40 | 0x10)},
        })
        settings = self

        class Settings(Object):
            @dbus.service.method(NM + ".Settings", out_signature="ao")
            def ListConnections(self):
                return dbus.Array([p for p, _ in settings.profiles], signature="o")

        Settings(bus, BASE + "/Settings", {})

        class AgentManager(Object):
            @dbus.service.method(NM + ".AgentManager", in_signature="su", sender_keyword="sender")
            def RegisterWithCapabilities(self, identifier, capabilities, sender=None):
                settings.agent = sender
                settings.record(f"Agent {sender}")

        self.agent = None
        AgentManager(bus, BASE + "/AgentManager", {})

    @dbus.service.method("org.test.MockNM", in_signature="a{sv}")
    def SetRoot(self, values):
        """Changes NetworkManager root properties (State, Connectivity, WirelessEnabled, ...) and announces them."""
        self.props[NM].update(values)
        self.PropertiesChanged(NM, values, [])

    @dbus.service.method("org.test.MockNM", out_signature="s")
    def AskSecrets(self):
        try:
            self.bus.call_blocking(self.agent, BASE + "/SecretAgent", NM + ".SecretAgent", "GetSecrets", "a{sa{sv}}osasu",
                                   ({"connection": {"id": "wifi"}}, BASE + "/Settings/1", "802-11-wireless-security", [], 0))
            return "ok"
        except dbus.exceptions.DBusException as e:
            return e.get_dbus_name()

    @dbus.service.method("org.test.MockNM", in_signature="s", out_signature="as", async_callbacks=("done", "failed"))
    def AskVpn(self, right, done, failed):
        connection = {"connection": {"id": "Office VPN", "type": "vpn"},
                      "vpn": {"data": dbus.Dictionary({"connection-type": "password", "username": "me"}, signature="ss")}}
        typed = []

        def ask(hints):
            self.bus.call_async(self.agent, BASE + "/SecretAgent", NM + ".SecretAgent", "GetSecrets", "a{sa{sv}}osasu",
                                (connection, BASE + "/Settings/9", "vpn", dbus.Array(hints, signature="s"), 5), answered,
                                lambda e: done(typed + [e.get_dbus_name()]), timeout=60)

        def answered(secrets):
            typed.append(str(secrets["vpn"]["secrets"]["password"]))
            done(typed) if typed[-1] == right else ask(["password", "x-vpn-message:A password is required."])

        ask([])

    def record(self, line):
        with open(self.log, "a") as out:
            out.write(line + "\n")

    def activate(self, profile):
        self.activations += 1
        path = f"{BASE}/ActiveConnection/{self.activations}"
        self.actives.append(Object(self.bus, path, {NM + ".Connection.Active": {"Connection": dbus.ObjectPath(profile), "Type": "802-11-wireless", "State": dbus.UInt32(2)}}))
        self.props[NM]["ActiveConnections"] = dbus.Array([a.__dbus_object_path__ for a in self.actives], signature="o")
        self.PropertiesChanged(NM, {"ActiveConnections": self.props[NM]["ActiveConnections"]}, [])
        return dbus.ObjectPath(path)

    @dbus.service.method(NM, out_signature="ao")
    def GetDevices(self):
        return [dbus.ObjectPath(BASE + "/Devices/1")]

    @dbus.service.method(NM, in_signature="a{sa{sv}}oo", out_signature="oo")
    def AddAndActivateConnection(self, settings, device, specific):
        wireless, ipv4 = settings["802-11-wireless"], settings["ipv4"]
        psk = settings["802-11-wireless-security"]["psk"]
        self.record(f"Add mode={wireless['mode']} ipv4={ipv4['method']} psk_len={len(psk)} device={device}")
        path = f"{BASE}/Settings/{len(self.profiles) + 1}"
        self.profiles.append((dbus.ObjectPath(path), Profile(self.bus, path, settings)))
        return dbus.ObjectPath(path), self.activate(path)

    @dbus.service.method(NM, in_signature="ooo", out_signature="o")
    def ActivateConnection(self, profile, device, specific):
        self.record(f"Activate {profile}")
        return self.activate(profile)

    @dbus.service.method(NM, in_signature="o")
    def DeactivateConnection(self, active):
        self.record(f"Deactivate {active}")
        self.actives = [a for a in self.actives if a.__dbus_object_path__ != active]
        self.props[NM]["ActiveConnections"] = dbus.Array([a.__dbus_object_path__ for a in self.actives], signature="o")
        self.PropertiesChanged(NM, {"ActiveConnections": self.props[NM]["ActiveConnections"]}, [])


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName(NM, bus)
manager = Manager(bus, sys.argv[1])
print("ready", flush=True)
GLib.MainLoop().run()
