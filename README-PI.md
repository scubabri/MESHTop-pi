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

**Companion USB is the reliable link**, on a Pi and on a PC or VM. The Pi 5's onboard Bluetooth has dropped a bonded Heltec with `le-connection-abort-by-local` (HCI 0x3e) after a successful pair. Flash **Companion Radio (USB)**, plug the radio in, and leave **Radio link** on auto. If a serial device is present, MESHtop switches the setting to serial and does not keep scanning for Bluetooth. It prefers a stable name under `/dev/serial/by-id/` (CP210x, CH340, or Espressif USB-JTAG), then `/dev/meshtop` if the udev rule created it, and only then `/dev/ttyACM0` or `/dev/ttyUSB0`. Settings lists the by-id paths in a dropdown.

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

That installs compilers and libraries, builds `meshtop-pi`, copies it to `/usr/bin`, installs the web files and the systemd unit, creates a `meshtop` user in the `dialout` group (and `bluetooth` when that group exists), installs an optional udev rule for `/dev/meshtop`, and starts the service. BlueZ is installed when the package is available. USB serial does not need it. The same script is what you run on Ubuntu 24.04.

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

There is no `.deb` in this tree. `pi/install.sh` plus `pi/meshtop-pi.service` is the install path; the files it copies are what a package would ship (`/usr/bin/meshtop-pi`, `/usr/share/meshtop/web`, `/lib/systemd/system/meshtop-pi.service`, `/etc/udev/rules.d/99-meshtop.rules`).

## Running on Proxmox (Ubuntu VM)

A small Ubuntu 24.04 VM on Proxmox is enough. Give it **1–2 vCPU**, **1–2 GB RAM**, and **10 GB** of disk. The Heltec stays on Companion USB firmware. Proxmox hands that USB device to the VM. The guest then sees a normal serial port. Nothing in MESHtop is Pi-specific.

### Pass the Heltec through

Plug the radio into the Proxmox host. On the host:

```sh
lsusb
```

A Heltec V3 is usually Silicon Labs CP210x, **10c4:ea60**. Some boards are CH340, **1a86:7523**, or an Espressif USB-JTAG device, **303a:1001**. Note the `vendor:product` pair.

In the Proxmox UI: the VM → **Hardware** → **Add** → **USB Device** → **Use USB Vendor/Device ID**, and pick that pair. Or from the host shell, with the VM stopped or with hotplug allowed:

```sh
qm set <vmid> --usb0 host=10c4:ea60
```

Use the id from `lsusb`, not necessarily `10c4:ea60`. Start the VM.

### See it in the guest

```sh
lsusb
ls -l /dev/serial/by-id
```

You want a symlink whose name mentions CP210x, CH340, or Espressif. That path stays the same across reboots. `/dev/ttyUSB0` and `/dev/ttyACM0` do not.

### Install

```sh
sudo sh pi/install.sh
```

The `meshtop` user is added to `dialout`, so it can open the port. The installer also drops `99-meshtop.rules`, which adds `/dev/meshtop` for those three USB ids. Delete that file and run `sudo udevadm control --reload-rules` if you do not want the symlink. In the browser, **Settings → USB serial device** lists the by-id paths. **Auto (USB by-id)** is the right default.

Open `http://<vm>:8787/`.

### Move the Pi's data

On the Pi, stop the service and copy the data directory:

```sh
sudo systemctl stop meshtop-pi
sudo tar -C /var/lib -czf /tmp/meshtop-data.tgz meshtop
```

Copy `/tmp/meshtop-data.tgz` to the VM, then:

```sh
sudo systemctl stop meshtop-pi
sudo tar -C /var/lib -xzf meshtop-data.tgz
sudo chown -R meshtop:meshtop /var/lib/meshtop
sudo systemctl start meshtop-pi
```

That brings `settings.json` (area, server, password, trace clear), `chats/`, and `maps/`. The Pi's `/dev/ttyACM0` value, if it was saved, will not match the VM. Set **USB serial device** back to **Auto (USB by-id)** after the move.

### LXC instead of a VM

An unprivileged LXC container can see the radio only if the host passes the device node in (`lxc.cgroup2.devices.allow`, a bind of `/dev/ttyUSB0` or the by-id path, and the same major:minor). Those nodes are recreated when the radio reenumerates, so the bind breaks. A VM with USB vendor/product passthrough keeps the device across replugs. Prefer the VM.

## Weather beacon

If weewx is already archiving a WeatherFlow Tempest, MESHtop can read the latest observation and post a short line on the companion radio. Nothing from the weather station is sent to CoreScope. The radio code does not open the weather connection. Telemetry requests from other radios are not answered: this companion client has no telemetry-reply command, so the beacon is only the timer and **Send now**.

In Settings → Weather beacon, pick one source:

- **weewx HTTP JSON** — a loopdata or weewx-json URL, `http://` or `https://`. Flat fields (`outTemp`, `outHumidity`, `barometer`, `windDir`, `windSpeed`, `windGust`, `dayRain`) or an `observations` array.
- **JSON file** — the same document written to disk.
- **MQTT topic** — `mqtt://host:1883/wx/loop`, or `mqtt://user:pass@host:1883/topic`, as published by weewx-mqtt.
- **weewx SQLite archive** — path to `archive.sdb`, opened read-only. The newest row is the observation. Rain today is the sum of `rain` since local midnight.

The default line is `{call} WX {temp} {rh} {baro} {wind} R{rain}`, which comes out like `KA7KDX WX 42F 31% 29.98in W 5g9mph R0.00in` in US units. Tokens are `{call}` `{temp}` `{rh}` `{baro}` `{dir}` `{speed}` `{gust}` `{wind}` `{rain}`. Units are US (F, inHg, mph, inches) or metric (C, hPa, km/h, mm). The line goes to `#weather` every 15 minutes (minimum 5). The hashtag channel is created on the radio if a slot is free. Readings older than 10 minutes are not sent. The header and the Status page show the current values.

## Listen address, port, password

The service listens on **every interface of the Pi, port 8787**, with **no password**. That is your LAN, and Tailscale if the Pi is on your tailnet. It does not open a hole in your router. Do not forward port 8787 to the public internet.

In Settings you can set:

- **Listen address** and **port**. They are saved immediately and used the next time the service starts (`sudo systemctl restart meshtop-pi`). Use `127.0.0.1` if you only want the browser on the Pi itself.
- **Password**. When it is set, the page asks for it. The session is a cookie. Clear the “Clear the password” box and save to remove it.

You can also override the bind for one run:

```sh
meshtop-pi --data /var/lib/meshtop --listen 127.0.0.1 --port 8787
```

## Reverse proxy

The page and the live socket are the same origin. Put the proxy in front of port 8787 and forward both HTTP and the WebSocket on `/ws`. The browser will not stay on **live** if the proxy closes an idle socket or strips the upgrade.

nginx:

```nginx
location / {
    proxy_pass http://127.0.0.1:8787;
    proxy_http_version 1.1;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-Host $host;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header X-Forwarded-Proto $scheme;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection $http_connection;
    proxy_read_timeout 3600s;
    proxy_send_timeout 3600s;
}
```

Caddy:

```caddy
bs-meshtop.fl240.com {
    reverse_proxy 127.0.0.1:8787 {
        header_up Host {host}
        header_up X-Forwarded-Host {host}
        header_up X-Forwarded-For {remote_host}
        header_up X-Forwarded-Proto {scheme}
        transport http {
            read_timeout 3600s
            write_timeout 3600s
        }
    }
}
```

`proxy_http_version 1.1` plus the `Upgrade` and `Connection` headers are what complete the WebSocket handshake. `proxy_read_timeout 3600s` has to be longer than the server's 22 second ping. A 60 second proxy timeout still drops a quiet phone, and the badge stays on reconnecting. The service accepts `Origin` for `bs-meshtop.fl240.com` and for whatever `Host` or `X-Forwarded-Host` the proxy sends, so the upgrade is not rejected as a cross-site request.

The service logs each socket on stderr (`journalctl -u meshtop-pi`): `[ws] open ... client=<ip>` and `[ws] close code=<n> reason=... after <n>s client=<ip> ua=...`.

## Data source

Settings → **Live data**, the same three modes as the panel:

| Mode | What you see | CoreScope |
|---|---|---|
| CoreScope and my radio | Map, feed, and chatter from CoreScope. Chats from your radio. | Read only |
| CoreScope only | No radio connection. | Read only |
| My radio only | Map and feed from what your radio hears. | Not contacted |

Your radio's packets, contacts, and chats are never attached to a CoreScope request. Area lookup (a city or postcode that is not already `lat, lon`) goes to Nominatim and sends only that place name.

## Radio desk

Settings → **Radio**, and the same panel on Mesh → **Radio**, talks to the companion the way the MeshCore phone app does. USB (Companion Radio USB on a Heltec) and Bluetooth use the same commands. Nothing on this panel is sent to CoreScope.

- **Name** (`CMD_SET_ADVERT_NAME`). Save it, then say hello so other radios pick it up.
- **Hello nearby** is a zero-hop advert. **Hello everywhere** is a flood advert (`CMD_SEND_SELF_ADVERT`).
- **Location.** Type latitude and longitude, or **Use area location** to copy the map area (rounded to about a kilometre). **Include location in adverts** is the companion's location policy (`CMD_SET_ADVERT_LATLON` and `CMD_SET_OTHER_PARAMS`).
- **Region.** The same presets as the phone app (USA / Canada, EU / UK narrow and long range, Australia, New Zealand). A custom MHz / bandwidth / SF / CR row is there too. Both ask you to confirm, because a mismatch with the rest of your area means you stop hearing them (`CMD_SET_RADIO_PARAMS`). Transmit power is Low, Normal, or Max (`CMD_SET_RADIO_TX_POWER`).
- **Set clock from the Pi** (`CMD_SET_DEVICE_TIME`). The same command is sent once when the radio connects, if the Pi's clock is set.
- **Path hash size.** Read from the device-info reply (`RESP_CODE_DEVICE_INFO`, the byte added in companion firmware 1.14). Save sends `CMD_SET_PATH_HASH_MODE` (`61`, then `0`, then mode `0`/`1`/`2` for 1/2/3 bytes) and reads the radio again. 1-byte stays the recommendation. The control is off when no radio is connected, in CoreScope-only mode, or when the firmware is older than 1.14 and does not report the field. Older repeaters drop 2-byte and 3-byte messages.
- **This radio** shows model, firmware, battery, public key, and the stats block (noise, RSSI, SNR, uptime, heard, sent) when the firmware answers `CMD_GET_STATS`.
- **Channels.** Add Public, a `#hashtag`, a new private channel, or paste a `meshcore://channel/add?name=…&secret=…` link. Rename a slot, optionally replace its secret, or remove it (`CMD_SET_CHANNEL`). Remove asks first.
- **Contacts.** List, open a chat, share with radios in direct range (`CMD_SHARE_CONTACT`), reset the saved path (`CMD_RESET_PATH`), or remove (`CMD_REMOVE_CONTACT`). Remove and reset path ask first. Favourite is on Mesh → Contacts.
- **Messages.** Mesh → Chats sends direct messages and channel messages and shows sending / sent / delivered / failed. Chatter has a composer when that channel is also on the radio, and shows the delivery word on messages you sent. A direct message can also be started from a contact.
- **Repeaters and rooms.** Mesh → Repeaters: login (guest or admin), status, neighbours, CLI, trace, and path discovery. **Who can hear me** is on that tab too.
- **Reboot** asks first (`CMD_REBOOT`). **Change radio PIN** asks first and only affects the next Bluetooth connection (`CMD_SET_DEVICE_PIN`). Put the same PIN in Settings so the Pi can answer it.
- **Auto-add.** Turn off if you do not want every heard radio kept as a contact.

Checked against the fake companion (it acks these frames and the published state updates). Not re-run on a Heltec V3 over USB in this pass. The bytes are the same ones the panel sends.

### Phone-app checklist

| Phone app | On this desk |
|---|---|
| DMs and channel messages, with sending / sent / delivered / failed | Yes. Delivered and failed need a real ack from the mesh. The fake companion only advances a send to sent. |
| Contacts: list, favourite, remove, reset path, share | Yes |
| Adverts, zero-hop and flood | Yes |
| Name, location, include location in adverts | Yes |
| Region presets, custom radio params, TX power | Yes, with a confirm on region changes |
| Clock set from the phone | Yes, from the Pi's clock |
| Battery, model, firmware, stats | Yes, when the firmware reports them |
| Channels: public, hashtag, private, share link, rename, remove | Yes. Paste a share link. There is no camera QR scanner. |
| Repeater / room login, status, neighbours, admin CLI | Yes |
| Trace and path discovery, who can hear me | Yes |
| Reboot, Bluetooth PIN on the radio | Yes, both ask first |
| Push notifications, background BLE while the phone is locked | Not applicable. The Pi keeps the USB or Bluetooth session. |
| Flashing firmware, or a full file browser of the radio's flash | Not in the companion command set this client speaks |
| Sensor telemetry charts | Not decoded. The telemetry flag in the companion's other-params byte is kept and sent back unchanged when location or auto-add is saved. Map markers still show a sensor's role. |

## CoreScope

Set **CoreScope server** to the instance for your region, and **Area** to a city, postcode, or `lat, lon`. **Radius** is how far around that point the My Nodes silence check and the first map view use.

The client loads `/api/observers`, `/api/nodes`, `/api/channels`, channel history, and node health with HTTPS GET, and subscribes to `/ws` for the live feed. It never POSTs.

## Demo mode

No radio and no CoreScope:

```sh
meshtop-pi --demo --data /tmp/meshtop-demo
```

Fake packets are drawn around the saved area (Chicago until you change it) and a fake companion answers the real frame format, so Map, Feed, Chatter, My Nodes, and Mesh all have something to show. Settings can turn demo mode on and off too. While it is on, CoreScope is not contacted.

## Map lines and raw packets

A path is drawn when at least two positions can be placed: the sender, any hop whose 1–3 byte key prefix matches a located node (CoreScope directory or a radio contact; the nearest match wins), and the station that heard it (a CoreScope observer, or your radio). Hops that don't match are skipped instead of dropping the packet. Your radio's receive log is included while CoreScope is also on, so a packet you heard becomes a line ending at your radio. The map corner counts packets seen, lines drawn, and packets with no position. The same step that counts a packet appends it to a ring of the latest 500. That ring is not cleared when the radio reconnects. The page loads the whole ring, and later updates add only new sequence numbers, so rows do not disappear on the next refresh. **Packets** in the sidebar is that stream from both sources (type, who, path prefixes and names, SNR/RSSI, hex payload), with pause, clear, and filters. Pause freezes the rows on screen while new packets keep buffering. Clear is the only thing that empties the list, and that cutoff is saved on the Pi the same way map traces are. The service logs `[packets] seen N logged M corescope … radio …` as traffic arrives. Feed, Chatter, Packets, My Nodes, and the Mesh lists each have a **Newest first / Oldest first** toggle. The choice is remembered in the browser, and live rows stay in that order. The view follows the newest end until you scroll away.

## Map traces

Packet paths are drawn on the map from the live feed. A path that arrives while the map is open draws the way the panel does: the stroke grows along the hops, a dot leads it with a short bright tail, and a ring pulses at the start and again at the end (`mapRoute` / `fxDraw` in `src/ui/ui_map.cpp`). Paths already on the map when the page opens stay still. **Clear traces** hides the lines already on the map, including one still in motion, and remembers that moment on the Pi, using the Pi's clock. Lines from packets that arrive afterward still draw, and a reload does not put the cleared lines back. Other browsers on the same Pi follow the same cutoff. **Map traces fade after** in Settings drops older lines the same way (0 keeps them). The Feed list is unchanged; only the path lines are affected.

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
- `src/core` — shared with the panel. The Pi desk calls a few extra companion methods (clock, updating a channel secret). The panel build still compiles them.

The browser UI is not the LVGL UI. LVGL stays the panel and the desktop simulator.

## What was not run on hardware

This tree was built and tested on x86_64 Linux, including the demo web UI, a pseudoterminal standing in for USB, and the fake companion answering name, region, location, clock, advert, channel, and channel-send frames. The new Radio desk buttons were **not** clicked on a live Heltec V3. Companion USB on a Pi 5 and Chatter's channel list were confirmed earlier. Expect to confirm on the Pi:

- The USB port name (`/dev/serial/by-id/…` is the stable one).
- BLE pairing on a Pi 3 with a Heltec V4. The agent is KeyboardOnly, answers `RequestPasskey` with a uint32 while Connect or Pair is still in flight, and skips Pair when BlueZ already has the radio paired or trusted. That path is not confirmed on Brian's radio yet. If it still fails, pair once with `bluetoothctl` (see above) and restart the service.
- ATT MTU. Bookworm's BlueZ negotiates it. A very small MTU would truncate companion frames; USB does not have that limit.
- A real CoreScope directory for your region (the parser follows the same fields as the panel).

## Privacy, again

The companion code (`src/core/companion.*`, `pi/src/serial_link.*`, `pi/src/ble_link.*`, `pi/src/fake_radio.*`) does not open sockets. `pi/src/corescope.cpp` is the only file that connects out, and `coreGet` / `startWs` return immediately when CoreScope is off or demo mode is on. The browser on your LAN receives your chats because that is the screen; they are not uploaded.
