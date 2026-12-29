#!/usr/bin/env python3
"""A fake NetworkManager, just big enough for wmnm-manager's tests."""
import itertools
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NM = "org.freedesktop.NetworkManager"
NM_PATH = "/org/freedesktop/NetworkManager"
DEVICE = NM + ".Device"
WIRELESS = DEVICE + ".Wireless"
AP = NM + ".AccessPoint"
ACTIVE = NM + ".Connection.Active"
CONN = NM + ".Settings.Connection"
PROPS = "org.freedesktop.DBus.Properties"

PASSWORDS = {"Home": "correct horse", "Café ☕ Lounge with a long name": "espresso123"}

objects = {}
log = []
counter = itertools.count(1)


def paths(items):
    return dbus.Array([dbus.ObjectPath(p) for p in items], signature="o")


class Object(dbus.service.Object):
    def __init__(self, bus, path, interfaces):
        super().__init__(bus, path)
        self.path = path
        self.interfaces = interfaces
        objects[path] = self

    def update(self, interface, **changed):
        self.interfaces[interface].update(changed)
        self.PropertiesChanged(interface, changed, [])

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        return dbus.Dictionary(self.interfaces.get(interface, {}), signature="sv")

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return self.interfaces[interface][name]

    @dbus.service.method(PROPS, in_signature="ssv")
    def Set(self, interface, name, value):
        log.append("set %s %s" % (name, int(value)))
        self.update(interface, **{name: value})

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass


class Root(dbus.service.Object):
    @dbus.service.method("org.freedesktop.DBus.ObjectManager", out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return {p: {i: dbus.Dictionary(v, signature="sv") for i, v in o.interfaces.items()}
                for p, o in objects.items()}

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", signature="oa{sa{sv}}")
    def InterfacesAdded(self, path, interfaces):
        pass

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", signature="oas")
    def InterfacesRemoved(self, path, interfaces):
        pass


class AgentManager(dbus.service.Object):
    agent = None

    @dbus.service.method(NM + ".AgentManager", in_signature="s", sender_keyword="sender")
    def Register(self, identifier, sender=None):
        AgentManager.agent = sender
        log.append("register " + identifier)


class Connection(Object):
    def __init__(self, bus, path, settings):
        super().__init__(bus, path, {CONN: {}})
        self.settings = settings

    @dbus.service.method(CONN, out_signature="a{sa{sv}}")
    def GetSettings(self):
        return self.settings

    @dbus.service.method(CONN)
    def Delete(self):
        log.append("delete " + str(self.settings["connection"]["id"]))
        if AgentManager.agent:
            agent().DeleteSecrets(self.settings, dbus.ObjectPath(self.path),
                                  reply_handler=lambda: log.append("secrets deleted"),
                                  error_handler=lambda e: log.append("error %s" % e))
        del objects[self.path]
        root.InterfacesRemoved(self.path, [CONN])
        self.remove_from_connection()


def agent():
    proxy = bus.get_object(AgentManager.agent, NM_PATH + "/SecretAgent", introspect=False)
    return dbus.Interface(proxy, NM + ".SecretAgent")


class Manager(Object):
    @dbus.service.method(NM, in_signature="ooo", out_signature="o")
    def ActivateConnection(self, connection, device, specific):
        settings = objects[connection].settings
        log.append("activate " + str(settings["connection"]["id"]))
        return activate(objects[connection], objects[device], specific)

    @dbus.service.method(NM, in_signature="a{sa{sv}}oo", out_signature="oo")
    def AddAndActivateConnection(self, settings, device, specific):
        ssid = bytes(objects[specific].interfaces[AP]["Ssid"])
        n = next(counter)
        full = dbus.Dictionary({k: dbus.Dictionary(v, signature="sv")
                                for k, v in settings.items()}, signature="sa{sv}")
        full["connection"]["uuid"] = "00000000-0000-0000-0000-%012d" % n
        full["connection"]["type"] = "802-11-wireless"
        full["802-11-wireless"] = dbus.Dictionary(
            {"ssid": dbus.ByteArray(ssid)}, signature="sv")
        security = full.get("802-11-wireless-security", {})
        log.append("add %s permissions=%s key-mgmt=%s psk-flags=%s" % (
            full["connection"]["id"], len(full["connection"]["permissions"]),
            security.get("key-mgmt"), int(security.get("psk-flags", -1))))
        path = NM_PATH + "/Settings/%d" % n
        connection = Connection(bus, path, full)
        root.InterfacesAdded(path, {CONN: {}})
        return path, activate(connection, objects[device], specific)


def activate(connection, device, ap):
    n = next(counter)
    path = NM_PATH + "/ActiveConnection/%d" % n
    props = {"Type": connection.settings["connection"]["type"],
             "Id": connection.settings["connection"]["id"],
             "Connection": dbus.ObjectPath(connection.path),
             "Devices": paths([device.path]), "State": dbus.UInt32(1)}
    active = Object(bus, path, {ACTIVE: props})
    root.InterfacesAdded(path, {ACTIVE: props})
    device.update(DEVICE, State=dbus.UInt32(50))
    manager.update(NM, ActivatingConnection=dbus.ObjectPath(path),
                   PrimaryConnection=dbus.ObjectPath("/"))

    def connected():
        active.update(ACTIVE, State=dbus.UInt32(2))
        device.update(DEVICE, State=dbus.UInt32(100))
        device.update(WIRELESS, ActiveAccessPoint=dbus.ObjectPath(ap))
        manager.update(NM, PrimaryConnection=dbus.ObjectPath(path),
                       ActivatingConnection=dbus.ObjectPath("/"),
                       ActiveConnections=paths([path]))
        log.append("connected " + str(props["Id"]))

    def failed(reason):
        log.append("failed " + reason)
        device.update(DEVICE, State=dbus.UInt32(30))
        manager.update(NM, ActivatingConnection=dbus.ObjectPath("/"))

    def authenticate(flags):
        def got(secrets):
            psk = str(secrets["802-11-wireless-security"]["psk"])
            if psk == PASSWORDS[str(props["Id"])]:
                log.append("good password")
                connected()
            else:
                log.append("wrong password")
                authenticate(3)

        agent().GetSecrets(connection.settings, dbus.ObjectPath(connection.path),
                           "802-11-wireless-security", dbus.Array([], signature="s"),
                           dbus.UInt32(flags), reply_handler=got,
                           error_handler=lambda e: failed(e.get_dbus_name()), timeout=60)

    if "802-11-wireless-security" in connection.settings:
        GLib.timeout_add(100, lambda: authenticate(1))
    else:
        GLib.timeout_add(100, connected)
    return dbus.ObjectPath(path)


class Control(dbus.service.Object):
    @dbus.service.method("org.wmnm.Test", out_signature="as")
    def GetLog(self):
        return dbus.Array(log, signature="s")

    @dbus.service.method("org.wmnm.Test")
    def Disconnect(self):
        wifi = objects[NM_PATH + "/Devices/2"]
        wifi.update(DEVICE, State=dbus.UInt32(30))
        wifi.update(WIRELESS, ActiveAccessPoint=dbus.ObjectPath("/"))
        manager.update(NM, PrimaryConnection=dbus.ObjectPath("/"),
                       ActiveConnections=paths([]))

    @dbus.service.method("org.wmnm.Test", in_signature="s")
    def Forget(self, name):
        for o in list(objects.values()):
            if isinstance(o, Connection) and o.settings["connection"]["id"] == name:
                o.Delete()


class Wifi(Object):
    @dbus.service.method(WIRELESS, in_signature="a{sv}")
    def RequestScan(self, options):
        log.append("scan")


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
name = dbus.service.BusName(NM, bus)
root = Root(bus, "/org/freedesktop")
agents = AgentManager(bus, NM_PATH + "/AgentManager")
control = Control(bus, "/org/wmnm/Test")

# SSID, strength, secured; deliberately not in strength order
APS = [("Neighbour", 41, True), ("Home", 88, True), ("Free Airport WiFi", 63, False),
       ("Café ☕ Lounge with a long name", 72, True), ("Home", 35, True), ("Weak", 12, True)]
ap_paths = []
for i, (ssid, strength, secure) in enumerate(APS):
    path = NM_PATH + "/AccessPoint/%d" % i
    Object(bus, path, {AP: {
        "Ssid": dbus.ByteArray(ssid.encode()), "Strength": dbus.Byte(strength),
        "Flags": dbus.UInt32(1 if secure else 0), "WpaFlags": dbus.UInt32(0),
        "RsnFlags": dbus.UInt32(0x108 if secure else 0)}})
    ap_paths.append(path)


def device(path, cls, kind, iface, state, extra):
    props = {DEVICE: {"DeviceType": dbus.UInt32(kind), "Interface": iface,
                      "State": dbus.UInt32(state), "Managed": dbus.Boolean(True),
                      "AvailableConnections": paths([])}}
    props.update(extra)
    cls(bus, path, props)


wired_up = "--wired" in sys.argv
device(NM_PATH + "/Devices/1", Object, 1, "eth0", 30 if wired_up else 20, {})
device(NM_PATH + "/Devices/2", Wifi, 2, "wlan0", 30, {WIRELESS: {
    "AccessPoints": paths(ap_paths), "ActiveAccessPoint": dbus.ObjectPath("/")}})

manager = Manager(bus, NM_PATH, {NM: {
    "Devices": paths([NM_PATH + "/Devices/1", NM_PATH + "/Devices/2"]),
    "WirelessEnabled": dbus.Boolean(True), "WirelessHardwareEnabled": dbus.Boolean(True),
    "PrimaryConnection": dbus.ObjectPath("/"), "ActivatingConnection": dbus.ObjectPath("/"),
    "ActiveConnections": paths([])}})

print("ready", flush=True)
GLib.MainLoop().run()
