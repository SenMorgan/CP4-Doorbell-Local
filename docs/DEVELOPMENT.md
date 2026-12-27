# Development

## Tests

`make test` runs the host tests (gcc with sanitizers, Python 3): the pure units, the
real `cp4-mqtt` against a scripted broker and a fake file tree, and the input checks.
The contract tests against Home Assistant core come from
[HA-Device-Kit](https://github.com/SenMorgan/HA-Device-Kit) `v1.0.0`:

```sh
docker build -t hakit-contract:1.0.0 <HA-Device-Kit>/contract
docker run --rm -v "${PWD}:/work" -w /work hakit-contract:1.0.0 pytest contract -q
```

They run on Linux or WSL, without a camera or a broker.

## Repository layout

| Path | What |
|---|---|
| `src/cp4-mqtt/` | MQTT reporter (C, static, no dependencies) |
| `src/common/` | The project version |
| `tests/`, `contract/` | Host tests; discovery documents and Home Assistant contract tests |
| `src/cp4-video/` | HTTP MPEG-TS server, PS→TS remux, sub-stream decryption with the camera's own key (the camera keeps that stream encrypted in its memory), talk to the outdoor speaker; `*_selftest.c` are offline checks on recorded PS files |
| `firmware/` | Blocks inserted into app0 `initrun.sh`, `inetd.conf` for optional SSH |
| `tools/build.sh` | Builds the binaries and the flashable `.dav` image; `tools/check_env.sh` checks your private folder |
| `tools/cp4_sub_codec.sh` | Optional, runs on the camera: switch the 720p sub stream between H.265 and H.264 |
| `ha/` | go2rtc example, the on-demand stream script and the two-way audio script for Home Assistant |
| `docs/` | [Build and flash](BUILD.md), [Home Assistant](HOME-ASSISTANT.md), [How it works](HOW-IT-WORKS.md), [Security](SECURITY.md), this page |

## Hardware checklist

What only the device can show, checked by hand after a flash. None of these steps
needs an extra network wake, except where it says so.

| # | Check | Expected |
|---|---|---|
| 1 | Press the doorbell while the camera sleeps | Exactly one `doorbell` `ring` event; the chime plays |
| 2 | Press it again while awake | One more event per press |
| 3 | Home button: from sleep, to turn the screen off, to turn it on | One `home_button` event each; none when the screen times out |
| 4 | Walk past (PIR) | One `motion` event; `wake_reason` `motion` |
| 5 | Open the stream once (one network wake) | No event; `wake_reason` `network`; the counter +1 |
| 6 | Watch `cp4-doorbell/#` during a wake | Event, discovery, state, `awake/state ON`; `state` is not retained |
| 7 | Let the camera go to sleep | `awake` `off` within about 2 s of the screen going dark; `screen`, `talking`, Wi-Fi *unknown*, *unavailable* at most 90 s later |
| 8 | Move "Talk volume" while asleep | Shown at once; echoed on `talk_volume/state` at the next wake; audible in a talk session |
| 9 | Publish `250` to `talk_volume/set` during a wake | The state is published again with the old value |
| 10 | With `nas.conf`: an event with a clip | `clip_upload` `ok` and the clip name, also at the next wake |
| 11 | Restart Home Assistant while the camera sleeps | `awake` `off`, numbers and counter at once; recent sensor values restored |
| 12 | Stop the broker for 10 minutes across one wake | The camera sleeps as usual; the next wake reports normally |
| 13 | Time ten motion wakes from the broker log | The median is not more than 2 s above the previous version |
| 14 | Read `/tmp/cp4-mqtt.log` over SSH during a wake | `first state after <ms> ms, missing: none` |
