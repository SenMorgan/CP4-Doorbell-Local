# Security

- Use it only on a trusted LAN, ideally an isolated IoT VLAN. The stream key
  travels in the URL over plain HTTP, and the MQTT login over plain TCP.
  Whoever has the key can watch the camera and talk through its speaker.
- Never expose port 8080, the optional SSH port 2222 or the wake port to the
  internet.
- Clip upload uses plain FTP: the login and the video cross the LAN
  unencrypted. Give the camera its own FTP account that can write to one
  folder only, and allow only the camera's address to reach the FTP ports.
- A built image contains your MQTT password, stream key, FTP login and SSH
  host key.
  Never share or publish `custom.dav`: besides your secrets, it is built from
  the vendor's firmware, which must not be redistributed. Delete `ezviz.dav`
  from the SD card after flashing.

## Recording and privacy

The camera records video and audio of your door
area and can upload clips to a server. You are responsible for using it
lawfully: tell people where required, and mind shared corridors,
neighbours' doors and local CCTV and data-protection rules (GDPR in the
EU).
