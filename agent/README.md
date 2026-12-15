# Notes for future work

## Radio first

MeshCore must never depend on the internet.

Every feature works fully on the radio alone: names, hop resolution, last heard, the map, delivery, and tools. CoreScope and any other internet data only enrich a screen when that source is reachable. Label it as CoreScope when you show it. If CoreScope is off, unreachable, or slow, the radio path still renders. Do not block, wait, retry in the UI thread, or raise an error because a directory or feed did not answer.

Last heard follows that order: a directory `last_seen` only when CoreScope is enabled and reachable right now (label `CoreScope`), otherwise the time this radio heard the hop on the Pi clock (label `radio`), otherwise `never heard`. A missing directory timestamp is not a failure.

## Region is a flood scope, not the map area

The channel header "Region" is the MeshCore flood scope (a transport code), never `S.area`. Repeaters match the first two transport-code bytes with HMAC-SHA256 of the packet under a key that is the first 16 bytes of SHA-256 of `#` plus the lowercase code. `*` is unscoped traffic and is sent with no transport code.

The companion protocol, from current MeshCore firmware:

- Firmware code 8+ accepts `CMD_SET_FLOOD_SCOPE_KEY` (54) before a flood. `[54, 0, key16]` sets the override, `[54, 0]` clears it so the radio's default applies.
- Firmware code 11+ (companion 1.15) stores the default on the radio with `CMD_SET_DEFAULT_FLOOD_SCOPE` (63) and reads it with 64. The frame is a 31-byte name (no `#`) plus the 16-byte key. `[63]` alone clears it.
- Firmware code 12+ accepts `[54, 1]` to force that one send unscoped even when a default is stored.
- A per-channel scope is not stored on the radio (the firmware still has a TODO for that). The app keeps it and sends command 54 before each of that channel's messages. Channels with no scope, and the first direct message to a contact, use the default.

Older firmware gets no scope command. The controls stay disabled. A named scope shortens the text cap from 150 to 140 characters. A fresh install's code list is `*` only, plus the radio's stored default (firmware code 11+) and any channel override. A saved list is left as it is. `*` cannot be removed. When CoreScope is reachable, nearby repeater scopes can be offered as suggestions; they are never selected on their own, and nothing is suggested while CoreScope is off or offline.
