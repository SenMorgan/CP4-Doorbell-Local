"""A file tree that looks to cp4-mqtt like the camera's Linux."""

import os
import shutil
import struct
import time

HERE = os.path.dirname(os.path.abspath(__file__))

# The addresses cp4-mqtt reads.
BAT = 0x670454
BAT_TS = 0x5EB768
BELL_COUNT = 0x6161B8
DAY_NIGHT = 0x5EB490
SCREEN = 0x6162C8
WIFI = 0x616E3C
RING_TIME = 0x6161B4
SCREEN_OFF = 0x6162D4
SLEEPING = 0x670BD0
MEM_SIZE = 0x680000

SERIAL = "TEST12345"


class FakeCamera:
    def __init__(self, root, wake_source, nas_conf=False, other_build=False):
        self.root = root
        for d in ("proc/123", "tmp", "dav/cp4", "mnt/mmc01"):
            os.makedirs(self.path(d), exist_ok=True)
        self.write("proc/cmdline", "console=ttyS0 WAKEUP_SOURCE=%d quiet\n" % wake_source)
        self.uptime(10)
        self.write("proc/123/cmdline", "/dav/ezapp\0")
        shutil.copy(os.path.join(HERE, "fake_vendor_exe"), self.path("proc/123/exe"))
        if other_build:
            self.write("proc/123/exe", "some other build\n")
        with open(self.path("proc/123/mem"), "wb") as f:
            f.truncate(MEM_SIZE)
        self.set_word(BAT_TS, -1)                       # no battery poll yet
        if nas_conf:
            self.write("dav/cp4/nas.conf", "host=10.0.0.2\n")
        self.passfile = self.path("dav/cp4/mqtt.pass")
        self.write("dav/cp4/mqtt.pass", "test-password\n")

    def path(self, relative):
        return os.path.join(self.root, relative)

    def write(self, relative, text):
        tmp = self.path(relative) + ".tmp~"
        with open(tmp, "w", newline="") as f:
            f.write(text)
        os.replace(tmp, self.path(relative))

    def read(self, relative):
        try:
            with open(self.path(relative), newline="") as f:
                return f.read()
        except FileNotFoundError:
            return None

    def uptime(self, seconds):
        self.write("proc/uptime", "%.2f 0.00\n" % seconds)

    def set_word(self, address, value):
        with open(self.path("proc/123/mem"), "r+b") as f:
            f.seek(address)
            f.write(struct.pack("<i", value))

    def ready(self):
        """What the vendor app holds a few seconds into a quiet wake."""
        for i, value in enumerate((87, 0, 2, 21)):      # level, charge, source, temperature
            self.set_word(BAT + 4 * i, value)
        self.set_word(SCREEN, 0)                        # never on since boot
        self.set_word(WIFI, 72)
        self.set_word(DAY_NIGHT, 1)
        self.set_word(BAT_TS, int(time.time()))
