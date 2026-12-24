# CP4-Doorbell-Local: notes for agents

## What this is
Two small services added to an unmodified vendor image of a battery video doorbell:
`cp4-mqtt` (Home Assistant over MQTT) and `cp4-video` (live streams, talk, clip upload).
Linux boots on every wake and is powered off without notice when the camera sleeps.

The device is class E (event driven) of the fleet rules in
[HA-Device-Kit](https://github.com/SenMorgan/HA-Device-Kit), `docs/RULES.md`, sections 3-8 and 12.

## Layout
| Path | What |
|---|---|
| `src/common/version.h` | The one version number (`CP4_VERSION`) |
| `src/cp4-mqtt/contract.*` | Identity, topics, the discovery document |
| `src/cp4-mqtt/state.*`, `mqtt_codec.*`, `commands.*`, `wake_count.*`, `events.*` | Pure logic, host tested |
| `src/cp4-mqtt/platform*` | Every file, `/proc`, memory and clock access |
| `src/cp4-mqtt/cp4-mqtt.c` | Socket, boot sequence, loop |
| `src/cp4-video/` | Video service; not part of the MQTT contract |
| `tests/unit/`, `tests/scenario/` | Host tests: pure units; the real program against a fake broker and a fake file tree |
| `contract/` | Golden discovery documents and contract tests against Home Assistant core |
| `tools/`, `firmware/` | Image build, input checks, `initrun.sh` blocks |

## Private data
Everything device specific lives in `$CP4_PRIVATE` (default `~/cp4-local/keys`), outside the
repository. Never open, print or commit it. A built image contains secrets and vendor code and is
never published.

## Commands (Linux or WSL)
    make test            # unit, scenario and build-input tests
    make golden          # rewrite contract/discovery*.json
    ZIG=<path to zig> tools/build.sh bin     # ARM binaries only; full build: docs/BUILD.md
    python -m hakit_contract.lint contract                                   # Docker image of the kit
    docker run --rm -v "${PWD}:/work" -w /work hakit-contract:1.0.0 pytest contract -q

## Invariants
- `cp4-mqtt` only reads vendor memory, never holds sleep, never wakes the camera and never makes a
  wake longer.
- The services start after the vendor apps, in the background; they may fail without harming the UI.
- `tools/patch_initrun.py` anchors on exact lines of the vendor `initrun.sh`.
- Memory addresses are valid for one vendor build and guarded by its MD5.
- `unique_id`s and component keys are frozen from v5.0.0; `contract/discovery.json` is the
  reviewable record. The discovery document must fit `PKT_CAP`.
- Power can be cut at any instruction: a file is never read half written. A doorbell press is sent
  until acknowledged, on at most two connections: a duplicate is better than a lost press.
- LF line endings.

## Device handling
- About 99 network wakes a day, then the Wi-Fi module ignores wake packets. No polling, no stream
  "just to test". The camera is reachable only while awake.
- Flash only through Local Upgrade from the SD card. Bump `CP4_FW_VERSION` for every flash and keep
  the previous image for rollback.

## Working rules
- Conventional Commits; the author is the global git identity.
- The repository is public: every push is shown as a diff and approved first.
- No vendor-internal names in code, comments, documents or output; addresses and MD5s are fine.
  "EZVIZ" only where it already appears.
- Neutral, functional wording.
