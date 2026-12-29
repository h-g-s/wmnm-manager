#!/usr/bin/env python3
"""End-to-end test: real dockapp, real gnome-keyring, fake NetworkManager.

Everything runs on private D-Bus buses, a temporary HOME and a virtual X
server, so the machine's network and keyring are never touched.
Set SHOTS=dir to keep screenshots.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

import dbus

HERE = os.path.dirname(os.path.abspath(__file__))
BINARY = os.path.join(HERE, "..", "wmnm-manager")
SHOTS = os.environ.get("SHOTS")
CAFE = "Café ☕ Lounge with a long name"

procs = []


def start(args, env, **kwargs):
    p = subprocess.Popen(args, env=env, **kwargs)
    procs.append(p)
    return p


def start_bus(env):
    p = start(["dbus-daemon", "--session", "--nofork", "--print-address=1"], env,
              stdout=subprocess.PIPE, text=True)
    return p.stdout.readline().strip()


def wait_for(what, condition, timeout=10):
    end = time.time() + timeout
    while time.time() < end:
        result = condition()
        if result:
            return result
        time.sleep(0.1)
    raise AssertionError("timed out waiting for " + what)


class Session:
    def __init__(self, tmp):
        self.env = dict(os.environ, HOME=tmp, XDG_RUNTIME_DIR=tmp, XDG_DATA_HOME=tmp + "/data",
                        LANG="C.UTF-8", LC_ALL="C.UTF-8")
        for name in ("WAYLAND_DISPLAY", "GNOME_KEYRING_CONTROL", "XDG_SESSION_ID"):
            self.env.pop(name, None)

        read, write = os.pipe()
        start(["Xvfb", "-displayfd", str(write), "-screen", "0", "640x480x24"], self.env,
              pass_fds=[write], stderr=subprocess.DEVNULL)
        os.close(write)
        self.env["DISPLAY"] = ":" + os.read(read, 16).decode().strip()

        self.env["DBUS_SYSTEM_BUS_ADDRESS"] = start_bus(self.env)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = start_bus(self.env)

        keyring = start(["gnome-keyring-daemon", "--foreground", "--unlock",
                         "--components=secrets"], self.env, stdin=subprocess.PIPE,
                        stdout=subprocess.DEVNULL)
        keyring.stdin.write(b"test")
        keyring.stdin.close()
        self.session = dbus.bus.BusConnection(self.env["DBUS_SESSION_BUS_ADDRESS"])
        wait_for("keyring", lambda: self.session.name_has_owner("org.freedesktop.secrets"))

        mock = start([sys.executable, os.path.join(HERE, "mock_nm.py")], self.env,
                     stdout=subprocess.PIPE, text=True)
        assert mock.stdout.readline().strip() == "ready"
        system = dbus.bus.BusConnection(self.env["DBUS_SYSTEM_BUS_ADDRESS"])
        self.mock = dbus.Interface(
            system.get_object("org.freedesktop.NetworkManager", "/org/wmnm/Test"),
            "org.wmnm.Test")

        self.app = start([BINARY], self.env)

    def x(self, *args):
        return subprocess.run(["xdotool", *map(str, args)], env=self.env, text=True,
                              capture_output=True).stdout.split()

    def shot(self, name):
        if SHOTS:
            time.sleep(0.4)
            subprocess.run(["import", "-window", "root", os.path.join(SHOTS, name + ".png")],
                           env=self.env, check=True)

    def click(self, x, y):
        self.x("mousemove", x, y, "click", 1)
        time.sleep(0.3)

    def visible(self, title):
        return self.x("search", "--onlyvisible", "--name", "^%s$" % title)

    def log(self):
        return [str(s) for s in self.mock.GetLog()]

    def expect(self, line, count=1):
        try:
            wait_for(line, lambda: sum(s.startswith(line) for s in self.log()) >= count)
        except AssertionError:
            print("\n".join(self.log()), file=sys.stderr)
            raise

    def pick(self, row):
        """Opens the list and clicks a row (0 = strongest network)."""
        self.click(32, 32)
        wait_for("network list", lambda: self.visible("wmnmNetworks"))
        # the tile sits at the top left, so the list opens to its right
        self.click(66 + 150, 26 + 2 + 24 * row + 12)
        wait_for("list closed", lambda: not self.visible("wmnmNetworks"))

    def dialog(self):
        window = wait_for("password dialog", lambda: self.visible("Network password"))[0]
        time.sleep(0.3)
        return window

    def type_password(self, password):
        window = self.dialog()
        # no window manager here: the keyboard follows the pointer
        geometry = dict(line.split("=") for line in
                        self.x("getwindowgeometry", "--shell", window))
        self.x("mousemove", int(geometry["X"]) + 100, int(geometry["Y"]) + 63, "click", 1)
        self.x("type", "--delay", "10", password)
        self.x("key", "Return")
        # a wrong password opens a new dialog at once, so look for this one
        wait_for("dialog closed", lambda: window not in self.visible("Network password"))

    def secrets(self):
        service = dbus.Interface(
            self.session.get_object("org.freedesktop.secrets", "/org/freedesktop/secrets"),
            "org.freedesktop.Secret.Service")
        unlocked, locked = service.SearchItems(
            {"xdg:schema": "org.freedesktop.NetworkManager.Connection"})
        return len(unlocked) + len(locked)


def run(s):
    s.expect("register org.wmnm.manager")
    s.shot("01-offline")

    s.click(32, 32)
    wait_for("network list", lambda: s.visible("wmnmNetworks"))
    s.expect("scan")
    s.shot("02-list")
    s.x("key", "Escape")
    wait_for("list closed by Escape", lambda: not s.visible("wmnmNetworks"))
    s.click(32, 32)
    s.click(500, 400)
    wait_for("list closed by outside click", lambda: not s.visible("wmnmNetworks"))

    # rows are sorted by strength: Home, Café, Airport, Neighbour, Weak
    s.pick(0)
    s.expect("add Home permissions=1 key-mgmt=wpa-psk psk-flags=1")
    s.dialog()
    s.shot("03-password")
    s.type_password("wrong password")
    s.expect("wrong password")
    s.dialog()
    s.shot("04-retry")
    s.type_password("correct horse")
    s.expect("connected Home")
    assert s.secrets() == 1, "password not in the keyring"
    s.shot("05-connected")

    # the second time the password comes from the keyring
    s.mock.Disconnect()
    s.pick(0)
    s.expect("activate Home")
    s.expect("connected Home", 2)
    assert not s.visible("Network password")

    # cancelling must not leave a half made profile behind
    s.mock.Disconnect()
    s.pick(1)
    s.dialog()
    s.x("key", "Escape")
    geometry = dict(line.split("=") for line in
                    s.x("getwindowgeometry", "--shell", s.dialog()))
    s.click(int(geometry["X"]) + int(geometry["WIDTH"]) - 152,
            int(geometry["Y"]) + int(geometry["HEIGHT"]) - 23)
    s.expect("failed org.freedesktop.NetworkManager.SecretAgent.UserCanceled")
    s.expect("delete " + CAFE)

    s.pick(1)
    s.type_password("espresso123")
    s.expect("connected " + CAFE)
    s.shot("06-long-name")

    s.pick(2)
    s.expect("add Free Airport WiFi permissions=1 key-mgmt=None")
    s.expect("connected Free Airport WiFi")
    s.shot("07-open")
    s.click(32, 32)
    s.shot("08-list-connected")
    s.x("key", "Escape")

    before = s.secrets()
    s.mock.Forget("Home")
    wait_for("keyring entry removed", lambda: s.secrets() == before - 1)

    # footer button: five rows, so it sits below 26 + 5 * 24 + 4
    s.click(32, 32)
    s.click(66 + 195, 26 + 5 * 24 + 4 + 18)
    s.expect("set WirelessEnabled 0")
    s.shot("09-wifi-off")
    assert s.app.poll() is None, "dockapp exited"


def main():
    for tool in ("Xvfb", "xdotool", "dbus-daemon", "gnome-keyring-daemon"):
        if not shutil.which(tool):
            sys.exit("missing " + tool)
    with tempfile.TemporaryDirectory() as tmp:
        try:
            run(Session(tmp))
        finally:
            for p in reversed(procs):
                p.terminate()
                p.wait()
    print("all tests passed")


if __name__ == "__main__":
    main()
