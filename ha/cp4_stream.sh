#!/bin/bash
# On-demand source of the local CP4 doorbell for go2rtc (exec source).
# go2rtc starts it only for the first viewer and kills it after the last one,
# so the battery camera falls asleep again ~5 s later. Never run it from a timer:
# every start is a network wake, and the Wi-Fi module allows only ~99 per day.
# Usage (go2rtc.yaml):
#   cp4:    exec:/config/scripts/cp4_stream.sh        main stream, HEVC 1728x1080 + AAC
#   cp4_sd: exec:/config/scripts/cp4_stream.sh sub    sub stream,  720p + AAC
#
# The camera firmware serves MPEG-TS itself (no ffmpeg, no transcoding here): wake, connect,
# pass the bytes through. Stream URLs carry an access key: http://<camera>:8080/<key>/<stream>.
# Camera address and key are read from /config/secrets.yaml:
#   cp4_host: 192.0.2.10        (the camera's static IP)
#   cp4_video_key: "<the same hex key as video.key in the firmware image>"
# One UDP datagram to 50161 wakes the camera (~4.8 s until :8080 accepts); it is re-sent
# once after ~6 s; give up after ~20 s.
# `exec` makes go2rtc's kill reach python itself, which closes the connection.
STREAM=live.ts
[ "${1:-}" = sub ] && STREAM=sub.ts
exec python3 -u - "$STREAM" <<'PY'
import re, socket, sys, time
stream = sys.argv[1]
try:
    secrets = open('/config/secrets.yaml').read()
except OSError:
    sys.exit("cp4: cannot read /config/secrets.yaml")
def secret(name, pattern):
    m = re.search(r'^%s:\s*["\']?(%s)["\']?\s*(#.*)?$' % (name, pattern), secrets, re.M)
    if not m:
        sys.exit("cp4: %s missing in secrets.yaml" % name)
    return m.group(1)
cam = secret('cp4_host', r'[0-9A-Za-z.:-]+')
path = "/%s/%s" % (secret('cp4_video_key', r'[0-9a-fA-F]{16,64}'), stream)
def wake():
    socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(bytes.fromhex('50030000bd0c2f'), (cam, 50161))
wake()
start, resent, s = time.monotonic(), False, None
while time.monotonic() - start < 20:
    try:
        s = socket.create_connection((cam, 8080), timeout=1)
        break
    except OSError:
        if not resent and time.monotonic() - start > 6:
            wake(); resent = True
        time.sleep(0.2)
if s is None:
    sys.exit("cp4: camera did not wake up")
s.settimeout(15)
s.sendall(("GET %s HTTP/1.0\r\n\r\n" % path).encode())
buf = b""
while b"\r\n\r\n" not in buf:
    d = s.recv(4096)
    if not d:
        sys.exit("cp4: no HTTP response (wrong key?)")
    buf += d
head, _, body = buf.partition(b"\r\n\r\n")
if b" 200 " not in head.split(b"\r\n", 1)[0] + b" ":
    sys.exit("cp4: " + head.split(b"\r\n", 1)[0].decode(errors="replace"))
out = sys.stdout.buffer
try:
    if body:
        out.write(body); out.flush()
    while True:
        d = s.recv(65536)
        if not d:
            break
        out.write(d); out.flush()
except (BrokenPipeError, socket.timeout):
    pass
PY
