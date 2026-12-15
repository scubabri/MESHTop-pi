#!/bin/sh
# Build MESHtop and install it as a systemd service.
# Works on Raspberry Pi OS and on Ubuntu 24.04 (including an x86_64 VM).
# Run from a checkout:  sudo sh pi/install.sh
set -eu
cd "$(dirname "$0")/.."

if [ "$(id -u)" -ne 0 ]; then
  echo "Run with sudo so it can install the binary and the systemd unit." >&2
  exit 1
fi

if ! command -v apt-get >/dev/null 2>&1; then
  echo "This installer uses apt. On another distro, install g++, make, pkg-config, OpenSSL, libdbus, and zlib, then: sudo make -C pi install" >&2
  exit 1
fi

apt-get update
apt-get install -y g++ make pkg-config libssl-dev libdbus-1-dev zlib1g-dev libsqlite3-dev ca-certificates
# Bluetooth is optional. USB serial does not need BlueZ. A missing package must not abort the install.
if ! apt-get install -y bluez; then
  echo "bluez was not installed. USB serial still works. Bluetooth pairing will not."
fi

jobs="$(nproc 2>/dev/null || echo 1)"
# The version string is compiled into the binary. A web-only pull leaves make
# thinking the binary is current, so Status kept showing an older hash.
rev="$(git rev-parse --short HEAD 2>/dev/null || echo dev)"
built="pi/build/.gitrev"
if [ ! -x pi/build/meshtop-pi ] || [ "$(cat "$built" 2>/dev/null || true)" != "$rev" ]; then
  rm -f pi/build/meshtop-pi pi/build/meshtop-pi-test
fi
make -C pi -j"$jobs"
printf '%s\n' "$rev" > "$built"
make -C pi install

if ! id meshtop >/dev/null 2>&1; then
  nologin=/usr/sbin/nologin
  [ -x "$nologin" ] || nologin=/usr/bin/nologin
  useradd --system --home-dir /var/lib/meshtop --create-home --shell "$nologin" meshtop
fi

groups=dialout
drop=/etc/systemd/system/meshtop-pi.service.d
mkdir -p "$drop"
if getent group bluetooth >/dev/null 2>&1; then
  groups="$groups,bluetooth"
  printf '%s\n' '[Service]' 'SupplementaryGroups=dialout bluetooth' > "$drop/bluetooth.conf"
else
  rm -f "$drop/bluetooth.conf"
fi
usermod -a -G "$groups" meshtop || true

install -d -o meshtop -g meshtop -m 750 /var/lib/meshtop
if [ -d /var/lib/meshtop ]; then
  chown -R meshtop:meshtop /var/lib/meshtop
fi

if [ -d /etc/udev/rules.d ]; then
  install -m 644 pi/99-meshtop.rules /etc/udev/rules.d/99-meshtop.rules
  if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
    udevadm trigger --subsystem-match=tty || true
  fi
fi

if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
  systemctl daemon-reload
  systemctl enable meshtop-pi.service
  systemctl restart meshtop-pi.service
else
  echo "systemd is not running here. The binary is installed; start meshtop-pi when systemd is up."
fi

ip=""
if command -v hostname >/dev/null 2>&1; then
  ip="$(hostname -I 2>/dev/null | awk '{print $1}')"
fi
echo
echo "MESHtop is installed. Open http://${ip:-this-machine}:8787/"
echo "Settings and chats are in /var/lib/meshtop. USB serial uses /dev/serial/by-id/ when it exists."
echo "See README-PI.md, including 'Running on Proxmox (Ubuntu VM)'."
