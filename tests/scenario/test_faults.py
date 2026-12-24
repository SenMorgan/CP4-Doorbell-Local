import socket
import struct
import time

from common import AWAKE, COUNTER, DISCOVERY, DOORBELL, STATE, VOLUME, ScenarioTest
from fake_broker import publish_packet
from fake_camera import BELL_COUNT


class Faults(ScenarioTest):
    def restart(self, **broker):
        self.stop()
        self.make_broker(**broker)
        self.start()

    def test_puback_timeout_exits_and_retries_once(self):
        self.boot(2, broker=dict(withhold_puback_for=DOORBELL))
        start = time.monotonic()
        self.assertEqual(1, self.exit_code())
        self.assertLess(time.monotonic() - start, 1.0)
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))
        self.assertEqual([], self.broker.publishes(DISCOVERY))
        self.restart(withhold_puback_for=DOORBELL)
        self.assertEqual(1, self.exit_code())
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))
        self.restart()
        self.wait_awake()
        self.assertEqual([], self.broker.publishes(DOORBELL))

    def test_broker_closes_during_discovery_exits_nonzero(self):
        self.boot(4, broker=dict(close_after_bytes_of=(DISCOVERY, 1000)))
        self.assertEqual(1, self.exit_code())
        self.assertEqual([], self.broker.publishes(DISCOVERY) + self.broker.publishes(AWAKE))

    def test_connection_lost_while_awake_exits(self):
        self.boot(4)
        self.wait_awake()
        self.broker.drop()
        self.assertEqual(1, self.exit_code())

    def test_presses_while_disconnected_are_sent_once_after_restart(self):
        self.boot(4)
        self.wait_awake()
        self.broker.drop()
        self.assertEqual(1, self.exit_code())
        self.camera.set_word(BELL_COUNT, 2)
        self.restart()
        self.broker.wait_publish(DOORBELL, 2)
        self.broker.wait(lambda b: self.camera.read("tmp/cp4-mqtt.bell-sent") == "2\n")
        self.restart()
        self.wait_awake()
        self.pause()
        self.assertEqual([], self.broker.publishes(DOORBELL))

    def press_without_puback(self):
        self.broker.withhold = DOORBELL
        self.camera.set_word(BELL_COUNT, 1)
        self.assertEqual(1, self.exit_code())
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))

    def test_press_without_puback_is_sent_again_on_a_new_connection(self):
        self.boot(4)
        self.wait_awake()
        self.press_without_puback()
        self.assertIsNone(self.camera.read("tmp/cp4-mqtt.bell-sent"))
        self.restart()
        self.broker.wait_publish(DOORBELL)
        self.wait_awake()
        self.pause()
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))
        self.assertEqual("1\n", self.camera.read("tmp/cp4-mqtt.bell-sent"))

    def test_press_is_given_up_after_two_connections(self):
        self.boot(4)
        self.wait_awake()
        self.press_without_puback()
        self.restart(withhold_puback_for=DOORBELL)
        self.assertEqual(1, self.exit_code())
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))
        self.restart()
        self.wait_awake()
        self.pause()
        self.assertEqual([], self.broker.publishes(DOORBELL))
        self.camera.set_word(BELL_COUNT, 2)               # a later press has its own tries
        self.broker.wait_publish(DOORBELL)

    def test_silent_connection_is_noticed_by_the_missing_pingresp(self):
        self.boot(4)
        self.wait_awake()
        self.pause(0.8)                                   # answered pings keep it alive
        self.assertTrue(self.running())
        self.assertTrue([p for p in self.broker.packets if p.kind == "PINGREQ"])
        start = time.monotonic()
        self.broker.mute_ping = True
        self.assertEqual(1, self.exit_code())
        self.assertLess(time.monotonic() - start, 1.0)

    def test_connack_refused_exits_without_retry(self):
        self.boot(2, broker=dict(connack_code=5))
        self.assertEqual(1, self.exit_code())
        self.assertEqual(["CONNECT"], [p.kind for p in self.broker.packets])

    def test_oversized_inbound_packet_is_drained(self):
        self.boot(4)
        self.wait_awake()
        self.broker.wait_publish(VOLUME + "/state")
        self.broker.send_raw(publish_packet(VOLUME + "/set", b"9" * 2000))
        self.broker.send_raw(publish_packet("cp4-doorbell/other", b"x" * 20000))
        self.broker.publish(VOLUME + "/set", "80")
        self.broker.wait(lambda b: [p for p in b.publishes(VOLUME + "/state") if p.payload == "80"])
        self.assertTrue(self.running())

    def test_broker_down_gives_up_after_retries(self):
        self.make_camera(2)
        with socket.socket() as s:                        # a port nobody listens on
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
            self.start(port=port)
            self.assertEqual(1, self.exit_code())
        self.assertIsNone(self.camera.read("tmp/cp4-mqtt.event-tries"))
        self.assertIn("broker unreachable", self.output())

    def test_garbage_counter_restarts_at_one(self):
        self.boot(3, broker=dict(retained={COUNTER: "garbage" * 100}))
        counter = self.broker.wait_publish(COUNTER)[0]
        self.assertIn('"count":1,', counter.payload)
        self.assertTrue(self.running())
