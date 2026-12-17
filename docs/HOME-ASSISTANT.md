# Home Assistant

## MQTT entities

cp4-mqtt publishes retained discovery under `homeassistant/` for one device,
**CP4 Doorbell**. State topics are `cp4/<serial>/...`; `cp4/<serial>/status`
is `online` while the camera is awake, set to `offline` by the last will.

| Entity | Type | Notes |
|---|---|---|
| Doorbell | event (`doorbell`, `press`) | Presses that wake the camera and presses while awake |
| Home button | event (`button`, `press`) | The button under the screen (name from the EZVIZ manual) |
| Motion | binary_sensor | PIR wake |
| Awake | binary_sensor | Linux is up. Goes off ~15 s after the camera sleeps (last will) |
| Wake reason | sensor (enum) | `home`, `doorbell`, `network`, `motion`, `other` |
| Network wakes today | sensor | `total_increasing`, resets at local midnight; attributes from the JSON topic `wake_count` (`count`, `limit`, `remaining`, ...) |
| Battery | sensor, % | |
| Temperature | sensor, °C | As reported by the power MCU |
| Charging, Charger connected | binary_sensor | |
| Power source | sensor (enum) | `battery`, `usb`, `unknown` |
| Charge state | sensor (enum) | `not_charging`, `charging`, `charged`, `unknown` |
| Night mode | binary_sensor | IR-cut filter state |
| Screen | binary_sensor | Indoor touchscreen on/off |
| Wi-Fi signal | sensor, % | |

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
4. Create a Generic Camera on `rtsp://127.0.0.1:8554/cp4` (and `cp4_sd`) with
   preload, recording and still-image polling **off**.

Browsers cannot play HEVC over WebRTC (except Safari/Edge with HEVC support).
Use an MSE player (e.g. the WebRTC Camera card) for the main stream. Or switch
the 720p sub stream to H.264 with `tools/cp4_sub_codec.sh`:
1. run `sh cp4_sub_codec.sh check`, then `sh cp4_sub_codec.sh 1` on the camera;
2. let the camera sleep normally once, which saves the setting;
3. `sh cp4_sub_codec.sh 10` reverts it.

## Network wake budget

Every stream start that finds the camera asleep costs one network wake, and
the Wi-Fi module drops LAN wake packets after about 99 per day. Avoid:

- automations that take snapshots in a loop while the camera may already be
  asleep: `Awake` turns off only ~15 s after the camera sleeps;
- dashboards that show a live camera tile permanently;
- recording or preload on the go2rtc streams.

Doorbell, Home button and motion wakes do not count against this budget.
