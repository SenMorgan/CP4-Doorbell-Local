# Home Assistant

## MQTT entities

Needs the MQTT integration and a broker, e.g. the Mosquitto add-on, with a
login for the camera (see [BUILD.md](BUILD.md)).

cp4-mqtt publishes retained discovery under `homeassistant/` for one device,
**CP4 Doorbell**. State topics are `cp4/<serial>/...`; `cp4/<serial>/status`
is `online` while the camera is awake, set to `offline` by the last will.

| Entity | Type | Notes |
|---|---|---|
| Doorbell | event (`doorbell`, `press`) | Presses that wake the camera and presses while awake |
| Home button | event (`button`, `press`) | The button under the screen |
| Motion | binary_sensor | PIR wake |
| Awake | binary_sensor | Linux is up. Goes off ~15 s after the camera sleeps (last will) |
| Wake reason | sensor (enum) | `home`, `doorbell`, `network`, `motion`, `other` |
| Network wakes today | sensor | `total_increasing`, resets at midnight UTC; attributes from the JSON topic `wake_count` (`count`, `limit`, `remaining`, ...) |
| Battery | sensor, % | |
| Temperature | sensor, °C | As reported by the power MCU |
| Charging, Charger connected | binary_sensor | |
| Power source | sensor (enum) | `battery`, `usb`, `unknown` |
| Charge state | sensor (enum) | `not_charging`, `charging`, `charged`, `unknown` |
| Night mode | binary_sensor | IR-cut filter state |
| Screen | binary_sensor | Indoor touchscreen on/off |
| Wi-Fi signal | sensor, % | |
| Talking | binary_sensor | On while audio from Home Assistant plays on the outdoor speaker |
| Talk volume | number, 0–100 % (config) | Speaker level for talking: 0 mute, 50 unchanged, 60 default (+2.4 dB), 100 = ×4 (+12 dB) through a limiter. Retained, so it survives sleep |
| Talk voice threshold | number, −70…−20 dBFS (config) | Talk audio louder than this counts as voice: it is played and mutes the camera microphone. Default −42. Retained |
| Clip upload | sensor (enum, diagnostic) | Only with `nas.conf`. Outcome of the last upload attempt: `ok`, `skipped` (clip given up), `unreachable`, `refused` (server said no: space, permission). Clips wait on the SD card while `unreachable` or `refused` |
| Last clip | sensor (diagnostic) | Only with `nas.conf`. Path of the last uploaded clip on the server, `YYYY-MM-DD/HHMMSS.ts` |

Enum values are lowercase keys: MQTT entities have no state translations,
so Home Assistant shows the raw key with a capital first letter.

Telemetry is read only while the camera is awake. Between wakes the entities
keep their last value.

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
  asleep: `Awake` turns off only ~15 s after the camera sleeps;
- dashboards that show a live camera tile permanently;
- recording or preload on the go2rtc streams.

Doorbell, Home button and motion wakes do not count against this budget.
