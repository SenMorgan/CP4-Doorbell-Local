from common import THRESHOLD, VOLUME, ScenarioTest


class Commands(ScenarioTest):
    def values(self, key):
        return [(p.payload, p.retain) for p in self.broker.publishes(key + "/state")]

    def test_retained_commands_applied(self):
        self.boot(4, broker=dict(retained={VOLUME + "/set": "75", THRESHOLD + "/set": "-50"}))
        self.wait_awake()
        self.broker.wait_publish(THRESHOLD + "/state")
        self.pause(0.25)                                  # past the default time
        self.assertEqual([("75", True)], self.values(VOLUME))
        self.assertEqual([("-50", True)], self.values(THRESHOLD))
        self.assertEqual("75\n", self.camera.read("tmp/cp4-talk-volume"))
        self.assertEqual("-50\n", self.camera.read("tmp/cp4-talk-vad"))

    def test_defaults_without_retained_command(self):
        self.boot(4)
        self.broker.wait_publish(VOLUME + "/state")
        self.broker.wait_publish(THRESHOLD + "/state")
        self.assertEqual([("60", True)], self.values(VOLUME))
        self.assertEqual([("-42", True)], self.values(THRESHOLD))
        self.assertIsNone(self.camera.read("tmp/cp4-talk-volume"))

    def test_invalid_command_republishes_state(self):
        self.boot(4, broker=dict(retained={VOLUME + "/set": "75"}))
        self.broker.wait_publish(VOLUME + "/state")
        self.broker.publish(VOLUME + "/set", "250")
        self.broker.wait_publish(VOLUME + "/state", 2)
        self.assertEqual([("75", True), ("75", True)], self.values(VOLUME))
        self.assertEqual("75\n", self.camera.read("tmp/cp4-talk-volume"))

    def test_invalid_retained_command_leaves_the_default(self):
        self.boot(4, broker=dict(retained={VOLUME + "/set": "loud"}))
        self.broker.wait_publish(VOLUME + "/state")
        self.pause(0.1)
        self.assertEqual([("60", True)], self.values(VOLUME))

    def test_cleared_command_is_ignored(self):
        self.boot(4, broker=dict(retained={VOLUME + "/set": "75"}))
        self.broker.wait_publish(VOLUME + "/state")
        self.broker.publish(VOLUME + "/set", "")
        self.pause()
        self.assertEqual(1, len(self.values(VOLUME)))
        self.assertEqual("75\n", self.camera.read("tmp/cp4-talk-volume"))
