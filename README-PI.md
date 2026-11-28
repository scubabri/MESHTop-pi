# MESHtop on a Raspberry Pi

The same desk screen as the CrowPanel build — live map, feed, CoreScope chatter, My Nodes, and a MeshCore companion client — as a headless service. You open it in a browser on your LAN, or over Tailscale. The panel firmware in this repo is unchanged.

Nothing from your own radio is sent to CoreScope or anywhere else. The Pi only reads CoreScope. In **radio only** mode it never contacts CoreScope at all. `tools/privacy_check.py` checks the Pi code as well as the panel.

## What you need

- Raspberry Pi OS Bookworm, 64-bit. Aimed at a Pi 4 or 5. A Pi 3B+ or Zero 2 W on 64-bit Bookworm can run it too; give it a little time on the first directory load, and prefer USB serial over Bluetooth on the Zero 2 W.
- A Heltec V4 (or any MeshCore companion) with **one** of:
  - **Companion Radio USB** firmware, plugged into the Pi, or
  - **Companion Radio BLE** firmware, with BlueZ doing the PIN pairing.
- A CoreScope server for your area, if you want the wider network and not only what your radio hears. The default is `https://corescope.chicagolandmesh.org`. Change it in Settings.

A companion talks to one host at a time. Disconnect the phone app before the Pi connects.

## Flash the companion

Use [flasher.meshcore.io](https://flasher.meshcore.io) and pick your Heltec board.

**Companion USB is the reliable link on a Pi**, including a Pi 5. The Pi 5's onboard Bluetooth has dropped a bonded Heltec with `le-connection-abort-by-local` (HCI 0x3e) after a successful pair. Flash **Companion Radio (USB)**, plug the radio into the Pi, and leave **Radio link** on auto. If a serial device is present, MESHtop switches the setting to serial and does not keep scanning for Bluetooth. The port is usually `/dev/ttyACM0` or a stable name under `/dev/serial/by-id/` (an Espressif USB JTAG device is normal).

- **USB:** flash **Companion Radio (USB)**. The Pi speaks the serial frame format (`<` length payload from the Pi, `>` length payload from the radio).
- **Bluetooth:** flash **Companion Radio (BLE)** only if you want it. The PIN is the one on the radio's screen. It is often not `123456` (a Heltec in testing showed `370317`). Put that PIN in Settings before the first connection. The Pi is a BLE central on the Nordic UART service, the same way the phone app is, and the phone has to be disconnected first.

You can switch later. Settings → Radio link: **auto** (USB if a serial device is present, otherwise Bluetooth), **serial**, or **ble**. Put the radio's PIN in Settings before the first Bluetooth connection.

### If Bluetooth pairing fails

`journalctl -u meshtop-pi -f` should show `agent RequestPasskey` and then `reply uint32 sent` while it is still connecting. If the journal says `Authentication Canceled` and the passkey line comes after that, or pairing never finishes, bond the radio once with `bluetoothctl` and MESHtop will reuse it:

```
bluetoothctl
power on
agent KeyboardOnly
default-agent
scan on
```

Wait until the radio shows up (the name starts with `MeshCore`), then, using its address:

```
pair AA:BB:CC:DD:EE:FF
```

Type the radio's PIN and press enter.

```
trust AA:BB:CC:DD:EE:FF
quit
sudo systemctl restart meshtop-pi
```

A radio BlueZ already marks paired or trusted is connected without calling Pair again. Set **Radio link** to **ble** if a USB serial gadget is also plugged in and auto mode keeps choosing that.

## Install

On the Pi, from a checkout of this repo:

```sh
sudo sh pi/install.sh
```

That installs compilers and libraries, builds `meshtop-pi`, copies it to `/usr/bin`, installs the web files and the systemd unit, creates a `meshtop` user in the `dialout` and `bluetooth` groups, and starts the service.

Open `http://<the-pi>:8787/` from a phone or laptop on the same network.

Data lives in `/var/lib/meshtop`:

- `settings.json` — server, area, data source, PIN, optional password, listen address
- `chats/<radio key>.txt` — saved companion chats, same line format as the panel's SD card
- `maps/` — optional offline `.pmtiles` packs (see below)

Useful commands:

```sh
systemctl status meshtop-pi
journalctl -u meshtop-pi -f
sudo systemctl restart meshtop-pi
```

### By hand

```sh
sudo apt install g++ make pkg-config libssl-dev libdbus-1-dev zlib1g-dev ca-certificates bluez
make -C pi -j"$(nproc)"
sudo make -C pi install
sudo useradd --system --home-dir /var/lib/meshtop --create-home --shell /usr/sbin/nologin meshtop
sudo usermod -a -G dialout,bluetooth meshtop
sudo install -d -o meshtop -g meshtop -m 750 /var/lib/meshtop
sudo systemctl daemon-reload
sudo systemctl enable --now meshtop-pi
```

There is no `.deb` in this tree. `pi/install.sh` plus `pi/meshtop-pi.service` is the install path; the files it copies are what a package would ship (`/usr/bin/meshtop-pi`, `/usr/share/meshtop/web`, `/lib/systemd/system/meshtop-pi.service`).

## Listen address, port, password

The service listens on **every interface of the Pi, port 8787**, with **no password**. That is your LAN, and Tailscale if the Pi is on your tailnet. It does not open a hole in your router. Do not forward port 8787 to the public internet.

In Settings you can set:

- **Listen address** and **port**. They are saved immediately and used the next time the service starts (`sudo systemctl restart meshtop-pi`). Use `127.0.0.1` if you only want the browser on the Pi itself.
- **Password**. When it is set, the page asks for it. The session is a cookie. Clear the “Clear the password” box and save to remove it.

You can also override the bind for one run:

```sh
meshtop-pi --data /var/lib/meshtop --listen 127.0.0.1 --port 8787
```

## Data source

Settings → **Live data**, the same three modes as the panel:

| Mode | What you see | CoreScope |
|---|---|---|
| CoreScope and my radio | Map, feed, and chatter from CoreScope. Chats from your radio. | Read only |
| CoreScope only | No radio connection. | Read only |
| My radio only | Map and feed from what your radio hears. | Not contacted |

Your radio's packets, contacts, and chats are never attached to a CoreScope request. Area lookup (a city or postcode that is not already `lat, lon`) goes to Nominatim and sends only that place name.

## CoreScope

Set **CoreScope server** to the instance for your region, and **Area** to a city, postcode, or `lat, lon`. **Radius** is how far around that point the My Nodes silence check and the first map view use.

The client loads `/api/observers`, `/api/nodes`, `/api/channels`, channel history, and node health with HTTPS GET, and subscribes to `/ws` for the live feed. It never POSTs.

## Demo mode

No radio and no CoreScope:

```sh
meshtop-pi --demo --data /tmp/meshtop-demo
```

Fake packets are drawn around the saved area (Chicago until you change it) and a fake companion answers the real frame format, so Map, Feed, Chatter, My Nodes, and Mesh all have something to show. Settings can turn demo mode on and off too. While it is on, CoreScope is not contacted.

## Offline map packs

Online tiles are OpenStreetMap, loaded by the browser. Dark mode inverts those tiles so the night map does not need a tile API key. To use a pack from [tools/mappack](tools/mappack/README.md), copy it to:

```
/var/lib/meshtop/maps/<name>/<name>.pmtiles
```

Raster PNG or JPEG packs are served at `/tiles/{z}/{x}/{y}`. The page still defaults to online tiles; a pack is listed on Status. Vector packs are refused (the reader only returns PNG and JPEG bytes).

## Build and tests

```sh
make -C pi
make -C pi test
python3 tools/privacy_check.py
```

Tests cover JSON, the USB frame decoder, the fake companion (it must reach “connected” with contacts and channels), the privacy gate (radio-only mode opens no socket), a pseudoterminal loopback of the serial port, and the demo web server.

GitHub Actions (`.github/workflows/pi.yml`) builds and runs that on `ubuntu-latest` and `ubuntu-24.04-arm`.

## Layout

- `pi/src` — Linux process: settings on disk, CoreScope client, USB serial, BlueZ, HTTP + WebSocket, demo radio
- `pi/web` — the browser UI (Leaflet 1.9.4 is vendored under `pi/web/vendor`)
- `src/core`, `src/app/demo.cpp`, `src/app/radio_bridge.cpp` — shared with the panel, unmodified

The browser UI is not the LVGL UI. LVGL stays the panel and the desktop simulator.

## What was not run on hardware

This tree was built and tested on x86_64 Linux, including the demo web UI and a pseudoterminal standing in for USB. It was **not** plugged into a Heltec V4, and BlueZ was not paired with a live radio. Expect to confirm on the Pi:

- The USB port name (`/dev/serial/by-id/…` is the stable one).
- BLE pairing on a Pi 3 with a Heltec V4. The agent is KeyboardOnly, answers `RequestPasskey` with a uint32 while Connect or Pair is still in flight, and skips Pair when BlueZ already has the radio paired or trusted. That path is not confirmed on Brian's radio yet. If it still fails, pair once with `bluetoothctl` (see above) and restart the service.
- ATT MTU. Bookworm's BlueZ negotiates it. A very small MTU would truncate companion frames; USB does not have that limit.
- A real CoreScope directory for your region (the parser follows the same fields as the panel).

## Privacy, again

The companion code (`src/core/companion.*`, `pi/src/serial_link.*`, `pi/src/ble_link.*`, `pi/src/fake_radio.*`) does not open sockets. `pi/src/corescope.cpp` is the only file that connects out, and `coreGet` / `startWs` return immediately when CoreScope is off or demo mode is on. The browser on your LAN receives your chats because that is the screen; they are not uploaded.
