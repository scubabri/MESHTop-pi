#!/bin/sh
# Build MESHtop for this Pi and install it as a systemd service.
# Run from the repository root:  sudo sh pi/install.sh
set -eu
cd "$(dirname "$0")/.."

if [ "$(id -u)" -ne 0 ]; then
  echo "Run with sudo so it can install the binary and the systemd unit." >&2
  exit 1
fi

apt-get update
apt-get install -y g++ make pkg-config libssl-dev libdbus-1-dev zlib1g-dev ca-certificates bluez

make -C pi -j"$(nproc)"
make -C pi install

if ! id meshtop >/dev/null 2>&1; then
  useradd --system --home-dir /var/lib/meshtop --create-home --shell /usr/sbin/nologin meshtop
fi
usermod -a -G dialout,bluetooth meshtop || true
install -d -o meshtop -g meshtop -m 750 /var/lib/meshtop
if [ -d /var/lib/meshtop ]; then
  chown -R meshtop:meshtop /var/lib/meshtop
fi

systemctl daemon-reload
systemctl enable --now meshtop-pi.service
echo
echo "MESHtop is running. On this Pi, open http://$(hostname -I | awk '{print $1}'):8787/"
echo "Settings and chats are in /var/lib/meshtop. See README-PI.md."
