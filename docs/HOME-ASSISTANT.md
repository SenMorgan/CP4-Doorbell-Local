# Home Assistant

## MQTT entities

Needs Home Assistant 2026.12.2 or newer, the MQTT integration and a broker, e.g. the Mosquitto add-on, with the login
`cp4-doorbell` for the camera (see [BUILD.md](BUILD.md)).

cp4-mqtt publishes one retained discovery message,
`homeassistant/device/cp4_doorbell/config`, for one device, **CP4 Doorbell**. All its
topics are below `cp4-doorbell/`.

| Entity (`<platform>.cp4_doorbell_…`) | Type | Topic | Notes |
|---|---|---|---|
| `doorbell` | event (`ring`) | `doorbell/event` | Presses that wake the camera and presses while awake |
| `home_button` | event (`press`) | `home_button/event` | The button under the screen |
| `motion` | event (`detected`) | `motion/event` | The PIR sensor woke the camera |
| `awake` | binary_sensor | `awake/state` | Linux is up. `OFF` when the camera starts going to sleep; the broker's last will is the fallback, about 15 s later |
| `wake_reason` | sensor (enum) | `state` | `home`, `doorbell`, `network`, `motion`, `other` |
| `network_wakes_today` | sensor | `network_wakes_today/state` | `total_increasing`; the day changes at midnight of the camera clock |
| `battery`, `temperature` | sensor, %, °C | `state` | As reported by the power MCU |
| `charging`, `charger_connected` | binary_sensor | `state` | |
| `power_source` | sensor (enum) | `state` | `battery`, `usb` |
| `charge_state` | sensor (enum) | `state` | `not_charging`, `charging`, `charged` |
| `night_mode` | binary_sensor | `state` | IR-cut filter state |
| `screen` | binary_sensor | `state` | Indoor touchscreen on/off |
| `wi_fi_signal` | sensor, % | `state` (`wifi_signal`) | |
| `talking` | binary_sensor | `state` | On while audio from Home Assistant plays on the outdoor speaker |
| `talk_volume` | number, 0–100 % (config) | `talk_volume/set`, `…/state` | Speaker level for talking: 0 mute, 50 unchanged, 60 default (+2.4 dB), 100 = ×4 (+12 dB) through a limiter |
| `talk_voice_threshold` | number, −70…−20 dBFS (config) | `talk_voice_threshold/set`, `…/state` | Talk audio louder than this counts as voice: it is played and mutes the camera microphone. Default −42 |
| `clip_upload` | sensor (enum, diagnostic) | `state` | Only with `nas.conf`. Outcome of the last upload attempt: `ok`, `skipped` (clip given up), `unreachable`, `refused` (server said no: space, permission). Clips wait on the SD card while `unreachable` or `refused` |
| `last_clip` | sensor (diagnostic) | `state` | Only with `nas.conf`. Path of the last uploaded clip on the server, `YYYY-MM-DD/HHMMSS.ts` |

Enum values are lowercase keys: MQTT entities have no state translations, so Home
Assistant shows the raw key with a capital first letter.

### The state document

`cp4-doorbell/state` is one JSON object, not retained; `null` means "not readable"
and shows as *unknown*. Keys of values that outlive a sleep (battery to
`charge_state`, `night_mode`, `clip_upload`, `last_clip`) are left out until they
were read, and Home Assistant keeps the last value. On an unverified vendor build
they are all `null`.

```json
{"wake_reason":"motion","battery":87,"temperature":21,"charging":"OFF","charger_connected":"OFF","power_source":"battery","charge_state":"not_charging","night_mode":"OFF","screen":"OFF","wifi_signal":72,"talking":"OFF","clip_upload":"ok","last_clip":"2026-12-18/075150.ts"}
```

It is sent when something changes (the Wi-Fi signal alone at most every 10 s), every
30 s while awake, and one last time when the camera goes to sleep.

### What happens at a wake

1. the event of the button or motion that woke the camera;
2. discovery, then the two retained commands are read;
3. after a network wake, the daily counter;
4. the first state document, then `awake` `ON`.

Step 4 waits until the battery, night mode, screen and Wi-Fi signal can be read,
a few seconds into the boot and at most 6 s after the camera reached the broker. So
**when `awake` turns on, every value is fresh** and automations need no delay. What
was not readable within 6 s keeps its previous value; `screen` and `wi_fi_signal`
are *unknown*.

A wake event that the broker did not acknowledge within 6 s is sent once more on a
new connection. If only the acknowledgement was lost, that press or motion arrives
twice.

A doorbell press made while awake is handled the same way: without an
acknowledgement the service drops the connection, restarts after 5 s and sends the
press once more (it arrives twice if only the acknowledgement was lost). It is lost
if both attempts fail or the camera falls asleep first. A connection that stops
answering pings is dropped within about 10 s. A Home button press is sent once.

When the service drops the connection itself, the broker publishes its last will:
`awake` goes `OFF` and, about 7-10 s later, `ON` again while the camera never slept.
The events are not repeated by this. Trigger automations on the events rather than
on `awake`, or require `for: "00:00:15"` on a trigger on `awake` `OFF`.

### Freshness

| Entities | Behaviour while the camera sleeps |
|---|---|
| `screen`, `talking`, `wi_fi_signal` | *unknown* when the camera goes to sleep, *unavailable* 90 s after the last message |
| `wake_reason`, `battery`, `temperature`, `charging`, `charger_connected`, `power_source`, `charge_state`, `night_mode`, `clip_upload`, `last_clip` | keep their value; *unavailable* after 7 days without a single wake |
| `awake`, `network_wakes_today`, the two numbers | retained: always there, with no sign of staleness |

After a Home Assistant restart, sensors may be *unavailable* until the next wake.
The two numbers are stored by the broker as retained commands, so a slider moved
while the camera sleeps takes effect at the next wake.

Example: react to motion.

```yaml
automation:
  - alias: Doorbell motion
    triggers:
      - trigger: state
        entity_id: event.cp4_doorbell_motion
        not_from: [unavailable]
        not_to: [unavailable, unknown]
    actions:
      - action: notify.notify
        data:
          message: Motion at the door
```

## Upgrading from v4

v5 changes every topic and `unique_id`. The entity ids stay (except motion, which is
now `event.cp4_doorbell_motion` instead of a binary sensor), and so does their
history, **if the v4 device is removed before the first v5 boot**. Otherwise the new
entities get `_2` ids. Attributes of v4 are gone.

The camera cannot be kept off the network (any motion wakes it, and v4 publishes its
discovery again), so remove the old device in the minute the upgrade takes. Back up
Home Assistant first.

**Automations first:** the doorbell sends the event type `ring`, v4 sent `press`. An automation that
checks the type must accept both before you flash, or the first ring goes unnoticed. Keep `press` as long
as you may roll back.

1. Create the broker login `cp4-doorbell` and build the v5 image
   ([BUILD.md](BUILD.md)). Build a v4 image with a higher `CP4_FW_VERSION` too: it is
   your rollback.
2. Copy `tools/migrate_v4_to_v5.sh` to a shell that has `mosquitto_pub` and
   `mosquitto_sub` (e.g. the SSH add-on), set `MQTT_USER` and `MQTT_PASSWORD_FILE` to
   a login that may use both topic trees, and run
   `./migrate_v4_to_v5.sh <SERIAL> save`.
3. Put the image on the SD card, wake the camera and open **Local Upgrade**, without
   confirming yet.
4. `./migrate_v4_to_v5.sh <SERIAL> clear`, check that the device is gone from Home
   Assistant, then `./migrate_v4_to_v5.sh <SERIAL> restore`.
5. Confirm the upgrade, and while the camera writes the flash run
   `./migrate_v4_to_v5.sh <SERIAL> clear` once more: a v4 service that started again
   after the first `clear` has published its discovery and values again. Values of the sensors may appear only about 30 s after the
   first boot (Home Assistant has to subscribe to the new topics first).
6. Wake the camera if needed and check the entity ids. If one ends in `_2`, the old
   device came back: remove the v5 discovery
   (`mosquitto_pub -r -n -t homeassistant/device/cp4_doorbell/config`, with the same
   login), run `clear`, and wake the camera. History is not lost.
7. Assign the device to its area again, re-apply entity customisations, and change
   automations that used `binary_sensor.cp4_doorbell_motion`, a `cp4/…` topic or an
   attribute.

Rollback: put the v4 image on the card, open Local Upgrade, run
`./migrate_v4_to_v5.sh <SERIAL> rollback`, then confirm.

## Video

1. Copy `ha/cp4_stream.sh` to `/config/scripts/` and make it executable.
2. Add to `secrets.yaml` (keep it out of git):
   ```yaml
   cp4_host: 192.0.2.10
   cp4_video_key: "<contents of video.key>"
   ```
3. Add the streams from `ha/go2rtc.example.yaml` to a go2rtc instance that
   allows `exec:` sources.
4. Create a Generic Camera per stream, for example with the API of that
   go2rtc instance on `localhost:1984`:
   - still image URL `http://127.0.0.1:1984/api/frame.jpeg?src=cp4_sd`;
   - stream source `http://127.0.0.1:1984/api/stream.ts?src=cp4_sd`;

   and the same with `src=cp4` for the main stream. Keep preload and
   recording **off**. Every still image or stream that finds the camera
   asleep wakes it: take snapshots only while it is awake anyway (see
   [Network wake budget](#network-wake-budget)).

HEVC over WebRTC plays only in some browsers, depending on browser and
hardware.
Use an MSE player (e.g. the WebRTC Camera card) for the main stream. Or switch
the 720p sub stream to H.264 with `tools/cp4_sub_codec.sh`. The script is not
part of the image: it needs SSH on the camera (an image built with
`CP4_TINYSSHD`) and runs over SSH while the camera is awake:
1. `ssh -p 2222 root@<camera> 'sh -s -- check' < tools/cp4_sub_codec.sh`, then
   the same with `1` instead of `check`;
2. let the camera sleep normally once, which saves the setting;
3. the same command with `10` reverts it.

## Two-way audio

The camera plays audio sent to `POST http://<camera>:8080/<key>/talk` on the
outdoor speaker. go2rtc does this through its backchannel:

1. Copy `ha/cp4_talk.sh` to `/config/scripts/` and make it executable. It reads
   the same `cp4_host` and `cp4_video_key` from `secrets.yaml`.
2. Add it as a second source of the stream, as in `ha/go2rtc.example.yaml`.
   Keep `#audio=alaw/8000`: a browser sends A-law over WebRTC and go2rtc does
   not transcode the backchannel, so other formats get no audio from a
   browser. A-law is the script's default format (`pcma`, no argument). The
   third source gives WebRTC viewers the camera's sound, which is AAC and
   cannot be sent over WebRTC as is:
   ```yaml
   cp4:
     - exec:/config/scripts/cp4_stream.sh
     - exec:/config/scripts/cp4_talk.sh#backchannel=1#audio=alaw/8000
     - ffmpeg:cp4#audio=opus
   ```
3. Open the stream in a player with a microphone button (for example the
   WebRTC Camera card over WebRTC) and talk.

Behaviour and limits:

- Talking works only while the video of that stream is open: the talk script
  never wakes the camera, so it costs no network wakes.
- **Half duplex by voice.** There is no echo cancellation on this path, so the
  camera decides by level. Talk audio louder than `Talk voice threshold`
  (default −42 dBFS) is voice: it plays on the speaker, and the audio track of
  `live.ts` and `sub.ts` is silent from then until 0.4 s after the voice stops
  (plus the ~0.1 s the speaker still has queued), so you do not hear yourself
  back. Quieter talk audio (room noise, an open but silent microphone) is not
  played, and the camera's sound goes through as usual: you hear the visitor
  whenever you are not speaking. Video continues.
  Raise the threshold (e.g. −35) if room noise mutes the visitor; lower it
  (e.g. −50) if quiet speech is cut off. The level is measured on the talk audio
  as received, before `Talk volume`.
- One talker at a time: a new session replaces the current one.
- A session ends 3 s after the last data; the next data starts a new one. A
  browser with an open microphone sends audio all the time, so the session
  (and the `Talking` sensor) lasts as long as the microphone is open.
- Latency is about 0.2–0.3 s (a 200 ms jitter buffer plus the network).
- **No doorbell melody while talking.** A press during a session still reaches
  Home Assistant as a `Doorbell` event, but the indoor melody does not play.
- The speaker is a small one: speech is clear, bass is weak. `Talk volume`
  sets the level (default 60). Above 50 a limiter keeps loud input from
  clipping; with already loud input (a browser microphone with automatic gain)
  60–70 is usually enough.

Without go2rtc, any HTTP client can send audio. The body is raw audio, sent in
real time; `codec` is `pcma` (A-law 8 kHz, default), `pcmu` (µ-law 8 kHz) or
`s16le16k` (16-bit little-endian, 16 kHz mono); `volume=0..100` overrides the
`Talk volume` entity for that request:

```sh
ffmpeg -re -i speech.wav -ar 8000 -ac 1 -f alaw - |
  curl -sS -X POST -H "Expect:" -T - "http://$CP4_HOST:8080/$KEY/talk?codec=pcma"
```

The camera answers `200` when the session ends (`ok`, or `idle` after 3 s
without audio), `400` for a bad parameter, `409` to a session that another one
replaced, `503` if talking is unavailable (for example while the stock
firmware itself is talking). The camera must already be awake.

## Network wake budget

Every stream start that finds the camera asleep costs one network wake, and
on our camera the Wi-Fi module stopped answering LAN wake packets after about
99 in a day (an observation on one unit, not a specification). Avoid:

- automations that take snapshots in a loop while the camera may already be
  asleep: after an abrupt power-off `Awake` turns off only ~15 s later;
- dashboards that show a live camera tile permanently;
- recording or preload on the go2rtc streams.

Doorbell, Home button and motion wakes do not count against this budget.
