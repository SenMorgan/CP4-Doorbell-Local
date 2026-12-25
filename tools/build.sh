#!/usr/bin/env bash
# Build a custom CP4 app0 image: stock firmware + cp4-mqtt + cp4-video
# (+ optional TinySSH), packed with cp4re's make_firmware.py.
#
# Usage: tools/build.sh            build everything
#        tools/build.sh bin        only compile the ARM binaries
#
# Settings come from the environment (see docs/BUILD.md):
#   CP4_PRIVATE   folder with your device files (default ~/cp4-local/keys):
#                 device.env, mqtt.pass.<slug>, video.key [, nas.conf, authorized_keys, sshkeydir/]
#   CP4_BASE      official firmware package (cp4.dav), never modified
#   CP4RE         checkout of https://github.com/ptaru/cp4re
#   CP4_TINYSSHD  static ARM tinysshd built per cp4re docs/APP0-SSH.md;
#                 leave empty to build an image without SSH
#   ZIG           zig 0.17 binary (default: zig from PATH)
#   OUT           work/output folder on a Linux filesystem (default ~/cp4-local/build/out)
# Nothing private is written inside this repository.
set -euo pipefail
# unsquashfs applies the umask: with 077 the vendor files would lose their modes in the image.
umask 022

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

IDENTITY=()                       # "bin" mode: the defaults of contract.h
if [ "${1:-}" != bin ]; then
  echo "== check inputs"
  # shellcheck source=tools/check_env.sh
  . "$REPO/tools/check_env.sh" "$CP4_PRIVATE"
  IDENTITY=(-DCP4_SLUG="\"$CP4_SLUG\"" -DCP4_DEVICE_ID="\"$CP4_DEVICE_ID\"")
fi

echo "== compile"
# -flto: several KB smaller, and app0 has next to no free space.
"$ZIG" cc "${CFLAGS[@]}" -flto -std=c11 -D_GNU_SOURCE -I"$REPO/src/common" "${IDENTITY[@]}" \
  -o "$OUT/bin/cp4-mqtt" "$REPO"/src/cp4-mqtt/*.c
"$ZIG" cc "${CFLAGS[@]}" -o "$OUT/bin/cp4-video" "$REPO/src/cp4-video/cp4-video.c"
(cd "$OUT/bin" && md5sum cp4-mqtt cp4-video)
[ "${1:-}" = bin ] && exit 0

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
[ "$(stat -c %a "$ROOT/initrun.sh" "$ROOT/ezapp" | sort -u)" = 755 ] || die "the vendor files lost their modes"

echo "== overlay"
# The factory test tool t1 (~160 KB) is removed to make room in the 6 MiB app0.
[ -f "$ROOT/t1" ] || die "t1 not found: unexpected firmware build"
rm "$ROOT/t1"
install -m 755 "$OUT/bin/cp4-mqtt" "$OUT/bin/cp4-video" "$ROOT/"
install -d -m 755 "$ROOT/cp4"
install -m 600 "$CP4_PRIVATE/mqtt.pass.$CP4_SLUG" "$ROOT/cp4/mqtt.pass"
install -m 600 "$CP4_PRIVATE/video.key" "$ROOT/cp4/"
[ $NAS = 1 ] && install -m 600 "$CP4_PRIVATE/nas.conf" "$ROOT/cp4/"
sed -e "s|@MQTT_HOST@|$CP4_MQTT_HOST|" -e "s|@MQTT_PORT@|$CP4_MQTT_PORT|" \
    -e "s|@MQTT_USER@|$CP4_SLUG|" -e "s|@SERIAL@|$CP4_SERIAL|" \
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
