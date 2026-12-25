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
  mqtt.pass.cp4-doorbell   password of the broker login cp4-doorbell, one line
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
Create the broker login `cp4-doorbell` for the camera, for example in the Mosquitto
add-on `logins`. Its password goes into `mqtt.pass.cp4-doorbell`.

`device.env` is sourced as a shell script. `tools/check_env.sh`, which `build.sh`
runs first, accepts only plain values: letters, digits, `_` and `-` in `CP4_SERIAL`;
`CP4_MQTT_HOST` is an IPv4 address (the camera resolves no names);
`CP4_FW_VERSION` is three numbers, e.g. `5.3.20`, and counts your flashes: it is not
the project version.

For a second camera set `CP4_INSTANCE`, e.g. `garden`: the slug becomes
`cp4-doorbell-garden` (topics, client id and login), the password file
`mqtt.pass.cp4-doorbell-garden`, and the entity ids `…cp4_doorbell_garden_…`.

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
1. checks your private folder, then compiles `cp4-mqtt` and `cp4-video`;
2. unpacks the official package with cp4re;
3. removes the factory test tool `t1` to make room;
4. adds the binaries and your private files;
5. inserts the `firmware/` blocks into `initrun.sh`;
6. packs `custom.dav` and verifies it with `dav.py verify --roundtrip`.

app0 is only 6 MiB. The image is padded to 4 KiB blocks and the build fails if it
does not fit, so the criterion is: the build ends without an error,
`partition_free` is reported (3968 for an image near the limit) and `problems` is
empty. The room left before the next block is much smaller than `partition_free`.

`tools/build.sh bin` only compiles the two binaries, with the default identity.

`make test` runs the host tests (gcc with sanitizers, Python 3): the pure units, the
real `cp4-mqtt` against a scripted broker and a fake file tree, the input checks and
the migration script. The contract tests against Home Assistant core come from
[HA-Device-Kit](https://github.com/SenMorgan/HA-Device-Kit) `v1.0.0`:

```sh
docker build -t hakit-contract:1.0.0 <HA-Device-Kit>/contract
docker run --rm -v "${PWD}:/work" -w /work hakit-contract:1.0.0 pytest contract -q
```

## 4. Before the SD card

All without the camera. Unpack the app partition of `custom.dav` with cp4re for 3.

- [ ] 1. Build log: no error, `trailer_ok` true, `problems` empty,
  `dav.py verify --roundtrip` passes, trailer version as set and higher than the
  running one.
- [ ] 2. `$OUT/bin` holds the same binaries (MD5) as a `tools/build.sh bin` of the
  commit you mean to flash (without `CP4_INSTANCE`), and `cp4-video` is the one you
  expect.
- [ ] 3. Against the app of the running image (`diff -rq`, and file modes): only the
  intended files differ. From v4: `cp4-mqtt`, `cp4/mqtt.pass` and the login argument
  in `initrun.sh`. `cmp` the packed `cp4/mqtt.pass` with your password file, without
  printing it. Binaries 755, files in `cp4/` 600, `sh -n initrun.sh` passes, no CR,
  no `t1`.
- [ ] 4. All other components are identical to those of the running image.
- [ ] 5. A rollback image (previous source and login, higher `CP4_FW_VERSION`)
  passed the same checks. Keep the running image and the official package too.
- [ ] 6. The broker accepts the login `cp4-doorbell` with the first line of that
  exact password file, and lets it publish and subscribe on `cp4-doorbell/#` and
  `homeassistant/device/cp4_doorbell/config`.
- [ ] 7. Home Assistant: backup made; automations that read these entities cope with
  *unknown*, motion automations use the event entity, and doorbell automations accept
  the event types `press` and `ring`.
- [ ] 8. The file on the card is complete (next section, step 1).

## 5. Flash

> **Risk.** Flashing a modified image can leave the camera unusable.
> Recovery is only known to work while the camera still boots to its
> touchscreen UI; recovery from a boot loop is not validated (see cp4re
> FIRMWARE.md, "Recovery and hard limits"). The camera's warranty may be
> void. You do this at your own risk; the software is provided "as is" under
> the MIT License.

Details and recovery notes: cp4re
[FIRMWARE.md, Installing](https://github.com/ptaru/cp4re/blob/main/docs/FIRMWARE.md#installing).

1. Copy `$OUT/custom.dav` (default `~/cp4-local/build/out/custom.dav`) to
   the root of a FAT32 SD card as `ezviz.dav`. Use a card reader, eject the card
   properly, compare the MD5 of the file on the card and insert it into the camera.
   If you copy over SSH instead: Linux on the camera is powered off without
   unmounting, and an MD5 taken right after the copy is read from memory. Run `sync`,
   then compare size and MD5 again **in a later wake** before you start the upgrade.
2. On the touchscreen, start **Local Upgrade**. Keep the camera powered and
   leave the card in until it reports completion.
3. The camera reboots by itself. If instead the screen freezes after the
   upgrade reports completion, power-cycle it. Never cut power during the
   write.
4. Delete `ezviz.dav` from the card.

The touchscreen keeps showing the vendor version: it comes from the
unchanged `ezapp`, not from `CP4_FW_VERSION`.

After the first boot, wake the camera (Home button, or walk past it). Home
Assistant should discover a device **CP4 Doorbell** within a few seconds. Its
firmware field shows the project version, e.g. `5.0.0`. If nothing
appears:
- check that the camera reaches `CP4_MQTT_HOST` on `CP4_MQTT_PORT`;
- check that the broker accepts the login `cp4-doorbell` with the password from
  `mqtt.pass.cp4-doorbell`: the broker log shows refused logins.

Rollback works the same way, with your previous image or the official
package, as long as the camera still boots to its touchscreen UI: Local
Upgrade needs it. That is why the services start in the background after the
vendor apps, and a failing service does not stop the UI.
