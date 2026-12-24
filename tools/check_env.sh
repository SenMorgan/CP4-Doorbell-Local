#!/usr/bin/env bash
# Checks the device folder before anything is built from it.
#
# Usage: tools/check_env.sh <CP4_PRIVATE>, or ". tools/check_env.sh <CP4_PRIVATE>",
# which also leaves the device.env values, CP4_SLUG, CP4_DEVICE_ID and NAS (0/1).
# Prints no file contents.

die() { echo "error: $*" >&2; exit 1; }

ipv4() {
  local o
  [[ $1 =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]] || return 1
  for o in ${1//./ }; do
    case $o in 0?*) return 1;; esac
    [ "$o" -le 255 ] || return 1
  done
}

CP4_PRIVATE=${1:?usage: check_env.sh CP4_PRIVATE}
[ -f "$CP4_PRIVATE/device.env" ] || die "missing $CP4_PRIVATE/device.env (copy device.env.example)"
unset CP4_SERIAL CP4_MQTT_HOST CP4_MQTT_PORT CP4_MQTT_USER CP4_FW_VERSION CP4_INSTANCE
# shellcheck source=/dev/null
. "$CP4_PRIVATE/device.env"
for v in CP4_SERIAL CP4_MQTT_HOST CP4_MQTT_PORT CP4_FW_VERSION; do
  [ -n "${!v:-}" ] || die "$v is not set in device.env"
done
# The values end up in a root shell script on the camera: allow only plain tokens.
[[ $CP4_SERIAL =~ ^[A-Za-z0-9_-]{1,63}$ ]] || die "CP4_SERIAL: letters, digits, _ and - only"
ipv4 "$CP4_MQTT_HOST" || die "CP4_MQTT_HOST: an IPv4 address (the camera resolves no names)"
[[ $CP4_MQTT_PORT =~ ^[1-9][0-9]{0,4}$ ]] && [ "$CP4_MQTT_PORT" -le 65535 ] ||
  die "CP4_MQTT_PORT: 1-65535"
[[ $CP4_FW_VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "CP4_FW_VERSION: digits like 5.3.20 only"

# Identity: slug = topic root = client id = broker login. CP4_INSTANCE tells a
# second camera apart.
CP4_SLUG=cp4-doorbell
if [ -n "${CP4_INSTANCE:-}" ]; then
  [[ $CP4_INSTANCE =~ ^[a-z0-9]+(-[a-z0-9]+)*$ ]] ||
    die "CP4_INSTANCE: lower case letters and digits, words joined by -"
  CP4_SLUG=$CP4_SLUG-$CP4_INSTANCE
fi
[ ${#CP4_SLUG} -le 40 ] || die "CP4_INSTANCE: $CP4_SLUG is longer than 40 characters"
CP4_DEVICE_ID=${CP4_SLUG//-/_}
[ -z "${CP4_MQTT_USER:-}" ] || [ "$CP4_MQTT_USER" = "$CP4_SLUG" ] ||
  echo "note: CP4_MQTT_USER is ignored, the broker login is $CP4_SLUG"

# One password file per login: the file of an earlier login stays for a rollback build.
for f in "mqtt.pass.$CP4_SLUG" video.key; do
  [ -s "$CP4_PRIVATE/$f" ] || die "missing $CP4_PRIVATE/$f"
done
# cp4-mqtt takes the first line, at most 127 bytes. A wrong file would only show on the
# camera, as a refused login and no events. Never print any of it.
P="$CP4_PRIVATE/mqtt.pass.$CP4_SLUG"
[ "$(tail -n +2 "$P" | wc -c)" -eq 0 ] || die "mqtt.pass.$CP4_SLUG: the password must be one line"
L=$(head -n1 "$P" | tr -d '\r\n' | wc -c)
[ "$L" -ge 1 ] && [ "$L" -le 127 ] || die "mqtt.pass.$CP4_SLUG: the password must be 1-127 bytes"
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
  ipv4 "$(sed -n 's/^host=//p' "$N")" || die "nas.conf: host= is not an IPv4 address"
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
