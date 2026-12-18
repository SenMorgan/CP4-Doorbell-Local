# Build and flash

Linux (or WSL) with `python3`, `squashfs-tools` and
[Zig 0.17](https://ziglang.org/download/) (used as an ARM cross compiler).

## 1. Inputs

| Variable | What |
|---|---|
| `CP4_BASE` | Official firmware package for your camera (`.dav`). Never modified. Keep a copy on a spare SD card for recovery. |
| `CP4RE` | Checkout of [cp4re](https://github.com/ptaru/cp4re) |
| `ZIG` | Path to `zig`, if it is not on `PATH` |
| `CP4_TINYSSHD` | Optional: static ARM `tinysshd` built as described in cp4re [APP0-SSH.md](https://github.com/ptaru/cp4re/blob/main/docs/APP0-SSH.md). Without it the image has no shell access. |
| `CP4_PRIVATE` | Your device folder, default `~/cp4-local/keys` |
| `OUT` | Work folder on a Linux filesystem, default `~/cp4-local/build/out` |

## 2. Private files

Everything specific to your camera lives in `CP4_PRIVATE`, **outside the
repository**, and ends up only inside the image:

```
$CP4_PRIVATE/
  device.env        serial, broker, version (from device.env.example)
  mqtt.pass         MQTT password of the camera's broker login, one line
  video.key         stream access key: hex digits, one line (16-64, use 32)
  nas.conf          (optional) FTP server for event clip upload, see nas.conf.example
  authorized_keys   (SSH only) your ed25519 public key
  sshkeydir/        (SSH only) host key from tinysshd-makekey
```

```sh
mkdir -p ~/cp4-local/keys && chmod 700 ~/cp4-local/keys
cp device.env.example ~/cp4-local/keys/device.env      # then edit
openssl rand -hex 16 > ~/cp4-local/keys/video.key
```

Home Assistant needs the same key as `cp4_video_key` in its `secrets.yaml`.
Create a broker login for the camera, for example in the Mosquitto add-on
`logins`. Its password goes into `mqtt.pass`.

`device.env` is sourced as a shell script. `build.sh` accepts only plain
values: letters, digits and `.` `_` `-`.

### Event clip upload (optional)

The camera records every event (motion, doorbell) to its SD card. With
`nas.conf` in the image, `cp4-video` sends each recorded clip to an FTP server
once the camera has closed it, usually 10-40 s into the event, while the
camera is awake anyway. The camera splits a long event into back-to-back
recordings, and each becomes its own clip:

- files: `<dir>/YYYY-MM-DD/HHMMSS.ts` (MPEG-TS, HEVC + AAC, camera clock),
  written as `.part` and renamed when complete; VLC and ffmpeg play them;
- the camera starts each recording with a key frame, about 1.5 s after
  Linux starts on a wake; a clip without a key frame, or one the camera has
  already overwritten, is skipped;
- the last sent clip is remembered on the SD card (`cp4-upload.state`). The
  first run only marks the existing recordings as sent;
- if the server is unreachable or refuses the upload (no space, no
  permission), clips stay on the SD card and go out after later events: up to
  8 per wake, none older than 3 days, only from the two newest recording
  files. A clip whose transfer breaks off twice is skipped; its `.part` file
  stays on the server;
- the upload never wakes the camera. It holds sleep only while sending: at
  most 60 s per clip; no new clip is started after 90 s in a wake, and
  120 s is the hard limit. An unreachable server costs one
  connection attempt (up to 5 s, or 15 s if it accepts but does not answer).

On the server, create an FTP account for the camera that can write to one
folder only, enable passive mode, and let only the camera's address reach
port 21 and the passive port range (firewall on the server and between
VLANs). `host` must be an IPv4 address. A daily job on the server can delete
old clips and leftover `.part` files, for example:
`find <folder> -type f \( -mtime +90 -o -name '*.part' -mtime +0 \) -delete`.

Browsers, and so the Home Assistant media browser, do not play MPEG-TS. A job
on the server can remux each clip to MP4 without re-encoding, with an ffmpeg
that has HEVC and AAC support:
`ffmpeg -i HHMMSS.ts -map 0 -c copy -tag:v hvc1 -movflags +faststart HHMMSS.mp4`.
Then add the folder to Home Assistant as network storage for media
(read-only account). The "Last clip" sensor keeps the `.ts` name.

## 3. Build

```sh
export CP4_BASE=~/cp4-local/cp4.dav CP4RE=~/cp4-local/cp4re
export CP4_TINYSSHD=~/cp4-local/build/arm/tinysshd   # optional
tools/build.sh
```

`build.sh` does the following:
1. compiles `cp4-mqtt` and `cp4-video`;
2. unpacks the official package with cp4re;
3. removes the factory test tool `t1` to make room;
4. adds the binaries and your private files;
5. inserts the `firmware/` blocks into `initrun.sh`;
6. packs `custom.dav` and verifies it with `dav.py verify --roundtrip`.

Check the reported `partition_free`: app0 is only 6 MiB.

`tools/build.sh bin` only compiles the two binaries.

## 4. Flash

Follow the cp4re firmware guide: copy the image to the SD card as
`ezviz.dav` and install it from the camera's touchscreen (Local Upgrade).
Delete `ezviz.dav` from the card afterwards.

Rollback works the same way, with your previous image or the official
package. Local Upgrade needs the vendor UI to boot. That is why this image
never touches the vendor start path.

After the first boot, Home Assistant should discover a device **CP4
Doorbell** within a few seconds of any wake.
