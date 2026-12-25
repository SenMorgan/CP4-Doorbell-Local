"""Runs the host build of cp4-mqtt against the fake broker and the fake file tree."""

import json
import os
import subprocess
import tempfile
import time
import unittest

from fake_broker import FakeBroker
from fake_camera import SERIAL, FakeCamera

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BINARY = os.environ.get("CP4_MQTT_BINARY", os.path.join(REPO, "build/host/cp4-mqtt"))

STATE = "cp4-doorbell/state"
AWAKE = "cp4-doorbell/awake/state"
DISCOVERY = "homeassistant/device/cp4_doorbell/config"
DOORBELL = "cp4-doorbell/doorbell/event"
HOME = "cp4-doorbell/home_button/event"
MOTION = "cp4-doorbell/motion/event"
COUNTER = "cp4-doorbell/network_wakes_today/state"
VOLUME = "cp4-doorbell/talk_volume"
THRESHOLD = "cp4-doorbell/talk_voice_threshold"
EVENTS = (DOORBELL, HOME, MOTION)
PRESS = '{"event_type":"press"}'
RING = '{"event_type":"ring"}'             # the type Home Assistant requires of a doorbell
KEYS = ["wake_reason", "battery", "temperature", "charging", "charger_connected", "power_source",
        "charge_state", "night_mode", "screen", "wifi_signal", "talking", "clip_upload", "last_clip"]


def golden(name):
    with open(os.path.join(REPO, "contract", name), encoding="utf-8") as f:
        return f.read().rstrip("\n").replace("############", SERIAL)


class ScenarioTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.process = None
        self.broker = None
        self.camera = None
        self.addCleanup(self._report)

    def _report(self):
        self.stop()

    def make_camera(self, wake_source, **kwargs):
        self.camera = FakeCamera(self._tmp.name, wake_source, **kwargs)
        return self.camera

    def make_broker(self, **kwargs):
        self.broker = FakeBroker(**kwargs)
        self.addCleanup(self.broker.close)
        return self.broker

    def start(self, port=None):
        self.log = tempfile.TemporaryFile()
        self.process = subprocess.Popen(
            [BINARY, "127.0.0.1", str(port or self.broker.port), "cp4-doorbell",
             self.camera.passfile, SERIAL],
            env=dict(os.environ, CP4_TEST_ROOT=self.camera.root),
            stdout=self.log, stderr=subprocess.STDOUT)

    def output(self):
        self.log.seek(0)
        return self.log.read().decode(errors="replace")

    def stop(self):
        """Ends the program; a sanitizer report fails the test."""
        if self.process is None:
            return
        process, self.process = self.process, None
        early = process.poll()
        if early is None:
            process.kill()
        process.wait()
        out = self.output()
        self.log.close()
        if "runtime error:" in out or "Sanitizer" in out:
            raise AssertionError(out)

    def exit_code(self, timeout=3.0):
        return self.process.wait(timeout)

    def running(self):
        return self.process.poll() is None

    def states(self):
        return [json.loads(p.payload) for p in self.broker.publishes(STATE)]

    def wait_state(self, predicate=lambda s: True, timeout=3.0):
        return self.broker.wait(lambda b: next((s for s in self.states() if predicate(s)), None), timeout)

    def wait_awake(self, value="ON", timeout=3.0):
        return self.broker.wait(
            lambda b: [p for p in b.publishes(AWAKE) if p.payload == value], timeout)

    def boot(self, wake_source, ready=True, broker=None, **camera):
        self.make_camera(wake_source, **camera)
        if ready:
            self.camera.ready()
        self.make_broker(**(broker or {}))
        self.start()

    def events(self):
        return [(p.topic, p.payload) for p in self.broker.publishes() if p.topic in EVENTS]

    def pause(self, seconds=0.2):
        time.sleep(seconds)
