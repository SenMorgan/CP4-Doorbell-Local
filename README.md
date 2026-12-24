# CP4-Doorbell-Local

Run an **EZVIZ CP4** battery video doorbell (peephole camera) fully locally with
**Home Assistant**: no vendor cloud, no app account. A custom app0 image adds two
small services to the vendor firmware. The vendor programs are not modified:
the build only patches `initrun.sh` to start the services, removes the
factory test tool `t1` to make room and, if you enable it, adds a key-only
SSH server:

- **cp4-mqtt**: reports the doorbell to Home Assistant over MQTT with
  auto-discovery: doorbell, Home button and motion events, wake reason,
  battery, temperature, charging, Wi-Fi signal, night mode, screen state and
  a daily network-wake counter; talk state, volume and voice threshold.
- **cp4-video**: serves the camera's live streams over HTTP as MPEG-TS
  (main 1728×1080 HEVC + AAC, sub 1280×720), protected by an access key.
  go2rtc consumes them natively: no transcoding. It also plays audio from
  Home Assistant on the outdoor speaker (two-way audio through the go2rtc
  backchannel, half duplex by voice level). Optionally it uploads every
  event clip the camera records on its SD card to an FTP server (a NAS),
  as MPEG-TS, while the camera is awake after the event anyway.

The vendor apps (`ezapp`, `ezdsp`) stay byte-for-byte unchanged. Both
services only **read** their memory, with two exceptions in `cp4-video`:
- it holds a single word in `ezapp` that keeps the camera from going to
  sleep: while a stream is being watched, audio is playing or a clip is being
  uploaded, and for about 10 s after `cp4-video` itself starts. It then sets
  the word back to its normal value;
- during a talk session it switches `ezdsp`'s two talk flags and the speaker
  amplifier, and writes the audio into `ezdsp`'s talk ring. Everything is
  switched back when the session ends.

The optional
`tools/cp4_sub_codec.sh` is the one tool that writes a setting. The services
start after the vendor apps, in the background (only the optional SSH server
starts before them). If they fail, the camera still works as before.

> **Not affiliated with, endorsed or sponsored by EZVIZ or Hikvision.**
> "EZVIZ" and "CP4" are used only to name the device this project is for.
> EZVIZ and Hikvision are trademarks of their respective owners; the vendor
> firmware remains their property. Flashing custom firmware is at your own
> risk and may void your warranty. Only do this to a device you own.

## Status

Used daily on one doorbell. Tested **only** with this firmware:

| | |
|---|---|
| Model | CS-CP4-R100-6E2WPFBS |
| Firmware | V5.3.3 build 251118 |
| `ezapp` MD5 | `8a4f3c1bf4f850318a17fae01305c20b` |
| `ezdsp` MD5 | `6a4e282615eca3fe7f8cd06170e10562` |

Memory addresses depend on the build. Both services check these MD5s before
touching vendor memory: on any other build `cp4-mqtt` reports only the wake
reason, and `cp4-video` refuses to start (it checks `ezdsp` when the sub
stream or talking is requested). Porting to another build means
finding the addresses again.

## Getting started

1. **Check the camera.** The model is on its label, and the touchscreen
   settings show the firmware version (`5.3.3`). The exact build is checked by
   the services themselves: on any other build they stay passive, as described
   above.
2. **Network.** Join the camera to Wi-Fi from its touchscreen. Give it a
   fixed address with a DHCP reservation on your router: Home Assistant
   connects to it by address. The camera must reach your MQTT broker (TCP
   1883 by default). Home Assistant must reach the camera on TCP 8080 and UDP 50161
   (wake).
3. **Obtain the official firmware package for your own camera** (a `.dav`
   file of the build above). This project does not provide it. One documented
   way is in the cp4re
   [firmware guide](https://github.com/ptaru/cp4re/blob/main/docs/FIRMWARE.md#acquiring-firmware).
   Read its warnings first: that route talks to the vendor's cloud service as
   your device and can disturb the camera's cloud session. Do not share the
   package: it is the vendor's software. Keep an untouched copy on a separate
   SD card.
4. **Build and flash** your image: [docs/BUILD.md](docs/BUILD.md). Flashing
   can leave the camera unusable; read the risk note there first.
5. **Home Assistant**: the device appears through MQTT discovery. Add video
   and two-way audio: [docs/HOME-ASSISTANT.md](docs/HOME-ASSISTANT.md).

## How it works

```
 doorbell / Home button / motion / network wake
                     │
              CP4 Linux boots ──► cp4-mqtt ──MQTT──► Home Assistant (discovery)
                     │
                     └──────────► cp4-video :8080 ◄── go2rtc (only while watched)
                                       ▲                 ▲
                     UDP 50161 wake ───┼─────────────────┘ ha/cp4_stream.sh
                     POST /talk ───────┘ ha/cp4_talk.sh (go2rtc backchannel, no wake)

              SD card event clips ──► cp4-video ──FTP──► NAS (optional, nas.conf)
```

The CP4 powers Linux off whenever it sleeps, so everything happens per wake:
- after each wake, cp4-mqtt sends the event that woke the camera at once, and the
  state a few seconds later;
- events and state are published while the camera is awake;
- when the camera goes to sleep the device is marked asleep; the broker's last will
  is the fallback, about 15 s after power-down.

To watch the stream, `ha/cp4_stream.sh` wakes the camera with the stock LAN
wake packet. The camera falls asleep again a few seconds after the last viewer
leaves.

**Network wakes are limited.** On our camera the Wi-Fi module stopped
answering LAN wake packets after about 99 network wakes in a day. This is an
observation on one unit, not a specification. Physical buttons and
motion keep working. The `Network wakes today` sensor shows how much of the
budget is used. Never wake the camera from a timer or a polling automation.

## Security

- Use it only on a trusted LAN, ideally an isolated IoT VLAN. The stream key
  travels in the URL over plain HTTP, and the MQTT login over plain TCP.
  Whoever has the key can watch the camera and talk through its speaker.
- Never expose port 8080, the optional SSH port 2222 or the wake port to the
  internet.
- Clip upload uses plain FTP: the login and the video cross the LAN
  unencrypted. Give the camera its own FTP account that can write to one
  folder only, and allow only the camera's address to reach the FTP ports.
- A built image contains your MQTT password, stream key, FTP login and SSH
  host key.
  Never share or publish `custom.dav`: besides your secrets, it is built from
  the vendor's firmware, which must not be redistributed. Delete `ezviz.dav`
  from the SD card after flashing.

> **Recording and privacy.** The camera records video and audio of your door
> area and can upload clips to a server. You are responsible for using it
> lawfully: tell people where required, and mind shared corridors,
> neighbours' doors and local CCTV and data-protection rules (GDPR in the
> EU).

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
| `docs/` | [Build and flash](docs/BUILD.md), [Home Assistant](docs/HOME-ASSISTANT.md) |

## Tests

`make test` on Linux or WSL, plus contract tests against Home Assistant core: see
[docs/BUILD.md](docs/BUILD.md). They run without a camera or a broker.

What only the device can show, checked by hand after a flash. None of these steps
needs an extra network wake, except where it says so.

| # | Check | Expected |
|---|---|---|
| 1 | Press the doorbell while the camera sleeps | Exactly one `doorbell` `press` event; the chime plays |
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

## Credits: built on cp4re

This project would not exist without
[**cp4re**](https://github.com/ptaru/cp4re) by Tarun
([@ptaru](https://github.com/ptaru)), MIT. It is the original independent
research on the CP4 that this work started from:

- the firmware container format and the tools to unpack, rebuild and verify
  it (`dav.py`, `make_firmware.py`), plus the Local Upgrade procedure;
- key-only TinySSH access from app0 (`firmware/initrun-ssh.sh` is its SSH
  block);
- the approach this project is based on: the stock apps keep live video in a
  shared-memory ring of `ezdsp` and their state in `ezapp` RAM, and a small
  static program can read both without patching the vendor binaries (its
  [video server proof of concept](https://github.com/ptaru/cp4re/blob/main/docs/VIDEO-SERVER.md)).
  `src/cp4-video/cp4-video.c` started from that proof of concept.
  `cp4-mqtt` applies the same read-only idea to `ezapp`'s doorbell, battery
  and status fields;
- the LAN wake packet that `ha/cp4_stream.sh` sends (from cp4re
  `tools/wake.py`).

Read the cp4re
[firmware guide](https://github.com/ptaru/cp4re/blob/main/docs/FIRMWARE.md)
before flashing anything.

This repository does **not** contain vendor firmware or binaries extracted
from it. You need your own copy of the official firmware package.

## License

MIT, see [LICENSE](LICENSE). Parts derived from cp4re keep its MIT notice, see [NOTICE](NOTICE).
