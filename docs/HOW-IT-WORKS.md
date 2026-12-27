# How it works

A custom app0 image adds two small services to the vendor firmware. The build only patches
`initrun.sh` to start the services, removes the factory test tool `t1` to make room and, if you
enable it, adds a key-only SSH server.

## The two services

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

## What touches the vendor firmware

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

## Supported builds

Used daily on one doorbell. Tested **only** with this firmware:

| | |
|---|---|
| Model | CS-CP4-R100-6E2WPFBS |
| Firmware | V5.3.3 build 251118 |
| `ezapp` MD5 | `8a4f3c1bf4f850318a17fae01305c20b` |
| `ezdsp` MD5 | `6a4e282615eca3fe7f8cd06170e10562` |

Memory addresses depend on the build. Both services check these MD5s before
touching vendor memory: on any other build `cp4-mqtt` still reports the
wake, its reason and the network-wake counter, but no value from the vendor memory (they are
*unknown*), and `cp4-video` refuses to start (it checks `ezdsp` when the sub
stream or talking is requested). Porting to another build means
finding the addresses again.

## From a wake to Home Assistant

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
