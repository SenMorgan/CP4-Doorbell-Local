#!/bin/sh
# Run ON THE CAMERA (busybox sh): set the 720p sub stream codec in the video
# encoder settings that ezapp keeps in RAM.
# Usage: sh cp4_sub_codec.sh 1   (H.264)  |  10 (H.265, rollback)
#        sh cp4_sub_codec.sh check   (read only)
# Every guard must pass or nothing is written. Saved to flash only when
# the camera next goes to sleep cleanly; effective from the following wake.
set -eu
want=${1:-check}
case "$want" in 1|10|check) ;; *) echo "ERR usage: 1|10|check"; exit 2;; esac
fail() { echo "ERR $1"; exit 1; }
pid=$(ps | awk '$NF=="/dav/ezapp" {print $1}')
case "$pid" in ''|*[!0-9]*) fail no_unique_ezapp;; esac
[ "$(md5sum /proc/$pid/exe | awk '{print $1}')" = 8a4f3c1bf4f850318a17fae01305c20b ] || fail unsupported_ezapp
rd() { dd if=/proc/$pid/mem bs=4 skip=$(( $1 / 4 )) count=1 2>/dev/null | hexdump -v -e '1/4 "%u"'; }
reg=$(( 0x66f8d0 + 5 * 0x28 ))
[ "$(rd $(( reg + 0x10 )))" = "$(( 0x14834c ))" ] || fail layout_guard_mismatch
d=$(rd $reg)
[ "$d" -gt 0 ] && [ $(( d % 4 )) -eq 0 ] || fail bad_data_ptr
st=$(rd $(( d + 0x30 ))); enc=$(rd $(( d + 0x34 ))); res=$(rd $(( d + 0x38 )))
br=$(rd $(( d + 0x4c ))); num=$(rd $(( d + 0x90 ))); enc0=$(rd $(( d + 0x04 )))
echo "pid=$pid data=$(printf 0x%08x $d) num=$num main_codec=$enc0 sub: kind=$st codec=$enc res=$res bitrate=$br"
[ "$num" = 2 ] && [ "$st" = 3 ] && [ "$res" = 19 ] && [ "$br" = 786432 ] || fail unexpected_layout
case "$enc" in 1|10) ;; *) fail unexpected_codec;; esac
[ "$want" = check ] && { echo "OK check only"; exit 0; }
[ "$enc" = "$want" ] && { echo "OK already $want"; exit 0; }
printf "\\$(printf %03o $want)\\000\\000\\000" | dd of=/proc/$pid/mem bs=1 seek=$(( d + 0x34 )) count=4 conv=notrunc 2>/dev/null
now=$(rd $(( d + 0x34 )))
[ "$now" = "$want" ] || fail "verify_failed read=$now"
echo "OK codec $enc -> $now (persists at next clean sleep)"
