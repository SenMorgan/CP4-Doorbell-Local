# CP4-Doorbell-Local
[![Home Assistant](https://img.shields.io/badge/Home%20Assistant-2026.12.2%2B-41BDF5.svg)](https://www.home-assistant.io/) [![License: MIT](https://img.shields.io/badge/License-MIT-brightgreen.svg)](https://opensource.org/licenses/MIT)

Runs an **EZVIZ CP4** battery video doorbell (peephole camera) fully locally with **Home Assistant**: no vendor cloud, no app account. A custom image adds two small services to the vendor firmware: `cp4-mqtt` reports events and states over MQTT, `cp4-video` serves the live video. The vendor programs are not modified, and if a service fails, the camera still works as before.

> **Not affiliated with, endorsed or sponsored by EZVIZ or Hikvision.**
> "EZVIZ" and "CP4" are used only to name the device this project is for.
> EZVIZ and Hikvision are trademarks of their respective owners; the vendor
> firmware remains their property. Flashing custom firmware is at your own
> risk and may void your warranty. Only do this to a device you own.

## Features
- **Events**: doorbell, Home button and motion, sent as soon as the camera wakes up.
- **States**: battery, temperature, charging, Wi-Fi signal, night mode, screen and the reason of the wake.
- **Live video** as MPEG-TS over HTTP, main 1728×1080 and sub 1280×720, for go2rtc without transcoding.
- **Two-way audio**: talk through the outdoor speaker from Home Assistant.
- **Clip upload** (optional): every recorded event goes to an FTP server, for example a NAS.
- **Battery friendly**: the camera sleeps as usual; it is held awake only while somebody watches or talks, or a clip is being sent.

## Supported camera
Tested **only** with model CS-CP4-R100-6E2WPFBS and firmware V5.3.3 build 251118, used daily on one doorbell. On any other build the services stay passive: `cp4-mqtt` reads nothing from the vendor memory, so battery, screen and the like stay *unknown*, and `cp4-video` refuses to start. Checksums and details: [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md#supported-builds).

## Quick start
**Flashing a modified image can leave the camera unusable.** Recovery is only known to work while the camera still boots to its touchscreen. Read the [risk note](docs/BUILD.md#5-flash) first.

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
4. **Build and flash** your image: [docs/BUILD.md](docs/BUILD.md). It needs the broker login `cp4-doorbell` and Home Assistant 2026.12.2 or newer.
5. **Wake the camera.** The device "CP4 Doorbell" appears in Home Assistant through MQTT discovery. Then add [video](docs/HOME-ASSISTANT.md#video) and [two-way audio](docs/HOME-ASSISTANT.md#two-way-audio).

## Security
- Use it only on a trusted LAN, and never expose the camera's ports to the internet: the video key, the MQTT login and FTP travel unencrypted.
- **Never share or publish a built image.** It contains your passwords and the vendor's firmware.
- The camera records video and audio of your door area. You are responsible for using it lawfully.

Details: [docs/SECURITY.md](docs/SECURITY.md).

## Home Assistant
| Entity | Key | Meaning |
|---|---|---|
| Doorbell | `doorbell` | event `ring` |
| Home button | `home_button` | event `press`, the button under the screen |
| Motion | `motion` | event `detected` |
| Awake | `awake` | the camera is running |
| Wake reason | `wake_reason` | `home`, `doorbell`, `network`, `motion`, `other` |
| Network wakes today | `network_wakes_today` | see [Known issues](#known-issues) |
| Battery, Temperature | `battery`, `temperature` | %, °C |
| Charging, Charger connected | `charging`, `charger_connected` | |
| Power source, Charge state | `power_source`, `charge_state` | |
| Night mode, Screen | `night_mode`, `screen` | |
| Wi-Fi signal | `wifi_signal` | % |
| Talking | `talking` | audio from Home Assistant is playing |
| Talk volume | `talk_volume` | 0-100 % |
| Talk voice threshold | `talk_voice_threshold` | -70 to -20 dBFS |
| Clip upload, Last clip | `clip_upload`, `last_clip` | only with clip upload |

Topics, freshness, automations, video and audio: [docs/HOME-ASSISTANT.md](docs/HOME-ASSISTANT.md).

## Known issues
- **Network wakes are limited.** After about 99 in a day the Wi-Fi module stopped answering wake packets (seen on one camera). Buttons and motion keep working. Never wake the camera from a timer or a polling automation, see [Network wake budget](docs/HOME-ASSISTANT.md#network-wake-budget).
- **No doorbell melody while talking.** The press still reaches Home Assistant.

## Documentation
| Page | What is in it |
|---|---|
| [Build and flash](docs/BUILD.md) | Private files, clip upload, build, checks before the SD card, flash, rollback |
| [Home Assistant](docs/HOME-ASSISTANT.md) | Entities, topics, automations, video, two-way audio |
| [How it works](docs/HOW-IT-WORKS.md) | The two services, what they touch, supported builds |
| [Security](docs/SECURITY.md) | Network, FTP, secrets in the image, privacy |
| [Development](docs/DEVELOPMENT.md) | Tests, repository layout, hardware checklist |
| [Changelog](CHANGELOG.md) | What changed in each version |

## Dependencies
To build: Python 3, squashfs-tools, [Zig 0.17](https://ziglang.org/download/), [cp4re](https://github.com/ptaru/cp4re) and your own copy of the official firmware package. For the contract tests: [HA-Device-Kit](https://github.com/SenMorgan/HA-Device-Kit) v1.0.0.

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

## Copyright
Copyright (c) 2026 SenMorgan. Licensed under the MIT license, see [LICENSE](LICENSE). Parts derived from cp4re keep its MIT notice, see [NOTICE](NOTICE).
