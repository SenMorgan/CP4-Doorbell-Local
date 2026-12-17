
#!/cp4re app0 SSH beg ---------------------------------
# Owner-authorized key-only TinySSH on TCP 2222, started from app0.
# Placed before the vendor apps so the shell survives an ezapp failure.

# The vendor rootfs has /etc/group but no root entry in /etc/passwd.
if ! grep -q '^root:' /etc/passwd 2>/dev/null; then
  echo 'root:x:0:0:root:/root:/bin/sh' >> /etc/passwd
fi
if ! grep -q '^root:' /etc/group 2>/dev/null; then
  echo 'root:x:0:' >> /etc/group
fi

# Silence the vendor login profile: /sbin/rngd prints a cosmetic line and
# /usr/sbin/psh does not exist. Replace psh lines with ":" so the surrounding
# if/else branches stay non-empty.
sed -i '/^[[:space:]]*\/sbin\/rngd/d' /etc/profile 2>/dev/null
sed -i 's#^[[:space:]]*/usr/sbin/psh.*#:#' /etc/profile 2>/dev/null

# Install the authorized key where TinySSH's login shell looks for it.
mkdir -p /root/.ssh
chmod 700 /root /root/.ssh
cp /dav/tinyssh/authorized_keys /root/.ssh/authorized_keys
chmod 600 /root/.ssh/authorized_keys

# The vendor init mounts devpts without mode/ptmxmode; remount so PTY sessions work.
if grep -q ' /dev/pts ' /proc/mounts 2>/dev/null; then
  mount -o remount,mode=620,ptmxmode=666 /dev/pts 2>/dev/null
else
  mount -t devpts -o mode=620,ptmxmode=666 devpts /dev/pts 2>/dev/null
fi
[ -e /dev/ptmx ] || ln -s /dev/pts/ptmx /dev/ptmx 2>/dev/null

# Start the listener in the background: the vendor init waits for initrun.sh.
/bin/busybox inetd -f -e /dav/inetd.conf >/dev/null 2>&1 &
#!/cp4re app0 SSH end ---------------------------------

