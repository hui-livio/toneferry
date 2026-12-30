"""AT-SPI controls and virtual output capture for the isolated Arch desktop scenarios."""

from contextlib import ExitStack
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import threading

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, Gio, GLib

from arch_first_pcm import stop
from desktop_media import DEST, OBJECT, PLAYER, PROPS, ROOT
from desktop_open import check, owner_pid, wait_for


class Output:
    def __init__(self, stack):
        fifo = Path(os.environ["TONEFERRY_TEST_PCM_FIFO"])
        check(fifo.is_fifo() and sys.byteorder == "little", "expected a private S16LE FIFO")
        self.fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
        stack.callback(os.close, self.fd)
        self.done = threading.Event()
        self.count = self.signals = 0
        self.thread = threading.Thread(target=self.capture)
        self.thread.start()
        stack.callback(self.thread.join)
        stack.callback(self.done.set)

    def capture(self):
        partial = b""
        while not self.done.is_set():
            if select.select([self.fd], [], [], 0.05)[0]:
                data = os.read(self.fd, 8192)
                if not data:
                    return
                data = partial + data
                end = len(data) - len(data) % 4
                partial = data[end:]
                if any(abs(value) >= 32 for value in memoryview(data)[:end].cast("h")):
                    self.signals += 1
                self.count += end

    def silent(self, mark):
        check(self.thread.is_alive() and self.signals == mark, "lost FIFO reader or unexpected audio")


def children(node):
    for index in range(node.get_child_count()):
        child = node.get_child_at_index(index)
        if child is not None:
            yield child


def find(node, name, role):
    if node.get_name() == name and node.get_role_name() == role:
        states = node.get_state_set()
        if states.contains(Atspi.StateType.SHOWING) and states.contains(Atspi.StateType.ENABLED):
            return node
    for child in children(node):
        match = find(child, name, role)
        if match is not None:
            return match


class Desktop:
    def __init__(self, stack, *files, stderr=None):
        self.process = subprocess.Popen(["/mnt/app/usr/bin/toneferry", *files], stderr=stderr)
        stack.callback(stop, self.process)
        self.wait(lambda: owner_pid(os.environ) == self.process.pid, "primary instance")
        check(Path(f"/proc/{self.process.pid}/exe").samefile("/mnt/app/usr/bin/toneferry_desktop"),
              "unexpected desktop executable")
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION)
        self.wait(self.connect, "AT-SPI application")

    def wait(self, probe, reason):
        return wait_for(self.process, probe, reason)

    def connect(self):
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        for app in children(Atspi.get_desktop(0)):
            if app.get_process_id() == self.process.pid:
                self.app = app
                app.set_cache_mask(Atspi.Cache.NONE)
                return True

    def get(self, name):
        params = GLib.Variant("(ss)", (PLAYER, name))
        return self.bus.call_sync(DEST, OBJECT, PROPS, "Get", params, None, Gio.DBusCallFlags.NONE, 3000).unpack()[0]

    def expect(self, name, value):
        self.wait(lambda: self.get(name) == value, f"{name} = {value}")

    def control(self, name, role="button"):
        # A leaf accessible can be falsey because it has no children.
        def locate():
            node = find(self.app, name, role)
            return (node,) if node is not None else None
        return self.wait(locate, name)[0]

    def press(self, name, role="button"):
        node = self.control(name, role)
        # Qt exposes both Toggle and Press on a check box. Request Press by its stable action name.
        actions = [node.get_action_name(i) for i in range(node.get_n_actions())]
        check(node.do_action(actions.index("Press")), "cannot press " + name)

    def track(self, item):
        return self.get("Metadata").get("mpris:trackid") == "/ToneFerry/QueueItem/" + item.replace("-", "")

    def quit(self, expected_exit=0):
        self.bus.call_sync(DEST, OBJECT, ROOT, "Quit", None, None, Gio.DBusCallFlags.NONE, 3000)
        code = self.process.wait(timeout=8)
        check(code == expected_exit, f"desktop exit {code}, expected {expected_exit}")


def run(exercise):
    with ExitStack() as stack:
        os.environ["XDG_DATA_HOME"] = str(Path.home() / "data")
        database = Path(os.environ["XDG_DATA_HOME"]) / "toneferry/toneferry.db"
        check(not database.exists(), "expected an empty profile")
        wm = subprocess.Popen(["openbox", "--sm-disable"])
        stack.callback(stop, wm)
        check(Atspi.init() == 0, "AT-SPI initialization failed")
        stack.callback(Atspi.exit)
        result = exercise(stack, sys.argv[1], database, Output(stack))
        check(wm.poll() is None, "window manager exited")
    Path("/mnt/out/result.json").write_text(json.dumps(result))
