import json
import time

from common import (AWAKE, COUNTER, DISCOVERY, DOORBELL, HOME, KEYS, MOTION, PRESS, RING, STATE,
                    THRESHOLD, VOLUME, ScenarioTest, golden)
from fake_camera import BAT_TS, SERIAL


class Boot(ScenarioTest):
    def test_doorbell_wake_order(self):
        self.boot(2)
        self.wait_awake()
        self.assertEqual(dict(client_id="cp4-doorbell", user="cp4-doorbell", password="test-password",
                              will_topic=AWAKE, will_payload="OFF", will_qos=1, will_retain=True,
                              keepalive=10), self.broker.connect)
        order = [(p.kind, p.topic) for p in self.broker.packets]
        self.assertEqual([("CONNECT", None), ("PUBLISH", DOORBELL), ("PUBLISH", DISCOVERY),
                          ("SUBSCRIBE", VOLUME + "/set"), ("SUBSCRIBE", THRESHOLD + "/set"),
                          ("PUBLISH", STATE), ("PUBLISH", AWAKE)],
                         [o for o in order if o[1] not in (VOLUME + "/state", THRESHOLD + "/state")][:7])
        event, discovery, state, awake = (self.broker.publishes(t)[0]
                                          for t in (DOORBELL, DISCOVERY, STATE, AWAKE))
        self.assertEqual((RING, 1, False), (event.payload, event.qos, event.retain))
        self.assertEqual((golden("discovery-no-upload.json"), 0, True),
                         (discovery.payload, discovery.qos, discovery.retain))
        document = json.loads(state.payload)
        self.assertEqual(KEYS[:-2], list(document))     # nothing uploaded yet
        self.assertEqual(("doorbell", 87, 21), (document["wake_reason"], document["battery"],
                                                document["temperature"]))
        self.assertEqual((False, 0), (state.retain, state.qos))
        self.assertEqual(("ON", True), (awake.payload, awake.retain))
        allowed = {DOORBELL, DISCOVERY, STATE, AWAKE, VOLUME + "/state", THRESHOLD + "/state"}
        self.assertLessEqual({p.topic for p in self.broker.publishes()}, allowed)

    def test_motion_wake_sends_detected(self):
        self.boot(4)
        self.wait_awake()
        self.assertEqual([(MOTION, '{"event_type":"detected"}')], self.events())

    def test_home_wake_sends_press(self):
        self.boot(1)
        self.wait_awake()
        self.assertEqual([(HOME, PRESS)], self.events())

    def test_network_wake_counts_and_sends_no_event(self):
        today = int(time.time() // 86400)
        self.boot(3, broker=dict(retained={COUNTER: '{"day":%d,"count":5,"prev":2}' % today}))
        self.wait_awake()
        (counter,) = self.broker.publishes(COUNTER)
        self.assertEqual(('{"day":%d,"count":6,"prev":2}' % today, 1, True),
                         (counter.payload, counter.qos, counter.retain))
        kinds = [p.kind for p in self.broker.packets if p.topic == COUNTER]
        self.assertEqual(["SUBSCRIBE", "UNSUBSCRIBE", "PUBLISH"], kinds)
        self.assertEqual([], self.events())

    def test_first_network_wake_of_a_fresh_broker(self):
        self.boot(3)
        counter = self.broker.wait_publish(COUNTER)[0]
        self.assertEqual(1, json.loads(counter.payload)["count"])

    def test_counter_is_not_overwritten_when_it_could_not_be_read(self):
        self.boot(3, broker=dict(silent_subscribe=COUNTER))
        self.wait_awake(timeout=6)
        self.assertEqual([], self.broker.publishes(COUNTER))

    def test_restart_in_same_boot_does_not_repeat_event(self):
        self.boot(2)
        self.wait_awake()
        self.stop()
        self.make_broker()
        self.start()
        self.wait_awake()
        self.assertEqual([], self.events())
        self.assertEqual(1, len(self.broker.publishes(DISCOVERY)))
        self.assertEqual(1, len(self.broker.publishes(STATE)[:1]))

    def test_first_state_waits_for_telemetry(self):
        self.boot(4, ready=False)
        self.broker.wait_publish(MOTION)
        self.pause(0.3)
        self.assertEqual([], self.broker.publishes(STATE) + self.broker.publishes(AWAKE))
        self.camera.ready()
        self.wait_awake()
        topics = [p.topic for p in self.broker.publishes() if p.topic in (STATE, AWAKE)]
        self.assertEqual([STATE, AWAKE], topics[:2])
        self.assertEqual(87, self.states()[0]["battery"])

    def test_first_state_deadline_leaves_unread_keys_out(self):
        self.boot(4, ready=False)
        self.wait_awake()
        first = self.broker.publishes(STATE)[0]
        connect = self.broker.packets[0]
        self.assertGreater(first.time - connect.time, 0.55)
        self.assertLess(first.time - connect.time, 1.2)
        document = json.loads(first.payload)
        self.assertEqual(["wake_reason", "night_mode", "screen", "wifi_signal", "talking"], list(document))
        self.assertIn("missing: battery wifi_signal", self.output())

    def test_unverified_build_reports_wake_reason_only(self):
        self.boot(4, other_build=True)
        self.wait_awake()
        first = self.broker.publishes(STATE)[0]
        self.assertLess(first.time - self.broker.packets[0].time, 0.45)
        document = json.loads(first.payload)
        self.assertEqual("motion", document.pop("wake_reason"))
        self.assertEqual("OFF", document.pop("talking"))
        self.assertEqual({None}, set(document.values()))

    def test_state_does_not_follow_discovery_at_once(self):
        self.boot(4)
        self.wait_awake()
        gap = self.broker.publishes(STATE)[0].time - self.broker.publishes(DISCOVERY)[0].time
        self.assertGreater(gap, 0.045)                    # DISCOVERY_SETTLE_MS of the test build

    def test_with_nas_conf_uses_full_discovery(self):
        self.boot(4, nas_conf=True)
        self.wait_awake()
        self.assertEqual(golden("discovery.json"), self.broker.publishes(DISCOVERY)[0].payload)
        self.assertIn('"sn":"%s"' % SERIAL, self.broker.publishes(DISCOVERY)[0].payload)

    def test_upload_status_persisted_and_restored(self):
        clip = "2026-12-18/075150.ts"
        self.make_camera(4, nas_conf=True)
        self.camera.ready()
        self.camera.write("tmp/cp4-upload", "ok %s\n" % clip)
        self.make_broker()
        self.start()
        self.wait_state(lambda s: s["clip_upload"] == "ok" and s["last_clip"] == clip)
        self.broker.wait(lambda b: self.camera.read("mnt/mmc01/cp4-mqtt.upload") == "ok %s\n" % clip)
        self.camera.write("tmp/cp4-upload", "unreachable\n")
        self.broker.wait(lambda b: self.camera.read("mnt/mmc01/cp4-mqtt.upload")
                         == "unreachable %s\n" % clip)
        self.stop()
        import os
        os.remove(self.camera.path("tmp/cp4-upload"))
        self.make_broker()
        self.start()
        first = self.wait_state()
        self.assertEqual(("unreachable", clip), (first["clip_upload"], first["last_clip"]))

    def test_upload_status_survives_torn_write(self):
        for name, content in (("cp4-mqtt.upload", "ok 2026-12-18/0751"),
                              ("cp4-mqtt.upload.new", "ok 2026-12-18/075150.ts\n")):
            with self.subTest(name):
                self.make_camera(4, nas_conf=True)
                self.camera.ready()
                self.camera.write("mnt/mmc01/" + name, content)
                self.make_broker()
                self.start()
                first = self.wait_state()
                self.assertEqual(set(), {"clip_upload", "last_clip"} & set(first))
                self.assertTrue(self.running())
                self.stop()
                import os
                os.remove(self.camera.path("mnt/mmc01/" + name))

    def test_without_nas_conf_there_are_no_upload_keys(self):
        self.make_camera(4)
        self.camera.ready()
        self.camera.write("mnt/mmc01/cp4-mqtt.upload", "ok 2026-12-18/075150.ts\n")
        self.make_broker()
        self.start()
        first = self.wait_state()
        self.assertEqual(set(), {"clip_upload", "last_clip"} & set(first))

    def test_memory_without_a_battery_poll_has_no_battery_keys(self):
        self.boot(4)
        self.camera.set_word(BAT_TS, -1)
        first = self.wait_state()
        self.assertNotIn("battery", first)
