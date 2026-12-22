#!/usr/bin/env python3
"""Use an emulated phone or tablet from a web browser, through WebRTC.

Starts the emulator, or attaches to a running one with --qmp, and serves a web
page with its screen, sound, buttons, notification light and touch screen. The
page takes its buttons and look from the board QEMU emulates (qom-get /machine
type); --device chooses a profile instead. On the N900, the motion sensor of a
phone that shows the page drives the accelerometer.

    ./qemu_webrtc.py                        the N900, for this computer only
    ./qemu_webrtc.py --listen 0.0.0.0       for other devices on the network
    ./qemu_webrtc.py -- -nic none           with more QEMU options for run.sh
    ./qemu_webrtc.py --qmp SOCKET           attach to any running QEMU that has
                                            -display dbus,p2p=yes,audiodev=...
    ./qemu_webrtc.py --qemu qemu-system-arm -- -M i9300 ...
                                            start QEMU itself with these options

Anyone who knows the printed address, which contains a random key, controls the
device. The certificate is self-signed: browsers ask for confirmation once.

QEMU exports screen and sound over a private D-Bus connection. Everything else
goes through its control socket (QMP). Needs GStreamer with its Python bindings:
    gstreamer1.0-nice gir1.2-gst-plugins-base-1.0 gir1.2-gst-plugins-bad-1.0
"""
import argparse
import hmac
import http.server
import json
import mmap
import os
import queue
import re
import secrets
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time

import gi
gi.require_version("Gst", "1.0")
gi.require_version("GstSdp", "1.0")
gi.require_version("GstVideo", "1.0")
gi.require_version("GstWebRTC", "1.0")
from gi.repository import (Gio, GLib, Gst, GstSdp, GstVideo,  # noqa: E402
                           GstWebRTC)

HERE = os.path.dirname(os.path.abspath(__file__))
# maemo-qemu, with the N900's own launcher run.sh and run.py for the others
TOP = os.path.dirname(HERE)
N900_RUN = os.path.join(TOP, "run.sh")
MAX_SESSIONS = 4
SILENCE = 30                # seconds until a browser counts as gone
SAMPLE_BYTES = 4            # stereo, 16 bits
AUDIO_CAPS = "audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved"

# Keys that the N900's page may press, as QEMU key codes. F1 to F9 and "power"
# are the buttons on the case, see qemu/hw/arm/nokia_n900.c.
N900_KEYS = {
    "esc", "tab", "backspace", "ret", "delete", "insert", "home", "end",
    "pgup", "pgdn", "up", "down", "left", "right", "compose", "print", "power",
    "shift", "shift_r", "ctrl", "ctrl_r", "alt", "meta_l",
    *(f"f{i}" for i in range(1, 13)),
}

# Characters of the layout in guest/keyboard-layout: key alone, with Shift,
# with the right Alt key, with both
CHARACTERS = {
    "grave_accent": "`~", "1": "1!¡¹", "2": "2@²", "3": "3#³", "4": "4$¤£",
    "5": "5%€", "6": "6^ûÛ", "7": "7&½", "8": "8*âÂ", "9": "9(îÎ",
    "0": "0)ß§", "minus": "-_¥µ", "equal": "=+×÷", "bracket_left": "[{«",
    "bracket_right": "]}»", "backslash": "\\|¬¦", "semicolon": ";:¶°",
    "apostrophe": "'\"´¨", "slash": "/?¿", "less": "<>", "comma": ",",
    "dot": ".", "spc": " ", "ret": "\n", "tab": "\t", "backspace": "\b",
    "ro": "åÅëË", "hiragana": "æÆíÍ", "henkan": "øØóÓ", "muhenkan": "äÄúÚ",
    "katakanahiragana": "öÖáÁ", "yen": "üÜðÐ", "lang1": "éÉêÊ",
    "lang2": "èÈòÒ", "kp_comma": "çÇùÙ", "kp_equals": "àÀìÌ", "lf": "ñÑôÔ",
    **{c: c + c.upper() for c in "abcdefghijklmnopqrstuvwxyz"},
}
CHARACTERS = {c: (key, bool(level & 1), level > 1)
              for key, characters in CHARACTERS.items()
              for level, c in enumerate(characters)}

# A US keyboard on a USB port: key alone, with Shift
US_CHARACTERS = {
    "grave_accent": "`~", "1": "1!", "2": "2@", "3": "3#", "4": "4$",
    "5": "5%", "6": "6^", "7": "7&", "8": "8*", "9": "9(", "0": "0)",
    "minus": "-_", "equal": "=+", "bracket_left": "[{", "bracket_right": "]}",
    "backslash": "\\|", "semicolon": ";:", "apostrophe": "'\"",
    "comma": ",<", "dot": ".>", "slash": "/?", "spc": " ", "ret": "\n",
    "tab": "\t", "backspace": "\b",
    **{c: c + c.upper() for c in "abcdefghijklmnopqrstuvwxyz"},
}
US_CHARACTERS = {c: (key, bool(level & 1), False)
                 for key, characters in US_CHARACTERS.items()
                 for level, c in enumerate(characters)}
SHIFT, RIGHT_ALT = ("shift", "shift_r"), ("alt_r",)
MODIFIERS = {*SHIFT, *RIGHT_ALT, "ctrl", "ctrl_r", "alt", "meta_l"}

# What the page shows for each board. "buttons" are the keys on the case: a
# label, the QEMU key codes pressed together (modifiers first) and, for keys
# that the board only takes when held long enough, a minimum hold in ms.
# "screen" is width and height in the orientation the device is held, "skin"
# the shape drawn around it (none, phone, phone-home, tablet). The light, the
# touch screen and the sound follow what QEMU offers.
PROFILES = {
    "n900": {
        "machine": "n900-machine",
        "name": "Nokia N900",
        "buttons": [["Power", "power"], ["Lock", "f2"], ["Vol −", "f7"],
                    ["Vol +", "f8"], ["Tasks", "ctrl+backspace"],
                    ["Camera", "f5"], ["Headphones", "f6"]],
        "keys": sorted(N900_KEYS),
        "keyboard": True,           # a hardware keyboard, and text
        "tilt": True,               # the accelerometer
        "camera": True,             # the cameras
        "vibration": True,
        "touch": True,
        "machine_audio": True,      # takes -machine audiodev=
        "screen": [800, 480],
        "orientation": "landscape",
        "skin": "none",
    },
    "i9300": {
        "machine": "i9300-machine",
        "name": "Samsung Galaxy S III",
        "buttons": [["Power", "power"], ["Menu", "menu"], ["Home", "home"],
                    ["Back", "ac_back"], ["Vol −", "volumedown"],
                    ["Vol +", "volumeup"]],
        "machine_audio": True,      # WM1811 on the machine's audiodev
        # LSM330DLC: the rotate buttons and the viewing phone's tilt set
        # the gravity it feels; Android's auto-rotation turns the screen
        "accelerometer": "/machine/accelerometer",
        "tilt": True,
        "rotate": "sensor",
        "screen": [720, 1280],
        "orientation": "portrait",
        "skin": "phone-home",
    },
    "asusflo": {
        "machine": "asusflo-machine",
        "name": "Nexus 7 (2013)",
        "buttons": [["Power", "power", 300], ["Vol −", "volumedown"],
                    ["Vol +", "volumeup"]],
        "machine_audio": True,      # the LPASS DSP on the machine's audiodev
        # usb-touchscreen (on the OTG host): absolute touch, as on the S3
        # Its motion sensors sit on the sensor coprocessor (DSPS), which is
        # not emulated: tilt and the rotate buttons set Android's rotation
        # over adb instead (needs adb over TCP, see run.py)
        "tilt": True,
        "rotate": "adb",
        "keyboard": "us",           # usb-kbd
        "screen": [1200, 1920],
        "orientation": "portrait",
        "skin": "tablet",
    },
    "generic": {
        "machine": None,
        "name": "QEMU",
        "buttons": [["Power", "power"], ["Vol −", "volumedown"],
                    ["Vol +", "volumeup"]],
        "screen": [800, 600],
        "orientation": "any",
        "skin": "phone",
    },
}
for _p in PROFILES.values():
    _p.setdefault("keyboard", False)
    _p.setdefault("tilt", False)
    # the accelerometer's QOM path: x, y, z in mg, the N900's convention
    _p.setdefault("accelerometer", "/machine/lis302dl")
    _p.setdefault("camera", False)
    _p.setdefault("vibration", False)
    _p.setdefault("audio", True)            # sound through the D-Bus display
    _p.setdefault("pointer", "touch")
    _p.setdefault("machine_audio", False)
    _p.setdefault("keys", sorted({k for b in _p["buttons"]
                                  for k in b[1].split("+")} |
                                 (N900_KEYS if _p["keyboard"] else set())))


def board_to_start(config, board):
    """The profile of the board that settings or -M ask for"""
    if config:
        try:
            import yaml
            with open(config, encoding="utf-8") as f:
                board = (yaml.safe_load(f) or {}).get("board") or "n900"
        except (OSError, ImportError, ValueError):
            board = "n900"
    board = board or "n900"
    return board if board in PROFILES else "generic"


def profile_for_machine(machine_type):
    for name, profile in PROFILES.items():
        if profile["machine"] == machine_type:
            return name
    return "generic"


def machine_option(qemu_args):
    """The board in QEMU options: -M or -machine, before any comma"""
    for i, arg in enumerate(qemu_args):
        value = None
        if arg in ("-M", "-machine", "--machine") and i + 1 < len(qemu_args):
            value = qemu_args[i + 1]
        elif arg.startswith(("-M", "-machine=", "--machine=")) and arg != "-M":
            value = arg.split("=", 1)[-1] if "=" in arg else arg[2:]
        if value:
            for part in value.split(","):
                if "=" not in part:
                    return part
                if part.startswith("type="):
                    return part[5:]
    return None


def log(*args):
    print(*args, file=sys.stderr, flush=True)


class Qmp:
    """QEMU's control socket. Commands are sent in order by one thread."""

    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(path)
        self.file = self.sock.makefile("r")
        self.queue = queue.Queue()
        self.file.readline()
        self._execute("qmp_capabilities", {}, None)
        threading.Thread(target=self._run, daemon=True).start()

    def _execute(self, command, arguments, fd):
        data = json.dumps({"execute": command, "arguments": arguments}).encode()
        if fd is None:
            self.sock.sendall(data)
        else:
            socket.send_fds(self.sock, [data], [fd])
        while True:
            line = self.file.readline()
            if not line:
                raise ConnectionError("QEMU closed its control socket")
            reply = json.loads(line)
            if "error" in reply:
                raise RuntimeError(f"{command}: {reply['error']['desc']}")
            if "return" in reply:
                return reply["return"]

    def _run(self):
        while True:
            command, arguments, fd, done = self.queue.get()
            result = None
            try:
                result = self._execute(command, arguments, fd)
            except (OSError, ValueError) as e:
                log("QEMU is gone:", e)
                os.kill(os.getpid(), signal.SIGTERM)
                return
            except RuntimeError as e:
                log(e)
                result = e
            if done:
                done.put(result)

    def send(self, command, **arguments):
        """Queue a command without waiting for it"""
        self.queue.put((command, arguments, None, None))

    def call(self, command, fd=None, **arguments):
        done = queue.Queue()
        self.queue.put((command, arguments, fd, done))
        result = done.get(timeout=10)
        if isinstance(result, Exception):
            raise result
        return result

    def input(self, *events):
        self.send("input-send-event",
                  events=[{"type": t, "data": d} for t, d in events])


class Device:
    """Buttons, touch screen and sensors"""

    def __init__(self, qmp, profile):
        self.qmp = qmp
        self.profile = profile
        self.layout = US_CHARACTERS if profile["keyboard"] == "us" else \
            CHARACTERS
        self.wanted = set()         # modifiers that the user holds
        self.pressed = set()        # modifiers as the N900 sees them
        self.characters = {}        # held characters and their keys
        self.unused = set()         # modifiers pressed without another key yet

    def _press(self, name, down):
        if name not in MODIFIERS:
            self.unused.clear()
        self.qmp.input(("key", {"key": {"type": "qcode", "data": name},
                                "down": bool(down)}))

    def _set_modifiers(self, modifiers):
        if self.unused & (self.pressed - modifiers) and \
                self.profile["keyboard"] is True:
            # Maemo applies a modifier that was only tapped to the next key,
            # unless another key comes in between
            self._press("scroll_lock", True)
            self._press("scroll_lock", False)
        for name in sorted(self.pressed - modifiers):
            self._press(name, False)
        for name in sorted(modifiers - self.pressed):
            self._press(name, True)
            self.unused.add(name)
        self.pressed = modifiers

    def _modifiers_for(self, shift, right_alt):
        """What the user holds, but with Shift and right Alt as needed"""
        modifiers = set(self.wanted)
        for needed, names in (shift, SHIFT), (right_alt, RIGHT_ALT):
            if not needed:
                modifiers.difference_update(names)
            elif not modifiers.intersection(names):
                modifiers.add(names[0])
        return modifiers

    def mouse(self, dx, dy):
        self.qmp.input(("rel", {"axis": "x", "value": int(dx)}),
                       ("rel", {"axis": "y", "value": int(dy)}))

    def button(self, name, down):
        if name in ("left", "right", "middle"):
            self.qmp.input(("btn", {"button": name, "down": bool(down)}))

    def touch(self, x, y, down):
        self.qmp.input(("abs", {"axis": "x", "value": int(x * 32767)}),
                       ("abs", {"axis": "y", "value": int(y * 32767)}),
                       ("btn", {"button": "left", "down": down}))

    def key(self, name, down):
        if name not in MODIFIERS:
            self._press(name, down)
            return
        (self.wanted.add if down else self.wanted.discard)(name)
        if not self.characters:
            self._set_modifiers(set(self.wanted))

    def character(self, c, down):
        """
        Press or release the key for a character. On the user's keyboard it may
        need other modifiers than on the N900's: those stay as the N900 needs
        them until the key is up, since it repeats the key by itself.
        """
        if not down:
            if c in self.characters:
                self._press(self.characters.pop(c), False)
            if not self.characters:
                self._set_modifiers(set(self.wanted))
        elif c in self.layout and c not in self.characters:
            key, shift, right_alt = self.layout[c]
            self._set_modifiers(self._modifiers_for(shift, right_alt))
            self._press(key, True)
            self.characters[c] = key

    def type(self, text):
        for c in text:
            self.character(c, True)
            self.character(c, False)

    def motion(self, x, y, z):
        if not self.profile["tilt"]:
            return
        for axis, value in (("x", x), ("y", y), ("z", z)):
            self.qmp.send("qom-set", path=self.profile["accelerometer"],
                          property=axis, value=int(value))


class AdbRotation:
    """Android's screen rotation through adb, for boards whose motion sensors
    are not emulated. Sets the user rotation (0-3, quarter turns counter-
    clockwise as Android counts them) and follows what Android shows, as
    apps may choose their own."""

    def __init__(self, serial, on_change):
        self.serial = serial
        self.on_change = on_change
        self.rotation = None
        self.tilted = None
        self.adb = shutil.which("adb")
        threading.Thread(target=self._watch, daemon=True).start()

    def _shell(self, command):
        try:
            return subprocess.run(
                [self.adb, "-s", self.serial, "shell", command],
                capture_output=True, text=True, timeout=10).stdout
        except (OSError, subprocess.TimeoutExpired):
            return ""

    def set(self, rotation):
        def work():
            self._shell("settings put system accelerometer_rotation 0; "
                        f"settings put system user_rotation {rotation % 4}")
        threading.Thread(target=work, daemon=True).start()

    def tilt(self, x, y, z):
        """Gravity in 1/1000 g, x to the right and y up as the tablet is
        held in portrait: rotate once it clearly points to another edge"""
        candidates = ((-y, 0), (-x, 1), (y, 2), (x, 3))
        strength, rotation = max(candidates)
        others = max(v for v, r in candidates if r != rotation)
        if strength > 600 and strength > 1.5 * max(others, 0) and \
                rotation != self.tilted:
            self.tilted = rotation
            self.set(rotation)

    def _watch(self):
        failures = 0
        while True:
            if failures % 10 == 0:  # Android may still be starting
                try:
                    subprocess.run([self.adb, "connect", self.serial],
                                   capture_output=True, timeout=30)
                except (OSError, subprocess.TimeoutExpired):
                    pass
            m = re.search(r"SurfaceOrientation: (\d)",
                          self._shell("dumpsys input | grep SurfaceOrientation"))
            failures = 0 if m else failures + 1
            if m and int(m.group(1)) != self.rotation:
                self.rotation = int(m.group(1))
                self.on_change(self.rotation)
            time.sleep(1)


class SensorRotation(AdbRotation):
    """Rotation for boards with an emulated accelerometer: the rotate
    buttons and the viewing phone's tilt set the gravity it feels, and
    Android's auto-rotation does the rest.  What Android shows comes over
    adb when the board forwards a port to adbd, and is otherwise assumed
    to follow."""

    # Gravity (mg, N900 convention) that makes Android turn by n quarters
    GRAVITY = ((0, -1000, 0), (-1000, 0, 0), (0, 1000, 0), (1000, 0, 0))

    def __init__(self, device, serial, on_change):
        self.device = device
        if serial:
            super().__init__(serial, on_change)
        else:
            self.serial = None
            self.on_change = on_change
            self.rotation = 0
            self.tilted = None

    def set(self, rotation):
        self.device.motion(*self.GRAVITY[rotation % 4])
        if not self.serial:
            self.rotation = rotation % 4
            self.on_change(self.rotation)

    def tilt(self, x, y, z):
        self.device.motion(x, y, z)


def adb_forward(qmp):
    """The host port that QEMU's user network forwards to adbd (5555)"""
    try:
        table = qmp.call("human-monitor-command",
                         **{"command-line": "info usernet"})
    except Exception:  # noqa: BLE001 -- no monitor, no slirp: no adb

        return None
    for line in table.splitlines():
        m = re.search(r"HOST_FORWARD.*?(\d+\.\d+\.\d+\.\d+)\s+(\d+)\s+"
                      r"\S+\s+5555\b", line)
        if m:
            return f"{m.group(1)}:{m.group(2)}"
    return None


# The parts of QEMU's ui/dbus-display1.xml that QEMU calls on its clients
LISTENER_XML = """
<node>
  <interface name="org.qemu.Display1.Listener">
    <method name="Scanout">
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
      <arg type="ay" direction="in"/>
    </method>
    <method name="Update">
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
      <arg type="ay" direction="in"/>
    </method>
    <method name="Disable"/>
    <method name="MouseSet">
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="i" direction="in"/>
    </method>
    <method name="CursorDefine">
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="ay" direction="in"/>
    </method>
    <property name="Interfaces" type="as" access="read"/>
  </interface>
  <interface name="org.qemu.Display1.Listener.Unix.Map">
    <method name="ScanoutMap">
      <arg type="h" direction="in"/><arg type="u" direction="in"/>
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
    </method>
    <method name="UpdateMap">
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
      <arg type="i" direction="in"/><arg type="i" direction="in"/>
    </method>
  </interface>
</node>"""

AUDIO_METHODS = """
    <method name="Init">
      <arg type="t" direction="in"/><arg type="y" direction="in"/>
      <arg type="b" direction="in"/><arg type="b" direction="in"/>
      <arg type="u" direction="in"/><arg type="y" direction="in"/>
      <arg type="u" direction="in"/><arg type="u" direction="in"/>
      <arg type="b" direction="in"/>
    </method>
    <method name="Fini"><arg type="t" direction="in"/></method>
    <method name="SetEnabled">
      <arg type="t" direction="in"/><arg type="b" direction="in"/>
    </method>
    <method name="SetVolume">
      <arg type="t" direction="in"/><arg type="b" direction="in"/>
      <arg type="ay" direction="in"/>
    </method>
    <property name="Interfaces" type="as" access="read"/>"""

AUDIO_OUT_XML = f"""
<node>
  <interface name="org.qemu.Display1.AudioOutListener">{AUDIO_METHODS}
    <method name="Write">
      <arg type="t" direction="in"/><arg type="ay" direction="in"/>
    </method>
  </interface>
</node>"""

AUDIO_IN_XML = f"""
<node>
  <interface name="org.qemu.Display1.AudioInListener">{AUDIO_METHODS}
    <method name="Read">
      <arg type="t" direction="in"/><arg type="t" direction="in"/>
      <arg type="ay" direction="out"/>
    </method>
  </interface>
</node>"""


def dbus_stream(sock):
    return Gio.Socket.new_from_fd(
        sock.detach()).connection_factory_create_connection()


class Display:
    """Screen and sound of QEMU's D-Bus display"""

    def __init__(self, qmp):
        self.lock = threading.Lock()
        self.map = None
        self.frame = None           # the current picture: (w, h, bytes)
        self.stride = 0
        self.offset = 0
        self.size = (0, 0)
        self.on_frame = lambda frame: None
        self.on_sound = lambda data: None
        self.microphone = bytearray()
        self.keep = []

        ours, theirs = socket.socketpair()
        qmp.call("getfd", fd=theirs.fileno(), fdname="display")
        qmp.call("add_client", protocol="@dbus-display", fdname="display")
        theirs.close()
        self.bus = Gio.DBusConnection.new_sync(
            dbus_stream(ours), None,
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT, None, None)
        self._register("Console_0", "Console", "RegisterListener",
                       "Listener", LISTENER_XML, self._display_call,
                       ["org.qemu.Display1.Listener.Unix.Map"])
        self._register("Audio", "Audio", "RegisterOutListener",
                       "AudioOutListener", AUDIO_OUT_XML, self._audio_call)
        self._register("Audio", "Audio", "RegisterInListener",
                       "AudioInListener", AUDIO_IN_XML, self._audio_call)

    def _register(self, obj, interface, method, listener, xml, handler,
                  interfaces=()):
        """Give QEMU a connection on which it calls our @listener object"""
        ours, theirs = socket.socketpair()
        fds = Gio.UnixFDList.new()
        fds.append(theirs.fileno())
        theirs.close()
        self.bus.call_with_unix_fd_list(
            None, "/org/qemu/Display1/" + obj, "org.qemu.Display1." + interface,
            method, GLib.Variant("(h)", (0,)), None, Gio.DBusCallFlags.NONE,
            -1, fds, None, self._registered, method)

        def connected(source, result):
            bus = Gio.DBusConnection.new_finish(result)
            for info in Gio.DBusNodeInfo.new_for_xml(xml).interfaces:
                bus.register_object(
                    "/org/qemu/Display1/" + listener, info, handler,
                    lambda *a: GLib.Variant("as", interfaces), None)
            bus.start_message_processing()
            self.keep.append(bus)

        # QEMU waits for answers while it registers a listener. So this must
        # not block, and the object has to be there before the first call.
        Gio.DBusConnection.new(
            dbus_stream(ours), None,
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT |
            Gio.DBusConnectionFlags.DELAY_MESSAGE_PROCESSING,
            None, None, connected)

    @staticmethod
    def _registered(bus, result, method):
        try:
            bus.call_with_unix_fd_list_finish(result)
        except GLib.Error as e:
            log(f"{method}: {e.message}")

    def _display_call(self, bus, sender, path, interface, method, args, call):
        if method == "ScanoutMap":
            handle, offset, width, height, stride, _ = args.unpack()
            fd = call.get_message().get_unix_fd_list().get(handle)
            with self.lock:
                self.map = mmap.mmap(fd, offset + stride * height,
                                     mmap.MAP_SHARED, mmap.PROT_READ)
                self.offset, self.stride = offset, stride
                self.size = width, height
            os.close(fd)
            self._grab()
        elif method == "UpdateMap":
            self._grab()
        elif method == "Scanout":
            width, height, stride, _ = [args.get_child_value(i).unpack()
                                        for i in range(4)]
            data = args.get_child_value(4).get_data_as_bytes().get_data()
            self.map = data
            self.offset, self.stride, self.size = 0, stride, (width, height)
            self._grab()
        call.return_value(None)

    def _grab(self):
        width, height = self.size
        row = width * 4
        if self.stride == row:
            data = self.map[self.offset:self.offset + row * height]
        else:
            data = b"".join(
                self.map[o:o + row] for o in
                range(self.offset, self.offset + self.stride * height,
                      self.stride))
        self.frame = width, height, data
        self.on_frame(self.frame)

    def _audio_call(self, bus, sender, path, interface, method, args, call):
        if method == "Write":
            data = args.get_child_value(1).get_data_as_bytes().get_data()
            self.on_sound(data)
        elif method == "Read":
            size = args.get_child_value(1).unpack()
            with self.lock:
                data = bytes(self.microphone[:size])
                del self.microphone[:size]
            call.return_value(GLib.Variant.new_tuple(GLib.Variant.new_from_bytes(
                GLib.VariantType("ay"),
                GLib.Bytes.new(data.ljust(size, b"\0")), True)))
            return
        elif method == "Init":
            _, bits, signed, is_float, freq, channels, *_ = args.unpack()
            if (bits, signed, is_float, freq, channels) != \
                    (16, True, False, 48000, 2):
                log(f"unexpected sound format: {args.unpack()}")
        call.return_value(None)

    def hear(self, data):
        """Sound from a visitor's microphone; keep at most 0.2 seconds"""
        with self.lock:
            self.microphone += data
            excess = len(self.microphone) - 48000 * SAMPLE_BYTES // 5
            if excess > 0:
                del self.microphone[:excess]


class Camera:
    """Pictures for the N900's cameras, in a file that QEMU reads. Its format
    is described in qemu/hw/arm/n900_camera.c."""

    MAGIC, HEADER, SLOTS, SLOT_SIZE = b"NCAM", 4096, 3, 4 << 20

    def __init__(self, qmp):
        shm = "/dev/shm"
        self.file = tempfile.NamedTemporaryFile(
            prefix="n900-camera-", dir=shm if os.path.isdir(shm) else None)
        self.file.truncate(self.HEADER + self.SLOTS * self.SLOT_SIZE)
        self.map = mmap.mmap(self.file.fileno(), 0)
        self.lock = threading.Lock()
        self.latest = 0
        self.owner = None           # the session that the pictures are from
        self.seen = 0
        self.qmp = qmp
        self._announce(0, 0)
        qmp.send("qom-set", path="/machine", property="camera-feed",
                 value=self.file.name)

    def _announce(self, width, height):
        self.map[:16] = self.MAGIC + struct.pack("=III", width, height,
                                                 self.latest)

    def show(self, owner, width, height, stride, data):
        """Takes a UYVY picture"""
        row = (width & ~1) * 2
        with self.lock:
            if self.owner not in (None, owner) or \
                    row * height > self.SLOT_SIZE:
                return
            self.owner, self.seen = owner, time.monotonic()
            self.latest = (self.latest + 1) % self.SLOTS
            start = self.HEADER + self.latest * self.SLOT_SIZE
            if stride == row:
                self.map[start:start + row * height] = data[:row * height]
            else:
                for y in range(height):
                    self.map[start + y * row:start + (y + 1) * row] = \
                        data[y * stride:y * stride + row]
            self._announce(width & ~1, height)

    def expire(self):
        """Back to the test picture when no more pictures come"""
        with self.lock:
            if self.owner and time.monotonic() - self.seen > 1.5:
                self.owner = None
                self._announce(0, 0)

    def close(self):
        try:
            self.qmp.call("qom-set", path="/machine", property="camera-feed",
                          value="")
        except (RuntimeError, queue.Empty):
            pass                    # QEMU is gone, too


def video_encoder(codec, kbps):
    if codec == "VP8":
        return (f"vp8enc deadline=1 cpu-used=8 target-bitrate={kbps * 1000} "
                "keyframe-max-dist=3000 lag-in-frames=0 threads=4 "
                "error-resilient=default ! rtpvp8pay pt=96 mtu=1200 "
                "picture-id-mode=15-bit ! application/x-rtp,media=video,"
                "encoding-name=VP8,payload=96,clock-rate=90000")
    if Gst.ElementFactory.find("nvh264enc"):
        encoder = ("video/x-raw,format=NV12 ! nvh264enc preset=low-latency-hq "
                   "zerolatency=true rc-mode=cbr gop-size=-1 "
                   f"bitrate={kbps}")
    else:
        encoder = ("openh264enc usage-type=screen complexity=low "
                   f"gop-size=3000 bitrate={kbps * 1000}")
    return (f"{encoder} ! video/x-h264,profile=constrained-baseline "
            "! h264parse config-interval=-1 ! rtph264pay pt=96 mtu=1200 "
            "aggregate-mode=zero-latency ! application/x-rtp,media=video,"
            "encoding-name=H264,payload=96,clock-rate=90000,"
            "packetization-mode=(string)1")


def video_decoder(codec):
    if codec == "VP8":
        return ("rtpvp8depay request-keyframe=true wait-for-keyframe=true "
                "! vp8dec")
    # Cheap enough to leave the GPU alone
    decoder = "avdec_h264" if Gst.ElementFactory.find("avdec_h264") else \
              "openh264dec"
    return ("rtph264depay request-keyframe=true wait-for-keyframe=true "
            f"! h264parse ! {decoder}")


class Session:
    """One browser"""

    def __init__(self, server, codec):
        self.server = server
        self.codec = codec
        self.id = secrets.token_urlsafe(12)
        self.heard_from = time.monotonic()
        self.held = set()           # keys
        self.characters = set()     # held, too
        self.touching = None
        self.buttons = set()        # mouse buttons held
        self.offer = queue.Queue()
        self.size = None
        self.sound_time = 0
        self.open = False           # the data channel

        self.pipeline = Gst.parse_launch(
            "webrtcbin name=peer bundle-policy=max-bundle latency=20 "
            "appsrc name=video is-live=true do-timestamp=true format=time "
            "max-buffers=2 leaky-type=downstream ! videoconvert "
            f"! {video_encoder(codec, server.args.bitrate)} ! peer. "
            "appsrc name=sound is-live=true format=time "
            f"max-time=100000000 leaky-type=downstream caps={AUDIO_CAPS} "
            "! opusenc frame-size=10 bitrate=96000 "
            "audio-type=restricted-lowdelay ! rtpopuspay pt=97 "
            "! application/x-rtp,media=audio,encoding-name=OPUS,payload=97,"
            "clock-rate=48000,encoding-params=(string)2 ! peer.")
        self.peer = self.pipeline.get_by_name("peer")
        self.video = self.pipeline.get_by_name("video")
        self.sound = self.pipeline.get_by_name("sound")
        self.peer.connect("pad-added", self._incoming)
        self.peer.connect("notify::ice-gathering-state", self._gathering)
        self.peer.connect("notify::connection-state", self._state)
        bus = self.pipeline.get_bus()
        bus.add_signal_watch()
        bus.connect("message::error", self._error)

        # Both ways: the browser may add its camera and its microphone
        for i in range(2):
            self.peer.emit("get-transceiver", i).set_property(
                "direction",
                GstWebRTC.WebRTCRTPTransceiverDirection.SENDRECV)

        self.push_frame(server.display.frame)
        self.pipeline.set_state(Gst.State.PLAYING)
        self.channel = self.peer.emit("create-data-channel", "control", None)
        self.channel.connect("on-message-string", self._message)
        self.channel.connect("on-open", self._opened)
        promise = Gst.Promise.new_with_change_func(self._offer_created, None)
        self.peer.emit("create-offer", None, promise)

    def _offer_created(self, promise, _):
        reply = promise.get_reply()     # owns the offer
        self.peer.emit("set-local-description", reply.get_value("offer"),
                       Gst.Promise.new())

    def _gathering(self, peer, _):
        if peer.get_property("ice-gathering-state") == \
                GstWebRTC.WebRTCICEGatheringState.COMPLETE:
            # All addresses are in the offer, which saves a signalling channel
            self.offer.put(
                peer.get_property("local-description").sdp.as_text())

    def answer(self, text):
        result, sdp = GstSdp.SDPMessage.new_from_text(text)
        if result != GstSdp.SDPResult.OK:
            raise ValueError("bad session description")
        self.peer.emit(
            "set-remote-description",
            GstWebRTC.WebRTCSessionDescription.new(
                GstWebRTC.WebRTCSDPType.ANSWER, sdp), Gst.Promise.new())

    def _state(self, peer, _):
        state = peer.get_property("connection-state")
        states = GstWebRTC.WebRTCPeerConnectionState
        if state == states.CONNECTED:
            log(f"session {self.id[:4]}: connected")
            GLib.idle_add(self.refresh)
        elif state in (states.FAILED, states.CLOSED, states.DISCONNECTED):
            GLib.idle_add(self.server.end, self.id)

    def _error(self, bus, message):
        error, detail = message.parse_error()
        log(f"session {self.id[:4]}: {error.message} ({detail})")
        GLib.idle_add(self.server.end, self.id)

    def _opened(self, _):
        self.open = True
        GLib.idle_add(self.refresh)
        GLib.idle_add(self.tell, {"light": self.server.light,
                                  "camera": self.server.camera_in_use,
                                  "features": self.server.features,
                                  "rotation": self.server.rotation.rotation
                                  if self.server.rotation and
                                  self.server.rotation.rotation is not None
                                  else 0})

    def tell(self, message):
        if self.open:
            self.channel.emit("send-string", json.dumps(message))
        return False

    def refresh(self):
        self.push_frame(self.server.display.frame)
        return False

    def push_frame(self, frame):
        if not frame:
            return
        width, height, data = frame
        if self.size != (width, height):
            self.size = width, height
            self.video.set_property("caps", Gst.Caps.from_string(
                f"video/x-raw,format=BGRx,width={width},height={height},"
                "framerate=60/1,pixel-aspect-ratio=1/1"))
        self.video.emit("push-buffer", Gst.Buffer.new_wrapped(data))

    def push_sound(self, data):
        """Number the samples instead of stamping each piece on arrival, whose
        jitter would be audible. Start over after a pause."""
        clock = self.pipeline.get_clock()
        if not clock:
            return
        now = clock.get_time() - self.pipeline.get_base_time()
        if abs(now - self.sound_time) > 80 * Gst.MSECOND:
            self.sound_time = now
        buffer = Gst.Buffer.new_wrapped(data)
        buffer.pts = self.sound_time
        buffer.duration = len(data) // SAMPLE_BYTES * Gst.SECOND // 48000
        self.sound_time += buffer.duration
        self.sound.emit("push-buffer", buffer)

    def _incoming(self, peer, pad):
        """A browser's microphone or camera"""
        if pad.get_direction() != Gst.PadDirection.SRC:
            return
        caps = pad.get_current_caps() or pad.query_caps(None)
        if caps.get_structure(0).get_string("media") == "video":
            description, handler = (
                f"{video_decoder(self.codec)} ! videoconvert "
                "! video/x-raw,format=UYVY ! appsink name=out "
                "emit-signals=true sync=false max-buffers=1 drop=true",
                self._seen)
        else:
            description, handler = (
                "rtpopusdepay ! opusdec ! audioconvert ! audioresample "
                f"! {AUDIO_CAPS} ! appsink name=out emit-signals=true "
                "sync=false max-buffers=20 drop=true", self._heard)
        sink = Gst.parse_bin_from_description(description, True)
        sink.get_by_name("out").connect("new-sample", handler)
        self.pipeline.add(sink)
        sink.sync_state_with_parent()
        pad.link(sink.get_static_pad("sink"))

    def _heard(self, appsink):
        buffer = appsink.emit("pull-sample").get_buffer()
        self.server.display.hear(buffer.extract_dup(0, buffer.get_size()))
        return Gst.FlowReturn.OK

    def _seen(self, appsink):
        sample = appsink.emit("pull-sample")
        if not self.server.camera:
            return Gst.FlowReturn.OK
        buffer = sample.get_buffer()
        info = GstVideo.VideoInfo.new_from_caps(sample.get_caps())
        self.server.camera.show(self.id, info.width, info.height,
                                info.stride[0],
                                buffer.extract_dup(0, buffer.get_size()))
        return Gst.FlowReturn.OK

    def _message(self, channel, text):
        device = self.server.device
        self.heard_from = time.monotonic()
        try:
            message = json.loads(text)
            if "touch" in message:
                x, y, down = message["touch"]
                x, y = (min(max(float(v), 0), 1) for v in (x, y))
                self.touching = (x, y) if down else None
                device.touch(x, y, bool(down))
            elif "mouse" in message and self.server.profile["pointer"] == "mouse":
                dx, dy = (min(max(int(v), -500), 500) for v in message["mouse"][:2])
                device.mouse(dx, dy)
            elif "button" in message and \
                    self.server.profile["pointer"] == "mouse":
                name, down = message["button"]
                (self.buttons.add if down else self.buttons.discard)(name)
                device.button(str(name), bool(down))
            elif "motion" in message:
                values = [min(max(int(v), -9000), 9000)
                          for v in message["motion"][:3]]
                if self.server.rotation:
                    self.server.rotation.tilt(*values)
                elif self.server.profile.get("rotate") != "adb":
                    device.motion(*values)
            elif "rotate" in message and self.server.rotation:
                self.server.rotation.set(int(message["rotate"]))
            elif "key" in message:
                name, down = message["key"]
                if name in self.server.keys:
                    (self.held.add if down else self.held.discard)(name)
                    device.key(name, down)
            elif "character" in message and self.server.profile["keyboard"]:
                c, down = message["character"]
                (self.characters.add if down else self.characters.discard)(c)
                device.character(c, down)
            elif "text" in message and self.server.profile["keyboard"]:
                device.type(str(message["text"])[:200])
        except (ValueError, TypeError, AttributeError) as e:
            log(f"session {self.id[:4]}: bad message: {e}")

    def close(self):
        for c in self.characters:
            self.server.device.character(c, False)
        for name in self.held:
            self.server.device.key(name, False)
        if self.touching:
            self.server.device.touch(*self.touching, False)
        for name in self.buttons:
            self.server.device.button(name, False)
        self.pipeline.get_bus().remove_signal_watch()
        # Blocks until the streaming threads stop, which may wait for us
        thread = threading.Thread(target=self.pipeline.set_state,
                                  args=(Gst.State.NULL,), daemon=True)
        thread.start()
        return thread


class Handler(http.server.BaseHTTPRequestHandler):
    """The page, and the exchange of session descriptions:

    POST   /session?codec=H264      returns {"id": ..., "sdp": offer}
    POST   /session/ID              takes the answer
    DELETE /session/ID
    """
    timeout = 15
    server_version = "qemu-webrtc"
    sys_version = ""

    def setup(self):
        # Not in the accepting thread, where a silent client would block others
        self.request.settimeout(self.timeout)
        self.request = self.server.tls.wrap_socket(self.request,
                                                   server_side=True)
        super().setup()

    def log_message(self, *args):
        pass

    def _reply(self, status, body=b"", kind="text/plain; charset=utf-8"):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.end_headers()
        self.wfile.write(body)

    def _allowed(self):
        given = self.headers.get("Authorization", "").encode()
        wanted = ("Bearer " + self.server.bridge.key).encode()
        if hmac.compare_digest(given, wanted):
            return True
        self._reply(403, b"wrong key")
        return False

    def do_GET(self):
        if self.path.split("?")[0] != "/":
            self._reply(404)
            return
        with open(os.path.join(HERE, "index.html"), "rb") as f:
            page = f.read()
        profile = json.dumps(self.server.bridge.page_profile())
        # Inside a script element: "</" must not end it early
        page = page.replace(b"/*PROFILE*/null",
                            profile.replace("</", "<\\/").encode())
        self._reply(200, page, "text/html; charset=utf-8")

    def do_POST(self):
        if not self._allowed():
            return
        bridge = self.server.bridge
        size = int(self.headers.get("Content-Length", 0))
        if size > 65536:
            self._reply(413)
            return
        body = self.rfile.read(size).decode()
        path, _, query = self.path.partition("?")
        if path == "/session":
            session = bridge.run(bridge.begin,
                                 "VP8" if "VP8" in query else "H264")
            if not session:
                self._reply(503, b"too many sessions")
                return
            try:
                offer = session.offer.get(timeout=10)
            except queue.Empty:
                bridge.run(bridge.end, session.id)
                self._reply(500, b"no network addresses found")
                return
            self._reply(200, json.dumps({"id": session.id,
                                         "sdp": offer}).encode(),
                        "application/json")
            return
        session = bridge.sessions.get(path.removeprefix("/session/"))
        if not session:
            self._reply(404)
            return
        try:
            session.answer(body)
        except ValueError as e:
            self._reply(400, str(e).encode())
            return
        self._reply(204)

    def do_DELETE(self):
        if self._allowed():
            bridge = self.server.bridge
            bridge.run(bridge.end, self.path.removeprefix("/session/"))
            self._reply(204)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        # Scanners, and browsers that do not trust the certificate yet
        if not isinstance(sys.exc_info()[1], OSError):
            super().handle_error(request, client_address)


class Bridge:
    def __init__(self, args, qmp):
        self.args = args
        self.key = args.key or secrets.token_urlsafe(16)
        self.sessions = {}
        self.machine = qmp.call("qom-get", path="/machine", property="type")
        self.profile_name = args.device or profile_for_machine(self.machine)
        self.profile = PROFILES[self.profile_name]
        self.keys = set(self.profile["keys"])
        properties = {p["name"] for p in qmp.call("qom-list", path="/machine")}
        self.features = {
            "light": "light" in properties,
            "touch": self.profile.get("touch", False) or
                     any(m.get("absolute") for m in qmp.call("query-mice")),
            "camera": self.profile["camera"] and "camera-feed" in properties,
        }
        log(f"{self.machine}: {self.profile['name']} ({self.profile_name}), "
            + ", ".join(k for k, v in self.features.items() if v))
        self.device = Device(qmp, self.profile)
        self.rotation = None
        rotate = self.profile.get("rotate")
        serial = adb_forward(qmp) if rotate in ("adb", "sensor") \
            and shutil.which("adb") else None
        tell = lambda r: GLib.idle_add(self._tell, {"rotation": r})  # noqa
        if rotate == "adb" and serial:
            self.rotation = AdbRotation(serial, tell)
        elif rotate == "sensor":
            self.rotation = SensorRotation(self.device, serial, tell)
        self.features["rotate"] = self.rotation is not None
        self.display = Display(qmp)
        self.camera = Camera(qmp) if self.features["camera"] else None
        self.camera_in_use = 0      # 1: the main one, 2: the one in front
        self.display.on_frame = self._frame
        self.display.on_sound = self._sound
        self.last_frame = 0
        self.repeats = 0
        GLib.timeout_add(100, self._idle)
        self.light = [0, 0, 0]
        threading.Thread(target=self._watch_outputs, args=(qmp,),
                         daemon=True).start()

        self.http = Server((args.listen, args.port), Handler)
        self.http.bridge = self
        self.http.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.http.tls.load_cert_chain(*certificate())
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    @staticmethod
    def run(function, *args):
        """Call from another thread what belongs into the main loop"""
        done = queue.Queue()
        GLib.idle_add(lambda: done.put(function(*args)))
        return done.get(timeout=15)

    def begin(self, codec):
        if len(self.sessions) >= MAX_SESSIONS:
            return None
        session = Session(self, codec)
        self.sessions[session.id] = session
        return session

    def end(self, session_id):
        session = self.sessions.pop(session_id, None)
        if session:
            session.close()
            log(f"session {session_id[:4]}: ended")
        return False

    def page_profile(self):
        """What the page needs to know about the device"""
        page = {k: v for k, v in self.profile.items() if k != "keys"}
        page.update(self.features, id=self.profile_name)
        return page

    def close(self):
        for thread in [s.close() for s in self.sessions.values()]:
            thread.join(3)
        if self.camera:
            self.camera.close()

    def _frame(self, frame):
        self.last_frame = time.monotonic()
        self.repeats = 0
        for session in list(self.sessions.values()):
            session.push_frame(frame)

    def _sound(self, data):
        for session in list(self.sessions.values()):
            session.push_sound(data)

    def _watch_outputs(self, qmp):
        """The notification light, the vibrator and the cameras do not announce
        changes, and the light fades and blinks by itself. So ask often."""
        started, renew, buzzed = None, 0, None
        while True:
            time.sleep(0.05)
            if not self.sessions:
                started = buzzed = None
                continue
            try:
                color = qmp.call("qom-get", path="/machine",
                                 property="light") \
                    if self.features["light"] else [0, 0, 0]
                strength, total = (
                    qmp.call("qom-get", path="/machine/twl4030", property=name)
                    for name in ("vibration", "vibration-time")) \
                    if self.profile["vibration"] else (0, 0)
                camera = qmp.call("qom-get", path="/machine",
                                  property="camera-in-use") \
                    if self.features["camera"] else 0
            except RuntimeError:
                return              # QEMU is older than this
            except queue.Empty:
                continue
            levels = light_levels(color)
            if levels != self.light:
                self.light = levels
                GLib.idle_add(self._tell, {"light": levels})
            if camera != self.camera_in_use:
                self.camera_in_use = camera
                GLib.idle_add(self._tell, {"camera": camera})
            # A short pulse is told afterwards, with its exact length in ms. A
            # long one starts after a moment, in pieces that end by themselves
            # in case that the news of its end is delayed.
            now = time.monotonic()
            if strength:
                if started is None:
                    started, renew = now, now + 0.12
                elif now >= renew:
                    GLib.idle_add(self._tell, {"vibrate": 250})
                    renew = now + 0.15
            else:
                if started is not None and renew > started + 0.12:
                    GLib.idle_add(self._tell, {"vibrate": 0})
                elif buzzed is not None and total != buzzed:
                    GLib.idle_add(self._tell,
                                  {"vibrate": min(total - buzzed, 250)})
                started, buzzed = None, total

    def _tell(self, message):
        for session in list(self.sessions.values()):
            session.tell(message)
        return False

    def _idle(self):
        """Repeat a still picture: its quality improves, and so that late
        key frame requests get an answer"""
        now = time.monotonic()
        pause = 0.1 if self.repeats < 10 else 1
        if now - self.last_frame > pause and self.display.frame:
            self.last_frame = now
            self.repeats += 1
            for session in list(self.sessions.values()):
                session.refresh()
        if self.camera:
            self.camera.expire()
        for session in list(self.sessions.values()):
            if now - session.heard_from > SILENCE:
                self.end(session.id)
        return True


def light_levels(color):
    """The light as "#rrggbb" (as the N900 has it) or as [r, g, b]"""
    if isinstance(color, str):
        return list(bytes.fromhex(color.lstrip("#")[:6].ljust(6, "0")))
    return [min(max(int(v), 0), 255) for v in list(color)[:3]]


def certificate():
    """Create a self-signed certificate the first time"""
    folder = os.path.join(HERE, "certificate")
    cert, key = (os.path.join(folder, n) for n in ("cert.pem", "key.pem"))
    if not os.path.exists(cert):
        os.makedirs(folder, mode=0o700, exist_ok=True)
        names = ["DNS:localhost", "IP:127.0.0.1",
                 *(f"IP:{a}" for a in addresses())]
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt",
             "ec_paramgen_curve:prime256v1", "-nodes", "-days", "800",
             "-subj", "/CN=Emulated device", "-addext",
             "subjectAltName=" + ",".join(names), "-keyout", key, "-out", cert],
            check=True, stderr=subprocess.DEVNULL)
    return cert, key


def addresses():
    """IPv4 address that other devices can reach, if there is a network"""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("192.0.2.1", 9)) # sends nothing
            return [s.getsockname()[0]]
        except OSError:
            return []


def start_emulator(folder, launcher, extra, profile):
    path = os.path.join(folder, "qmp")
    sound = []
    if profile["audio"]:
        sound = ["-audiodev",
                 "dbus,id=web,out.frequency=48000,in.frequency=48000"]
        if profile["machine_audio"]:
            sound += ["-machine", "audiodev=web"]
    process = subprocess.Popen([
        *launcher,
        "-display", "dbus,p2p=yes" + (",audiodev=web" if sound else ""),
        *sound,
        "-qmp", f"unix:{path},server=on,wait=off", *extra])
    # A first start may build disks for a while
    for _ in range(36000 if launcher[0] != N900_RUN else 100):
        if os.path.exists(path):
            return process, path
        if process.poll() is not None:
            sys.exit("the emulator did not start")
        time.sleep(0.1)
    process.terminate()
    sys.exit("the emulator has no control socket")


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--listen", default="127.0.0.1", metavar="ADDRESS")
    parser.add_argument("--port", type=int, default=8443)
    parser.add_argument("--bitrate", type=int, default=8000, metavar="KBPS")
    parser.add_argument("--key", help="access key, default: a random one")
    parser.add_argument("--qmp", metavar="SOCKET",
                        help="attach to a running emulator")
    parser.add_argument("--device", choices=sorted(PROFILES),
                        help="layout of the page, instead of the one for "
                        "the emulated board")
    parser.add_argument("--config", metavar="FILE",
                        help="settings, as for run.sh and run.py (default: "
                        "CONFIG, or config.yml in maemo-qemu); the N900 "
                        "starts through run.sh, other boards through run.py")
    parser.add_argument("--qemu", metavar="PROGRAM",
                        help="start this QEMU (with the options after --) "
                        "instead")
    parser.add_argument("qemu_args", nargs="*", metavar="qemu",
                        help="more options for QEMU or run.sh")
    args = parser.parse_args()
    config = args.config or os.environ.get("CONFIG")
    if not config and os.path.exists(os.path.join(TOP, "config.yml")):
        config = os.path.join(TOP, "config.yml")
    board = machine_option(args.qemu_args)
    if not args.qemu and not config and board and board != "n900":
        sys.exit(f"-M {board}: say which QEMU to start with --qemu, or "
                 "give settings with --config")

    Gst.init(None)
    if not Gst.ElementFactory.find("nicesrc"):
        sys.exit("GStreamer's ICE plugin is missing: install gstreamer1.0-nice")

    folder = tempfile.mkdtemp(prefix="qemu-webrtc-")
    process = None
    loop = GLib.MainLoop()
    try:
        path = args.qmp
        if not path:
            if args.qemu:
                launcher = [args.qemu]
            elif config and board_to_start(config, board) != "n900":
                launcher = [sys.executable, os.path.join(TOP, "run.py"),
                            "--config", os.path.abspath(config), "--"]
            else:
                # run.sh reads the settings itself, as it always has
                if config:
                    os.environ["CONFIG"] = os.path.abspath(config)
                launcher = [N900_RUN]
            process, path = start_emulator(
                folder, launcher, args.qemu_args,
                PROFILES[args.device or board_to_start(config, board)])
        bridge = Bridge(args, Qmp(path))
        for sig in (signal.SIGINT, signal.SIGTERM):
            GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, sig, loop.quit)
        hosts = [args.listen]
        if args.listen == "0.0.0.0":
            hosts = addresses() or ["localhost"]
        for host in hosts:
            log(f"Open https://{host}:{args.port}/#{bridge.key}")
        loop.run()
        bridge.close()
    finally:
        if process:
            process.terminate()
            process.wait()
        shutil.rmtree(folder)


if __name__ == "__main__":
    main()
    # GStreamer's threads may still call into Python, which must not happen
    # while the interpreter shuts down
    sys.stderr.flush()
    os._exit(0)
