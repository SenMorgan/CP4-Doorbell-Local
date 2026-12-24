"""Layer 3: real Home Assistant core code reads discovery.json and expected.yaml of this
folder. The shared tests of ha-device-kit, and what is particular to this device."""

import json

from hakit_contract.lint import findings, lint
from hakit_contract.standard_tests import (  # noqa: F401
    test_availability,
    test_controls,
    test_discovery_change_then_state,
    test_entities_created_exactly,
    test_entity_metadata,
    test_events,
    test_null_gives_unknown,
    test_remove_device,
    test_same_payload_is_ignored,
    test_state_samples,
)

SCREEN = "binary_sensor.cp4_doorbell_screen"
TALKING = "binary_sensor.cp4_doorbell_talking"
WIFI = "sensor.cp4_doorbell_wi_fi_signal"
BATTERY = "sensor.cp4_doorbell_battery"
AWAKE = "binary_sensor.cp4_doorbell_awake"
WAKES = "sensor.cp4_doorbell_network_wakes_today"
LIVE = (SCREEN, TALKING, WIFI)
UPLOAD_KEYS = ("clip_upload", "last_clip")
UPLOAD = {"sensor.cp4_doorbell_clip_upload", "sensor.cp4_doorbell_last_clip"}


def no_upload(contract):
    """The document of a build without nas.conf, serial filled in like the full one."""
    raw = (contract.folder / "discovery-no-upload.json").read_text(encoding="utf-8").rstrip("\n")
    return raw.replace("############", "0123456789ab")


def lasting(contract):
    return [entity_id for entity_id, entry in contract.expected["entities"].items()
            if contract.expire_after_of(entry["key"]) == 604800]


async def test_lint_only_waived(contract):
    assert lint(contract) == []
    assert len(findings(contract)) == len(contract.waivers), findings(contract)


async def test_no_upload_differs_only_in_the_upload_components(contract):
    full, short = json.loads(contract.payload), json.loads(no_upload(contract))
    for key in UPLOAD_KEYS:
        del full["cmps"][key]
        assert short["cmps"].pop(key) == {"p": "sensor"}
    assert full == short


async def test_expiry_groups(ha_device):
    contract = ha_device.contract
    sample = contract.samples()[0]
    await ha_device.discover()
    await ha_device.publish(sample["topic"], sample["payload"])
    await ha_device.advance(89)
    assert ha_device.state(SCREEN) == "off"
    await ha_device.advance(2)
    assert [ha_device.state(e) for e in LIVE] == ["unavailable"] * 3
    assert ha_device.state(BATTERY) == "87"
    await ha_device.advance(604800 - 92)
    assert ha_device.state(BATTERY) == "87"
    await ha_device.advance(2)
    kept = lasting(contract)
    assert len(kept) == 10, kept
    assert {ha_device.state(e) for e in kept} == {"unavailable"}
    await ha_device.publish(sample["topic"], sample["payload"])
    for entity_id, value in sample["expect"].items():
        assert ha_device.state(entity_id) == value, entity_id


async def test_awake_follows_its_topic(ha_device):
    await ha_device.discover()
    await ha_device.publish("cp4-doorbell/awake/state", "ON", retain=True)
    assert ha_device.state(AWAKE) == "on"
    await ha_device.publish("cp4-doorbell/awake/state", "OFF")
    assert ha_device.state(AWAKE) == "off"
    await ha_device.advance(700000)
    assert ha_device.state(AWAKE) == "off"


async def test_network_wakes_reads_count(ha_device):
    await ha_device.discover()
    await ha_device.publish("cp4-doorbell/network_wakes_today/state",
                            '{"day":20811,"count":6,"prev":2}', retain=True)
    assert ha_device.state(WAKES) == "6"
    await ha_device.advance(700000)
    assert ha_device.state(WAKES) == "6"


async def test_fresh_install_without_upload(ha_device):
    await ha_device.discover(no_upload(ha_device.contract))
    created = ha_device.entity_ids()
    assert created == set(ha_device.contract.all_expected()) - UPLOAD
    assert len(created) == 18


async def test_removing_upload_removes_entities(ha_device):
    await ha_device.discover()
    assert len(ha_device.entity_ids()) == 20
    await ha_device.discover(no_upload(ha_device.contract))
    assert ha_device.entity_ids() == set(ha_device.contract.all_expected()) - UPLOAD


async def test_no_entity_id_contains_a_serial(ha_device):
    await ha_device.discover()
    assert not [e for e in ha_device.entity_ids() if "0123456789ab" in e]


async def test_unread_keys_keep_the_last_values(ha_device, caplog):
    """A state sent before the telemetry was read leaves the lasting keys out."""
    contract = ha_device.contract
    sample = contract.samples()[0]
    await ha_device.discover()
    await ha_device.publish(sample["topic"], sample["payload"])
    await ha_device.advance(600000)
    unread = '{"wake_reason":"network","screen":null,"wifi_signal":null,"talking":"OFF"}'
    await ha_device.publish(sample["topic"], unread)
    assert ha_device.state("sensor.cp4_doorbell_wake_reason") == "network"
    assert [ha_device.state(e) for e in (SCREEN, WIFI)] == ["unknown"] * 2
    await ha_device.advance(10000)          # past the expiry of the first message
    kept = [e for e in lasting(contract) if e != "sensor.cp4_doorbell_wake_reason"]
    assert len(kept) == 9, kept
    for entity_id in kept:
        assert ha_device.state(entity_id) == sample["expect"][entity_id], entity_id
    assert "Template variable" not in caplog.text
    assert "invalid option" not in caplog.text


async def test_unread_keys_on_a_new_install_are_unknown(ha_device, caplog):
    contract = ha_device.contract
    await ha_device.discover()
    await ha_device.publish(contract.samples()[0]["topic"],
                            '{"wake_reason":"network","screen":null,"wifi_signal":null,"talking":"OFF"}')
    for entity_id in lasting(contract):
        if entity_id != "sensor.cp4_doorbell_wake_reason":
            assert ha_device.state(entity_id) == "unknown", entity_id
    assert "Template variable" not in caplog.text
    assert "invalid option" not in caplog.text
