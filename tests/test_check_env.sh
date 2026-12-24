#!/usr/bin/env bash
# tools/check_env.sh against temporary folders with made-up values. Never the real ones.
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
failures=0
cases=0

# A complete folder; arguments "NAME=value" override device.env, "NAME=-" drops the line.
folder() {
  local d="$WORK/keys" name
  local -A v=([CP4_SERIAL]=TEST12345 [CP4_MQTT_HOST]=192.0.2.1 [CP4_MQTT_PORT]=1883
              [CP4_FW_VERSION]=5.3.20)
  rm -rf "$d"
  mkdir -p "$d"
  for o in "$@"; do v[${o%%=*}]=${o#*=}; done
  for name in "${!v[@]}"; do
    [ "${v[$name]}" = - ] || printf '%s=%s\n' "$name" "${v[$name]}"
  done > "$d/device.env"
  echo "hunter2-secret" > "$d/mqtt.pass.cp4-doorbell"
  echo "00112233445566778899aabbccddeeff" > "$d/video.key"
}

# expect <exit code> <text the output must hold> <name of the case>
expect() {
  local out code
  cases=$((cases + 1))
  out=$(env -u CP4_SERIAL -u CP4_MQTT_HOST -u CP4_MQTT_PORT -u CP4_MQTT_USER -u CP4_FW_VERSION \
        -u CP4_INSTANCE bash "$REPO/tools/check_env.sh" "$WORK/keys" 2>&1)
  code=$?
  if [ "$code" != "$1" ] || [[ $out != *"$2"* ]] || [[ $out == *hunter2* ]]; then
    echo "FAIL: $3: exit $code: $out"
    failures=$((failures + 1))
  fi
}

# The identity a sourcing script gets.
identity() {
  cases=$((cases + 1))
  local got
  got=$(bash -c '. "$1" "$2" >/dev/null && echo "$CP4_SLUG $CP4_DEVICE_ID"' _ \
        "$REPO/tools/check_env.sh" "$WORK/keys")
  [ "$got" = "$1" ] || { echo "FAIL: identity: '$got', expected '$1'"; failures=$((failures + 1)); }
}

folder;                                expect 0 "" "a complete folder"
identity "cp4-doorbell cp4_doorbell"
folder CP4_MQTT_HOST=broker.local;     expect 1 IPv4 "a host name"
folder CP4_MQTT_HOST=10.0.300.1;       expect 1 IPv4 "an octet over 255"
folder CP4_MQTT_HOST=010.0.0.1;        expect 1 IPv4 "a leading zero"
folder CP4_MQTT_HOST=10.0.0;           expect 1 IPv4 "three octets"
folder "CP4_MQTT_HOST=10.0.0.1:1883";  expect 1 IPv4 "a port in the host"
for v in CP4_SERIAL CP4_MQTT_HOST CP4_MQTT_PORT CP4_FW_VERSION; do
  folder "$v=";                        expect 1 "$v" "empty $v"
  folder "$v=-";                       expect 1 "$v" "missing $v"
done
folder "CP4_SERIAL='a b'";             expect 1 CP4_SERIAL "a space in the serial"
folder CP4_MQTT_PORT=65536;            expect 1 CP4_MQTT_PORT "port too high"
folder CP4_MQTT_PORT=0;                expect 1 CP4_MQTT_PORT "port zero"
folder; : > "$WORK/keys/mqtt.pass.cp4-doorbell"; expect 1 mqtt.pass.cp4-doorbell "an empty password"
pw() { folder; printf "$1" > "$WORK/keys/mqtt.pass.cp4-doorbell"; }
long=$(printf 'a%.0s' $(seq 127))
pw "$long\n";          expect 0 ""                "a password of 127 bytes"
pw "$long";             expect 0 ""                "a password without a line feed"
pw "${long}a\n";       expect 1 "1-127 bytes"     "a password of 128 bytes"
pw "\n";               expect 1 "1-127 bytes"     "an empty first line"
pw "one\ntwo\n";      expect 1 "one line"        "a password file of two lines"
pw "one\n\n";         expect 1 "one line"        "a password file with an empty second line"
folder; mv "$WORK/keys/mqtt.pass.cp4-doorbell" "$WORK/keys/mqtt.pass"
                                       expect 1 mqtt.pass.cp4-doorbell "only the password of the old login"
folder CP4_MQTT_USER=cp4;              expect 0 "CP4_MQTT_USER is ignored" "a leftover login name"
folder; : > "$WORK/keys/video.key";    expect 1 video.key "no video key"
folder CP4_INSTANCE=Garden_1;          expect 1 CP4_INSTANCE "a bad instance name"
folder CP4_INSTANCE=abcdefghij-abcdefghij-abcdefg; expect 1 40 "a slug over 40 characters"
folder CP4_INSTANCE=garden
expect 1 mqtt.pass.cp4-doorbell-garden "an instance has its own login"
echo "hunter2-secret" > "$WORK/keys/mqtt.pass.cp4-doorbell-garden"
expect 0 "" "an instance"
identity "cp4-doorbell-garden cp4_doorbell_garden"

nas() { folder; printf "$1" > "$WORK/keys/nas.conf"; }
nas 'host=10.0.0.2\nuser=u\npass=p\nport=21\ndir=/\n'; expect 0 "" "a valid nas.conf"
nas 'host=10.0.0.2\r\nuser=u\r\npass=p\r\n';   expect 1 "Windows line endings" "nas.conf with CRLF"
nas 'host=10.0.0.2\nuser=u\nuser=v\npass=p\n'; expect 1 "duplicate key" "nas.conf with a key twice"
nas 'host=nas.local\nuser=u\npass=p\n';        expect 1 "host=" "nas.conf with a host name"
nas 'host=10.0.0.2\nuser=u\npass=p\nport=0\n'; expect 1 "port=" "nas.conf with port 0"

echo "check_env: $cases cases, $failures failed"
[ $failures = 0 ]
