# Changelog

The format follows [Keep a Changelog](https://keepachangelog.com/). Earlier images were never
released; they are described in the commit history.

## [5.0.0] - 2026-12-27

First release.

### Added
- `cp4-mqtt`: one device in Home Assistant through MQTT discovery, with event entities for doorbell
  (`ring`), Home button and motion, and one JSON state document, `cp4-doorbell/state`.
- The values are fresh when `awake` turns on; a last state document and `awake` `OFF` when the
  camera goes to sleep.
- Screen, talking and Wi-Fi signal become unavailable 90 s after the last message, battery and
  the other values of the state document after 7 days.
- A wake event or doorbell press that the broker did not acknowledge is sent once more on a new
  connection.
- `cp4-video`: live streams over HTTP, two-way audio and optional upload of event clips to an FTP
  server. The outcome of the last upload is kept on the SD card for the next wakes.
- `CP4_INSTANCE` for a second camera.
- An image build that checks its inputs and keeps the vendor file modes.
- Host tests, contract tests against Home Assistant core and CI.

Needs Home Assistant 2026.12.2 or newer.
