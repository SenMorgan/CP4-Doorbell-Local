#!/usr/bin/env bash
# Build a custom CP4 app0 image: stock firmware + cp4-mqtt + cp4-video
# (+ optional TinySSH), packed with cp4re's make_firmware.py.
#
# Usage: tools/build.sh            build everything
#        tools/build.sh bin        only compile the ARM binaries
#
# Settings come from the environment (see docs/BUILD.md):
#   CP4_PRIVATE   folder with your device files (default ~/cp4-local/keys):
#                 device.env, mqtt.pass, video.key [, nas.conf, authorized_keys, sshkeydir/]
#   CP4_BASE      official firmware package (cp4.dav), never modified
#   CP4RE         checkout of https://github.com/ptaru/cp4re
#   CP4_TINYSSHD  static ARM tinysshd built per cp4re docs/APP0-SSH.md;
#                 leave empty to build an image without SSH
#   ZIG           zig 0.17 binary (default: zig from PATH)
#   OUT           work/output folder on a Linux filesystem (default ~/cp4-local/build/out)
# Nothing private is written inside this repository.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
CP4_PRIVATE=${CP4_PRIVATE:-$HOME/cp4-local/keys}
ZIG=${ZIG:-zig}
OUT=${OUT:-$HOME/cp4-local/build/out}
# No unwind tables: plain C, nothing unwinds; saves room in the 6 MiB app0.
CFLAGS=(-target arm-linux-musleabihf -mcpu=cortex_a9 -mfloat-abi=hard -Os -static -s
        -fno-asynchronous-unwind-tables -fno-unwind-tables)

die() { echo "error: $*" >&2; exit 1; }

case "$OUT" in /mnt/*) die "OUT must be on a Linux filesystem (file modes), not $OUT";; esac
mkdir -p "$OUT/bin"

echo "== compile"
"$ZIG" cc "${CFLAGS[@]}" -o "$OUT/bin/cp4-mqtt" "$REPO/src/cp4-mqtt/cp4-mqtt.c"
"$ZIG" cc "${CFLAGS[@]}" -o "$OUT/bin/cp4-video" "$REPO/src/cp4-video/cp4-video.c"
(cd "$OUT/bin" && md5sum cp4-mqtt cp4-video)
[ "${1:-}" = bin ] && exit 0

echo "== check inputs"
[ -f "$CP4_PRIVATE/device.env" ] || die "missing $CP4_PRIVATE/device.env (copy device.env.example)"
# shellcheck source=/dev/null
. "$CP4_PRIVATE/device.env"
for v in CP4_SERIAL CP4_MQTT_HOST CP4_MQTT_PORT CP4_MQTT_USER CP4_FW_VERSION; do
  [ -n "${!v:-}" ] || die "$v is not set in device.env"
done
# The values end up in a root shell script on the camera: allow only plain tokens.
[[ $CP4_SERIAL =~ ^[A-Za-z0-9_-]+$ ]] || die "CP4_SERIAL: letters, digits, _ and - only"
[[ $CP4_MQTT_HOST =~ ^[A-Za-z0-9.:-]+$ ]] || die "CP4_MQTT_HOST: IP address or host name only"
[[ $CP4_MQTT_PORT =~ ^[0-9]{1,5}$ ]] || die "CP4_MQTT_PORT: number only"
[[ $CP4_MQTT_USER =~ ^[A-Za-z0-9._-]+$ ]] || die "CP4_MQTT_USER: letters, digits, . _ - only"
[[ $CP4_FW_VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "CP4_FW_VERSION: digits like 5.3.20 only"
for f in mqtt.pass video.key; do
  [ -s "$CP4_PRIVATE/$f" ] || die "missing $CP4_PRIVATE/$f"
done
# cp4-video refuses to start without a usable key: check it here, not on the camera.
head -n1 "$CP4_PRIVATE/video.key" | grep -Eq '^[0-9A-Fa-f]{16,64}[[:space:]]*$' ||
  die "video.key: one line of 16-64 hex digits (openssl rand -hex 16)"
# Optional event clip upload: checked here, cp4-video only reads it.
NAS=0
if [ -f "$CP4_PRIVATE/nas.conf" ]; then
  # cp4-video reads at most 1023 bytes and would cut longer values silently.
  N="$CP4_PRIVATE/nas.conf"
  export LC_ALL=C                                  # lengths below are in bytes
  [ "$(wc -c < "$N")" -le 1023 ] || die "nas.conf: longer than 1023 bytes"
  ! grep -q $'\r' "$N" || die "nas.conf: Windows line endings, convert with dos2unix"
  D=$(sed -n 's/^\([^=]*\)=.*/\1/p' "$N" | sort | uniq -d | xargs)  # cp4-video takes the last one
  [ -z "$D" ] || die "nas.conf: duplicate key: $D"
  grep -Eq '^host=([0-9]{1,3}\.){3}[0-9]{1,3}$' "$N" || die "nas.conf: host=<IPv4 address> required"
  for O in $(sed -n 's/^host=//p' "$N" | tr . ' '); do
    case $O in 0?*) die "nas.conf: host= octet with a leading zero";; esac
    [ "$O" -le 255 ] || die "nas.conf: host= is not an IPv4 address"
  done
  grep -Eq '^user=[^[:space:]]{1,63}$' "$N" || die "nas.conf: user= required, at most 63 bytes"
  grep -Eq '^pass=.{0,95}$' "$N" || die "nas.conf: pass= required, at most 95 bytes"
  ! grep -Eq '^dir=' "$N" || grep -Eq '^dir=/[^[:space:]]{0,126}$' "$N" ||
    die "nas.conf: dir= must be an absolute path without spaces, at most 127 bytes"
  ! grep -q '^port=$' "$N" || die "nas.conf: port= must be 1-65535"
  for P in $(sed -n 's/^port=//p' "$N"); do
    case $P in ''|*[!0-9]*|??????*) die "nas.conf: port= must be 1-65535";; esac
    [ "$P" -ge 1 ] && [ "$P" -le 65535 ] || die "nas.conf: port= must be 1-65535"
  done
  NAS=1
fi
[ -f "${CP4_BASE:-}" ] || die "set CP4_BASE to the official cp4.dav"
[ -f "${CP4RE:-}/tools/make_firmware.py" ] || die "set CP4RE to a cp4re checkout"
SSH=0
if [ -n "${CP4_TINYSSHD:-}" ]; then
  [ -f "$CP4_TINYSSHD" ] || die "CP4_TINYSSHD not found: $CP4_TINYSSHD"
  [ -s "$CP4_PRIVATE/authorized_keys" ] || die "missing $CP4_PRIVATE/authorized_keys"
  [ -s "$CP4_PRIVATE/sshkeydir/ed25519.pk" ] && [ -s "$CP4_PRIVATE/sshkeydir/.ed25519.sk" ] ||
    die "missing host key in $CP4_PRIVATE/sshkeydir (tinysshd-makekey)"
  SSH=1
fi

echo "== unpack official firmware"
rm -rf "$OUT/unpacked" "$OUT/app-root"
python3 "$CP4RE/tools/dav.py" unpack "$CP4_BASE" "$OUT/unpacked" >/dev/null
python3 "$CP4RE/tools/dav.py" unpack-app "$OUT/unpacked/app.img" "$OUT/app-root" >/dev/null
ROOT=$OUT/app-root
[ -f "$ROOT/initrun.sh" ] && [ -f "$ROOT/ezapp" ] || die "unexpected app filesystem layout"

echo "== overlay"
# The factory test tool t1 (~160 KB) is removed to make room in the 6 MiB app0.
[ -f "$ROOT/t1" ] || die "t1 not found: unexpected firmware build"
rm "$ROOT/t1"
install -m 755 "$OUT/bin/cp4-mqtt" "$OUT/bin/cp4-video" "$ROOT/"
install -d -m 755 "$ROOT/cp4"
install -m 600 "$CP4_PRIVATE/mqtt.pass" "$CP4_PRIVATE/video.key" "$ROOT/cp4/"
[ $NAS = 1 ] && install -m 600 "$CP4_PRIVATE/nas.conf" "$ROOT/cp4/"
sed -e "s|@MQTT_HOST@|$CP4_MQTT_HOST|" -e "s|@MQTT_PORT@|$CP4_MQTT_PORT|" \
    -e "s|@MQTT_USER@|$CP4_MQTT_USER|" -e "s|@SERIAL@|$CP4_SERIAL|" \
    "$REPO/firmware/initrun-services.sh.in" > "$OUT/initrun-services.sh"
grep -Eq "@[A-Z_]+@" "$OUT/initrun-services.sh" && die "unreplaced placeholder in services block"
if [ $SSH = 1 ]; then
  install -m 755 "$CP4_TINYSSHD" "$ROOT/tinysshd"
  install -m 644 "$REPO/firmware/inetd.conf" "$ROOT/inetd.conf"
  install -d -m 755 "$ROOT/tinyssh" "$ROOT/tinyssh/sshkeydir"
  install -m 600 "$CP4_PRIVATE/authorized_keys" "$ROOT/tinyssh/"
  install -m 644 "$CP4_PRIVATE/sshkeydir/ed25519.pk" "$ROOT/tinyssh/sshkeydir/"
  install -m 600 "$CP4_PRIVATE/sshkeydir/.ed25519.sk" "$ROOT/tinyssh/sshkeydir/"
  python3 "$REPO/tools/patch_initrun.py" "$ROOT/initrun.sh" "$OUT/initrun-services.sh" "$REPO/firmware/initrun-ssh.sh"
else
  python3 "$REPO/tools/patch_initrun.py" "$ROOT/initrun.sh" "$OUT/initrun-services.sh"
fi

echo "== pack"
python3 "$CP4RE/tools/make_firmware.py" --base "$CP4_BASE" --app-root "$ROOT" \
  --version "$CP4_FW_VERSION" --out "$OUT/custom.dav"
python3 "$CP4RE/tools/dav.py" verify "$OUT/custom.dav" --roundtrip
md5sum "$OUT/custom.dav"
