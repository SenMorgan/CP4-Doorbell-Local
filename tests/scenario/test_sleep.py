import json

from common import AWAKE, DOORBELL, HOME, PRESS, STATE, ScenarioTest
from fake_camera import BELL_COUNT, SCREEN, SCREEN_OFF, SLEEPING, WIFI


class Awake(ScenarioTest):
    def test_doorbell_press_while_awake(self):
        self.boot(4)
        self.wait_awake()
        self.camera.set_word(BELL_COUNT, 1)
        event = self.broker.wait_publish(DOORBELL)[0]
        self.assertEqual((PRESS, 1, False), (event.payload, event.qos, event.retain))
        self.pause()
        self.assertEqual(1, len(self.broker.publishes(DOORBELL)))
        self.assertEqual("1\n", self.camera.read("tmp/cp4-mqtt.bell-sent"))

    def test_home_button_turns_the_screen_off(self):
        self.boot(1)
        self.wait_awake()
        self.camera.set_word(SCREEN, 1)
        self.wait_state(lambda s: s["screen"] == "ON")
        self.camera.set_word(SCREEN_OFF, 1)
        self.broker.wait_publish(HOME, 2)                 # the wake press and this one

    def test_state_on_change_and_heartbeat(self):
        self.boot(4)
        self.wait_awake()
        count = len(self.broker.publishes(STATE))
        self.camera.set_word(WIFI, 72)
        self.camera.set_word(SCREEN, 1)
        changed = self.broker.wait_publish(STATE, count + 1)[count]
        self.assertEqual("ON", json.loads(changed.payload)["screen"])
        beat = self.broker.wait(lambda b: b.publishes(STATE)[count + 1:])[0]
        self.assertAlmostEqual(0.3, beat.time - changed.time, delta=0.12)

    def test_sleep_flag_publishes_final_state_then_off(self):
        self.boot(4)
        self.wait_awake()
        self.camera.set_word(SLEEPING, 1)
        off = self.wait_awake("OFF")[0]
        self.assertTrue(off.retain)
        last = self.broker.publishes(STATE)[-1]
        self.assertLess(self.broker.packets.index(last), self.broker.packets.index(off))
        document = json.loads(last.payload)
        self.assertEqual((None, None, None, 87), (document["screen"], document["wifi_signal"],
                                                  document["talking"], document["battery"]))
        count = len(self.broker.publishes(STATE))
        self.pause(0.7)
        self.assertEqual(count, len(self.broker.publishes(STATE)))
        self.assertEqual(["ON", "OFF"], [p.payload for p in self.broker.publishes(AWAKE)])

    def test_press_while_going_to_sleep_is_still_sent(self):
        self.boot(4)
        self.wait_awake()
        self.camera.set_word(SLEEPING, 1)
        self.wait_awake("OFF")
        self.camera.set_word(BELL_COUNT, 1)
        self.broker.wait_publish(DOORBELL)

    def test_sleep_before_the_telemetry_keeps_the_last_values(self):
        self.make_camera(4)
        self.camera.ready()
        self.camera.set_word(SLEEPING, 1)
        self.make_broker()
        self.start()
        self.wait_awake("OFF")
        self.assertEqual(["wake_reason", "screen", "wifi_signal", "talking"], list(self.states()[0]))

    def test_restart_while_going_to_sleep_stays_off(self):
        self.make_camera(4)
        self.camera.ready()
        self.camera.set_word(SLEEPING, 1)
        self.make_broker()
        self.start()
        self.wait_awake("OFF")
        self.pause(0.8)
        self.assertEqual(["OFF"], [p.payload for p in self.broker.publishes(AWAKE)])
        self.assertEqual(1, len(self.broker.publishes(STATE)))
