# Changelog

The format follows [Keep a Changelog](https://keepachangelog.com/). Images up to
v4.11 are described in the commit history.

## [5.0.0] - unreleased

`cp4-mqtt` moves to the contract of the
[HA-Device-Kit](https://github.com/SenMorgan/HA-Device-Kit) fleet. `cp4-video` is
unchanged.

### Breaking
- Topics move from `cp4/<serial>/…` to `cp4-doorbell/…`; the client id is
  `cp4-doorbell`; the broker login is `cp4-doorbell`, its password file
  `mqtt.pass.cp4-doorbell`. `CP4_MQTT_USER` is no longer read.
- One discovery message for the device; every `unique_id` is new.
- The doorbell sends the event type `ring`, not `press`: Home Assistant requires it from
  2027.4 on. Accept both in automations before you flash.
- Motion is an `event` entity (`detected`) instead of a binary sensor.
- Values are keys of one JSON document, `cp4-doorbell/state`, which is not retained: a direct reader gets
  nothing until the next wake.
- Needs Home Assistant 2026.12.2 or newer.
- Attributes are gone: wake `source`/`time`; battery `status_code`, `source_code`,
  `updated`; counter `limit`, `remaining`, `prev`, `blocked_today`, `date_utc`.
- Vendor codes without a name are *unknown*; the option `unknown` is gone.
- `CP4_MQTT_HOST` must be an IPv4 address.

### Added
- `exp_aft`: 90 s for screen, talking and Wi-Fi signal, 7 days for the others.
- A last state document and `awake` `OFF` when the camera goes to sleep.
- The last clip-upload outcome is kept on the SD card for the next wakes.
- `CP4_INSTANCE` for a second camera.
- Host tests, contract tests and CI.

### Changed
- `awake` turns on after the first state document, a few seconds later than in v4.
- A wake event or doorbell press is sent again, once, on a new connection if the
  broker did not acknowledge it.
- Keys of values that were not read are left out of the state document; Home
  Assistant keeps the last value.

### Fixed
- A connection that stops answering is noticed and replaced.
- The build checks that the password file is one line of 1-127 bytes.
- Values are fresh when `awake` turns on; automations need no delay.
- `awake` turns off at sleep instead of about 15 s later.
- A host name in `device.env` is refused at build time (the camera cannot resolve it).
- An MQTT packet over 512 bytes no longer ends the service.
- An invalid command is answered with the current state.

### Migration
See [Upgrading from v4](docs/HOME-ASSISTANT.md#upgrading-from-v4).
