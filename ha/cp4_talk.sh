#!/bin/bash
# Two-way audio for the local CP4 doorbell: go2rtc backchannel (exec source with
# #backchannel=1). go2rtc writes the audio from the browser microphone to stdin;
# this script forwards it to POST /<key>/talk on the camera, which plays it on the
# outdoor speaker.
# Usage (go2rtc.yaml, next to the video source of the same stream):
#   cp4:
#     - exec:/config/scripts/cp4_stream.sh
#     - exec:/config/scripts/cp4_talk.sh#backchannel=1#audio=alaw/8000
#     - ffmpeg:cp4#audio=opus
# Keep #audio=alaw/8000: a browser sends A-law over WebRTC and go2rtc does not
# transcode the backchannel. Optional argument: the format go2rtc writes to
# stdin, matching the source's #audio=:
#   pcma      A-law 8 kHz (default; for browsers)
#   pcmu      mu-law 8 kHz
#   s16le16k  signed 16-bit little-endian, 16 kHz mono (only for senders that
#             really send 16-bit PCM, not for a browser)
# The ffmpeg:cp4#audio=opus source gives WebRTC viewers the camera's sound
# (its AAC cannot be sent over WebRTC).
#
# This script never wakes the camera: talking needs the video stream of the same
# go2rtc stream to be open, which keeps the camera awake. It connects only when
# audio arrives, drops audio while the camera is unreachable, and reconnects on
# the next audio after the camera ended a session (3 s without data, or another
# talker took over). A browser sends audio (also silence) all the time the
# microphone is open, so a session lasts as long as that; the camera decides by
# the level when to play it and when to mute its own microphone.
# Camera address and key come from /config/secrets.yaml, like cp4_stream.sh:
#   cp4_host: 192.0.2.10
#   cp4_video_key: "<the same hex key as video.key in the firmware image>"
# The program is passed with -c: stdin must stay free for the audio.
exec python3 -u -c "$(cat <<'PY'
import os, re, select, socket, sys, time
codec = sys.argv[1]
if codec not in ('pcma', 'pcmu', 's16le16k'):
    sys.exit("cp4 talk: unknown format %s" % codec)
try:
    secrets = open('/config/secrets.yaml').read()
except OSError:
    sys.exit("cp4 talk: cannot read /config/secrets.yaml")
def secret(name, pattern):
    m = re.search(r'^%s:\s*["\']?(%s)["\']?\s*(#.*)?$' % (name, pattern), secrets, re.M)
    if not m:
        sys.exit("cp4 talk: %s missing in secrets.yaml" % name)
    return m.group(1)
cam = secret('cp4_host', r'[0-9A-Za-z.:-]+')
path = "/%s/talk?codec=%s" % (secret('cp4_video_key', r'[0-9a-fA-F]{16,64}'), codec)

def connect():
    """Open a talk session; None if the camera is asleep or refuses."""
    try:
        s = socket.create_connection((cam, 8080), timeout=1)
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        s.settimeout(2)
        # No Content-Length: the body is the audio until this side closes.
        s.sendall(("POST %s HTTP/1.0\r\nContent-Type: application/octet-stream\r\n\r\n" % path).encode())
        return s
    except OSError:
        return None

def ended(s):
    """The camera answers only when it ends the session (or rejects it)."""
    r, _, _ = select.select([s], [], [], 0)
    if not r:
        return False
    try:
        line = s.recv(256).split(b"\r\n", 1)[0].decode(errors="replace")
    except OSError:
        line = ""
    if line and " 200 " not in line + " ":
        print("cp4 talk: %s" % line, file=sys.stderr)
    return True

s, retry_at = None, 0.0
while True:
    data = os.read(0, 4096)
    if not data:
        break                        # go2rtc closed the backchannel
    if s is not None and ended(s):
        s.close(); s = None
    if s is None:
        if time.monotonic() < retry_at:
            continue                 # camera unreachable: drop this audio
        s = connect()
        if s is None:
            retry_at = time.monotonic() + 2
            continue
    try:
        s.sendall(data)
    except OSError:
        s.close(); s = None
if s is not None:
    try:
        s.shutdown(socket.SHUT_WR)   # end of body: the camera plays out what it has
        s.recv(256)
    except OSError:
        pass
    s.close()
PY
)" "${1:-pcma}"
