# RealMesh Firmware - ESP32 Implementation

Firmware 1.0.0, radio protocol 4. Buttons: USR press = next screen, hold 3 s = SOS to everyone.

Reference documents: [PROTOCOL.md](PROTOCOL.md) (the radio protocol, byte by
byte), [API.md](API.md) (BLE commands and events, serial console, OTA, MQTT),
[HARDWARE_TEST.md](HARDWARE_TEST.md) (testing two nodes over USB, in Serbian),
[DESIGN.md](DESIGN.md) (the idea, in Serbian), [ROADMAP.md](ROADMAP.md).

ESP32-S3 firmware for RealMesh mesh networking nodes with LoRa radio and e-ink display.

## Hardware Support

- **Primary**: Heltec Wireless Paper (ESP32-S3 + SX1262 + 2.13" e-ink)
- **Radio**: SX1262 LoRa @ 869.525 MHz (EU)
- **Display**: GxEPD2_213_FC1 (250x122px e-ink)
- **Platform**: ESP32-S3 with Arduino framework

## Features

### 📡 LoRa Mesh Networking
- **Frequency**: 869.525 MHz (EU 869.4-869.65 MHz sub-band: 10% duty cycle, up to 500 mW ERP)
- **Airtime budget**: at most 9% of any hour; every packet's airtime is calculated before sending
- **Spreading Factor**: SF12 (maximum range)
- **Bandwidth**: 125 kHz
- **TX Power**: 20 dBm
- **Coding Rate**: 4/5
- **Range**: Several kilometers line-of-sight

### 🌐 Mesh Routing
- Public messages ("svet") are flooded with a hop limit; a relay is cancelled
  when a neighbour already passed the same message on. Relays wait in slots one
  packet airtime long, so two relays that can't hear each other rarely collide
- A packet sent along a route is sent again at once (up to twice) when the
  next node isn't heard passing it on, so one lost hop doesn't cost the whole
  end-to-end retry
- Routes are learned from ordinary traffic; a personal message with a known
  route is relayed only by the next hop, otherwise it is flooded
- Personal messages are acknowledged and retried; the app is told whether each
  one was delivered
- No periodic heartbeats: a node listens for 30 s, announces itself once, then
  only every 6 hours or when its name or role changes
- Priority queue (emergency > direct > control > public), listen-before-talk (CAD)
- Two roles: **client** (carried, saves battery) and **backbone** (fixed,
  powered, relays for others). A client that hears a backbone node leaves the
  first try of a flood to it
- Routes on demand: with no known route, a node asks once (`ROUTE_REQUEST`);
  the target or a backbone node that heard it recently answers, and every node
  on the way learns the route. With no answer in 20 s the message is flooded
- Protocol 3: 18-byte header, CRC-16 over the whole packet, messages up to
  400 bytes sent in up to 4 parts

See [ROADMAP.md](ROADMAP.md) for what is done and what comes next.

### 📟 E-ink Display
- **Home**: address, nodes in the mesh, new messages
- **Messages**: the two newest messages; long press replies to the last direct one
- **Quick message**: pick a ready text with the button and send it, no phone needed
- **Neighbours**: nodes heard directly, with signal and age
- **About**: role, uptime, pairing PIN
- Cyrillic and other letters the screen font lacks are shown in Latin letters
- Smart refresh (only on content changes)
- USR button: short press = next screen, long press = act on the screen, 3 s = SOS
- Low power consumption

### 💬 Messaging
- Public channel "svet" (world/everyone) - broadcast to all nodes
- Direct messaging between nodes (node@domain format)
- Message queue and delivery tracking
- Direct messages encrypted end to end (X25519 key exchange, AES-128-CCM).
  Keys are pinned on first use; a changed key is reported, and both people can
  compare a security code of 12 characters, like `3FA2 91C0 7D4E` (`code`)
- Range test: a series of traceroutes to one node with loss and signal stats
- CLI and BLE API interfaces

### 🔷 Bluetooth LE API
- Mobile app integration
- Device name: `RealMesh-XXXX` (last 4 MAC chars)
- Service UUID: `12345678-1234-1234-1234-123456789abc`
- Real-time notifications for incoming messages
- JSON-based command/response protocol

### 🖥️ Serial CLI
- Interactive command-line interface
- Commands: `status`, `send`, `broadcast`, `scan`, `name`, `role`, `power`, `pin`,
  `key`, `code`, `encrypt`, `trace`, `range`, `reboot` (see below)
- Real-time logging and debugging
- Node configuration

## Quick Start

### 1. Install PlatformIO

```bash
# Via pip
pip install platformio

# Or use VS Code extension
```

### 2. Build and Upload

```bash
# Navigate to firmware directory
cd RealMesh-Firmware

# Build for Heltec Wireless Paper
pio run -e heltec_wireless_paper --target upload

# Monitor serial output
pio device monitor

# Combined upload + monitor
pio run -e heltec_wireless_paper --target upload && pio device monitor
```

### 3. First Boot

Device will:
1. Initialize e-ink display
2. Generate unique node identity (or load stored)
3. Start LoRa radio
4. Begin network discovery
5. Display node address on screen
6. Start BLE advertising

## CLI Commands

Once connected via serial (`pio device monitor` @ 115200 baud):

```bash
# View node status
status

# Send direct message
send dale@dale Hello from node!

# Broadcast to public channel
broadcast Hello everyone!

# Change node name (requires reboot)
name mynodename mydomain

# Scan for nearby nodes
scan

# Path to a node, with the signal on each hop
trace deki@zemun

# Role: client (carried) or backbone (fixed, powered, relays for others)
role backbone

# Power saving on client nodes: 80 MHz CPU, slower BLE advertising, no LED blink
power save
power full

# Pairing PIN for the phone; "pin new" makes a new one, "forget" unpairs phones
pin

# Encryption: own key, security code with a node, forget a changed key, on/off
key
code deki@zemun
forgetkey deki@zemun
encrypt on

# Range test: 20 traceroutes, one every 30 s ("range stop" ends it)
range deki@zemun 20 30

# Radio region: frequency, power limit and duty cycle (after restart)
region EU_868

# Private channels: only nodes with the key read them
channel add porodica
channel remove porodica

# Remote admin of backbone nodes (encrypted; the node must list you)
admin add ana@beograd
admin send krov@zemun status

# Home Assistant over Wi-Fi (MQTT)
mqtt wifi MyWifi secret
mqtt server 192.168.1.10 1883
mqtt on

# Map: battery and positions heard nearby; share this node's position
map
map share on

# Reboot device
reboot

# Show help
help
```

## BLE API

### Connection
- Service UUID: `12345678-1234-1234-1234-123456789abc`
- Characteristic UUID: `87654321-4321-4321-4321-cba987654321` (commands, answers, notifications)
- Firmware update characteristic: `87654322-4321-4321-4321-cba987654321` (write with response, see below)
- Device name format: `RealMesh-XXXX` (last 4 MAC chars)

### Commands (JSON)

**Get Status:**
```json
{"command": "status"}
```

**Send Message:**
```json
{
  "command": "send",
  "address": "node@domain",
  "message": "Hello!"
}
```

**Broadcast (use "svet" or "@"):**
```json
{
  "command": "send",
  "address": "svet",
  "message": "Hello everyone!"
}
```

The answer carries the message ID. The message is queued at this point, not
yet delivered:
```json
{"success": true, "data": {"id": 2864434397, "to": "node@domain", "channel": "direct", "status": "queued"}}
```

**Known nodes** (four per answer, closest first; ask for more with `offset`):
```json
{"command": "nodes", "offset": 0}
```
```json
{"success": true, "data": {"count": 6, "offset": 0, "nodes": [
  {"address": "bora@beograd", "hops": 1, "rssi": -97, "snr": 4.5, "lastHeard": 12, "stationary": true}
]}}
```

Any command may carry `"rid"`; the answer repeats it, so the app can match
answers to requests.

**Long answers and notifications** that don't fit in one notification are
split into frames `~1/3|…`, `~2/3|…`, `~3/3|…`; join the bytes after `|` in
order. Frame size follows the negotiated MTU.

**Mailbox** (events that came while the phone was away). Ask with the last
`seq` you saw and the `boot` ID; each answer carries one event:
```json
{"command": "inbox", "since": 41, "boot": 3120458841}
```
```json
{"success": true, "data": {"boot": 3120458841, "last": 44, "restarted": false, "uptime": 5021,
  "item": {"type": "message", "seq": 42, "...": "..."}, "remaining": 2}}
```
Every live notification also has `seq` and `boot`. `restarted: true` means
the node rebooted and the IDs start over; `missed: true` means older events
were already dropped (the node keeps 32).

**SOS** (same as holding USR for 3 s):
```json
{"command": "sos"}
```
**Phone position** for the SOS text: `{"command": "position", "lat": 44.8125, "lon": 20.4612}`

**Settings:**
```json
{"command": "settings"}
{"command": "setSettings", "txPower": 14, "role": "backbone", "radioProfile": "medium", "encryptDirect": true, "powerSave": true}
{"command": "reboot"}
```
`role` is `client` or `backbone` (the older `stationary: true/false` still
works). `powerSave` applies only to client nodes; the answer's
`powerSaveActive` says whether it is in effect now.

**Security code** of a node, to compare in person:
`{"command": "security", "address": "deki@zemun"}` answers `haveKey`, `code`
and `ownFingerprint`. Add `"forget": true` to drop a changed key, or
`"request": true` to ask the node for its key now.
`radioProfile` is `long` (SF12), `medium` (SF10) or `fast` (SF9), all at
125 kHz, and applies after a restart (`rebootRequired: true`). Every node in
a network must use the same profile.

**Traceroute:**
```json
{"command": "trace", "target": "deki@zemun"}
```
answers with the trace `id`; the result comes later as a `trace` event.

**Firmware update over Bluetooth:**
1. `{"command": "otaBegin", "size": 1376256, "md5": "<32 hex>"}`
2. Write `realmesh-ota.bin` in order to the firmware update characteristic,
   one chunk of at most MTU-3 bytes per write, with response.
3. `{"command": "otaEnd"}`: the node checks size and MD5 and restarts into
   the new firmware. `otaStatus` shows progress, `otaAbort` cancels.
   A disconnect or 60 s without data cancels too; the old firmware keeps
   running.

Status (`status`) also reports `battery` {`present`, `percent`, `mv`,
`level`: `ok` / `low` / `critical`}, `radioProfile`, `spreadingFactor`,
`txPower` and the last `position`.

### Notifications

Notifications have a `type`; answers to commands have `success` instead.

Incoming message:
```json
{
  "type": "message",
  "id": 2864434397,
  "from": "sender@domain",
  "message": "Hello!",
  "channel": "direct",
  "hops": 2,
  "rssi": -104,
  "snr": -3.5,
  "timestamp": 1234
}
```
`channel` is `svet` for public messages. Emergency messages add `"emergency": true`.
A public message that was missed and replayed by a backbone node adds
`"history": true` and `"ageMin"` (roughly how many minutes ago it was sent).

Delivery of a personal message you sent:
```json
{"type": "delivery", "id": 2864434397, "to": "node@domain", "status": "delivered"}
```
`status` is `delivered` (the recipient acknowledged it) or `failed` (no
acknowledgement after all retries, about two minutes).

SOS sent from the node's button: `{"type": "sos", "id": 12345, "message": "SOS! ..."}`

Key events: `{"type": "key", "peer": "deki@zemun", "event": "changed"}`;
`event` is `learned`, `changed` (the node has a new key, check the security
code) or `noAnswer` (no key came, the message waits).

Battery level changed: `{"type": "battery", "level": "low", "percent": 18, "mv": 3655}`

Traceroute result:
```json
{"type": "trace", "id": 9876, "target": "deki@zemun", "success": true,
 "forward": [{"node": "bora@beograd", "rssi": -97, "snr": 4.5}, {"node": "deki@zemun", "rssi": -118, "snr": -12.0}],
 "back":    [{"node": "bora@beograd", "rssi": -116, "snr": -11.5}, {"node": "ana@beograd", "rssi": -95, "snr": 5.0}]}
```
Each hop is the node that received the packet and how well it heard the
previous one. `success: false` means no answer came in time.

## New in 0.5.0

**Per-message status.** Direct messages report `queued`, `relayed` (a
neighbour passed it on), `delivered` or `failed`; the app can send a failed
message again.

**Regions.** `setSettings {"region":"US_915"}`: EU_868 (869.525 MHz, 10%
duty), US_915, ANZ_915, IN_865. Applied at the next restart; all nodes must
use the same region.

**Private channels.** `addChannel {"name","key"}` (no key: a new random
one), `removeChannel`, `channels`. Channel messages are encrypted with the
channel key (AES-CCM); other nodes relay them without reading them. Send to
`#name`. The app shares a channel or your address as a QR code
(`realmesh://channel?name=&key=`, `realmesh://contact?addr=`).

**Remote admin.** A backbone node takes commands only from addresses on its
admin list (`addAdmin`, `removeAdmin`, `admins`), only over an encrypted
direct message. `{"command":"admin","to":"krov@zemun","cmd":"status"}`
answers with a `tag`; the reply comes as an `adminReply` event. Commands:
`status`, `air` (see 0.6.0), `get`, `set tx|role|power|region <value>`, `reboot`,
and from 0.7.0 `probe`, `heard`, `routes`, `route`.

**Store and forward.** A backbone node that relays a direct message keeps a
copy (up to 16, for 24 hours). If no ACK comes back and the destination is
heard again later, it sends the copy again. A late ACK still marks the
message delivered at the sender.

**Home Assistant (MQTT).** `setMqtt {"enabled":true,"ssid","wifiPass",
"host","port","user","pass","prefix"}`; `mqtt` shows the state (`off`,
`wifi`, `broker`, `online`), never the passwords. The node publishes:

| Topic | What |
|---|---|
| `<prefix>/<node>/status` | `online` / `offline` (retained) |
| `<prefix>/<node>/message` | every received message, JSON |
| `<prefix>/<node>/telemetry` | battery, temperature, known nodes, airtime (every 5 min) |
| `<prefix>/<node>/sent` | result of a message sent through MQTT |

and listens on `<prefix>/<node>/send` (`{"to":"svet|#channel|name@sub","text":"..."}`)
and `<prefix>/<node>/send/svet` (plain text). `<node>` is the address with
`@` as `_`. Sensors appear in Home Assistant by MQTT discovery. Wi-Fi uses
much more power than LoRa: use the bridge on a powered node.

**Map and sensors.** Announces (once after joining, then every 6 hours, 2
hops) carry the node's battery, chip temperature and, only with
`setSettings {"sharePosition":true}`, the position the phone last sent.
`nodes` includes `bat`, `mv`, `temp`, `lat`, `lon`, `tAge` where known;
`map` returns this node (`self`) and every node heard with telemetry, 4 per
page (`offset`). `announce` sends now (at most every 5 minutes).

All of this keeps protocol 3, but channel and admin messages look like
garbage to 0.4.0 nodes, so update every node to 0.5.0.

## New in 0.6.0

**Public channel history.** A backbone node keeps the last 20 public
messages (up to 6 hours). A client asks for what it missed when it starts,
when it hears a backbone node for the first time, and when it hears one
again after 30 minutes or more; the `history` command (CLI and BLE) asks by
hand. The request lists the newest public message IDs the client already
has, so only the missed ones come back (at most 6 per request), addressed to
that client alone. When two backbone nodes hear the same "anyone?" request,
the one whose random slot comes first answers and the other drops its copy.

**Hop by hop.** After passing a direct message along a route, a node
listens for the next node passing it on (or for the ACK at the last hop) and
sends it again, at most twice, if nothing comes. On a chain with 30% packet
loss, 4 of 6 messages now arrive instead of 1 of 6.

**Flood relays in slots.** Relays of public messages and route requests
wait in time slots one packet long: weak links go first (they reach
farthest), then a random slot. A node skips its own relay once it has heard
two neighbours relay the packet, or one backbone node. In the 4x4 grid test
a public message reaches 89 of 90 nodes over six runs; among ten nodes that
all hear each other it takes at most two relays.

**Blocking.** `block {"address":"x@y"}`, `unblock`, `blocked` (BLE; CLI
`block`, `unblock`). Up to 16 nodes. Their messages are not shown, stored or
sent to MQTT; the node still relays their packets for others and still
acknowledges their direct messages so they don't keep sending them again.
An emergency (SOS) message always gets through. `blocked` also reports how
many messages were hidden since start.

**Airtime and noise.** The node samples the background radio level every
10 seconds while it is only listening and keeps the noise floor (a low
quantile of the last 32 readings, so other people's packets don't lift it).
The remote admin command `air` answers with the noise floor (`nf`, dBm),
average RSSI, packets received and receive errors, how often the channel
was busy, packets sent, airtime in the last hour (`airS`, `duty`), relays
sent and skipped, hop resends, duplicates and known nodes. Useful for
choosing where a backbone node hears best.

`stats` adds `hopResends`, `unsentTries`, `noiseFloor`, `receiveErrors` and
`channelBusy`.

## New in 0.7.0

**Who hears me?** `probe` (BLE), `whohears` (CLI), `probe` and `heard`
(remote admin). The node asks its neighbours (one hop only) to answer with
how well they heard the question; each answers once, in a random time slot.
Up to three rounds: each round lists the neighbours already heard, so only
the others answer, and the number of slots grows with the number of known
neighbours. The result, best first, has the signal both ways and which
neighbours are backbone nodes; it arrives as a `probe` event in the mailbox
(at most about three minutes at SF12). One question a minute.

**Name conflicts.** Every packet carries the sender's UUID. A node that
hears its own name with another UUID tells that node. A backbone node also
keeps a list of up to 64 names with their UUIDs; a name stays with its holder
for 72 hours after the holder was last heard, then a new node may take it.
When two nodes have both used a name for a while, the one that used it
longer keeps it (the lower UUID on a tie). A node told that its name is
taken shows it on the screen, reports `nameTaken` in `status` and a
`nameTaken` event, and refuses to send anything but an SOS until the owner
picks another name. The old automatic rename (`name_123`) is gone. A
backbone node's list is kept in memory only, so it starts empty after a
restart (0.8.0 keeps it across restarts).

**Static routes.** `routes`, `setRoute {"pattern":"*","via":"kula@divcibare"}`,
`removeRoute {"pattern":"*"}` (BLE), `route add|del|clear` (CLI), `routes`
and `route <pattern> <via>` / `route del <pattern>` (remote admin). Up to 8
rules: `*` (everything), `@subdomain` or `name@subdomain`; the most specific
one wins. A static route is used only when no route was learned, so it
saves the route request flood; the neighbour has to have been heard, a
message is never sent back to a node it already passed, and a resend after
a failed try floods as before. Kept across restarts.

`stats` adds `staticRouted` and `nameConflicts`.

## New in 0.8.0

Protocol 4: all nodes need 0.8.0.

**Names survive a backbone restart.** A backbone node saves its name list to
flash (a minute after a name was added or freed, an hour after holders were
only heard again, and before a restart asked for by the app, CLI or remote
admin) and loads it at boot. Ages carry over; the time the node was off is
not counted, so a holder keeps its name a little longer, never shorter.

**Priorities 0-255.** The priority byte is now a number, higher first:
255 SOS (only), 200 important, 128 direct, 64 public, 32 system. Inside each
queue the higher priority goes first; a full queue drops its lowest. Send an
important direct message with `important <addr> <msg>` (CLI) or
`send {"address":..., "message":..., "important":true}` / `"priority":64-254`
(BLE). Received messages carry `priority` (and `important` from 200 up).
A backbone node carrying another subdomain's message lowers anything above
128 to 128 ("пеглање"); SOS is never lowered.

**Broken routes are reported (ROUTE_ANNOUNCE).** When a relay's next hop
stays silent through all its resends, and that neighbour hasn't been heard
for a minute, the relay drops the route and tells the sender, which retries
by flood at once (one extra try). Nodes on the way back drop the same broken
route. At most one notice per destination every 30 seconds. A silent
destination, or a neighbour heard lately (a lossy link), gets no notice.

`stats` adds `prioritiesCapped`, `routesLostSent` and `routesLostHeard`.

## New in 1.0.0

**First stable release.** Protocol 4, unchanged on air: 0.8.0 and later
nodes work with it.

- PROTOCOL.md: the radio protocol byte by byte (header, every message type,
  routing, long messages, encryption, ESC texts, announces, names), with test
  vectors. Protocol 4 is frozen: later versions only add new ESC kinds or
  new message types, never change existing layouts
- API.md: every BLE command and event, the serial console, OTA and MQTT.
  Existing commands, fields and events stay; clients ignore unknown ones
- Forward compatibility: a broadcast of a message type this firmware does
  not know is relayed (it used to be dropped), so newer nodes behind a 1.0.0
  node still hear each other. NACK (never sent) is ignored instead of being
  read as an ACK. A new node never gets a UUID whose short ID is 0
- Fixes found while writing the docs: `display set` and the console `screen`
  command reach all five screens; `txPower` and the MQTT port are range
  checked before they are stored; clearer `announce` error
- Host tests pin the wire bytes, the CRC and the encryption to the vectors
  in PROTOCOL.md

## New in 0.16.0

**Packet log.** Still protocol 4; nothing changes on air.

- Every node keeps the last 48 packets it heard, sent or dropped (in RAM):
  direction, type, message id and part, hops, length, priority, from, to,
  signal for received packets, and why a packet was dropped (duplicate, own
  echo, invalid, blocked, filtered, queue full, send failed). Counters keep
  counting even with the log switched off
- CLI `log` (last 20), `log <N>`, `log on|off|clear`, `log live` prints each
  new entry as `PKT ...`, `log quiet` stops that
- BLE `packetLog` with `since` (entries after a sequence number, oldest first,
  at most 20, with `lost` and `more`), `limit`, `on`, `clear`; the answer
  also carries the counters and drops by reason
- App: a packet log screen under node settings

## New in 0.15.0

**Waypoints and neighbour info.** Still protocol 4; older nodes ignore both.

- Waypoints: a named place (name up to 30 bytes, note up to 100, optional
  icon letter and expiry) sent to `svet`, a private channel or one node.
  Sending again with the same id moves it; deleting tells everyone who got it.
  Each node keeps up to 32 (8 of its own) in flash; expired ones drop out
- Neighbour info: ask any node which nodes it hears directly. It answers with
  up to 16 neighbours (SNR, RSSI, minutes since heard), at most once a minute
  per asker, and only to direct questions. Answering can be turned off
- CLI `wp` (list, `add <lat> <lon> <name> [| note]`, `del <id>`) and `nb`
  (`<address>`, `on`, `off`, nothing for the node's own list)
- BLE `waypoints`, `sendWaypoint`, `deleteWaypoint`, `askNeighbours`,
  `neighbourInfo`; events `waypoint` (with `deleted`) and `neighbours`
- `hw_test.py` gained the `waypoint` and `nbinfo` tests; `restart` checks that
  waypoints are kept

## New in 0.14.0

**A node you can use without a phone.** Still protocol 4.

- Five screens on the e-ink display, cycled with a short press of USR: home,
  messages, quick message, neighbours, about this node
- Quick messages: on the quick message screen a short press shows the next
  text and a long press sends it to `svet`. A long press on the messages
  screen opens a reply to the newest direct message. The same text to the same
  place is not sent twice within 10 s
- Up to 8 texts of 60 bytes, kept in flash; defaults are ready to use
- CLI `quick` (list, `add`, `set N`, `del N`, `reset`, `send N [address]`)
- BLE `quickMessages`, `setQuickMessages` (`texts` or `reset`), `sendQuick`
  (`index`, optional `to`); event `quickSent` (with `button: true` when sent
  from the node itself)
- Pairing PIN, "SOS sent" and other notices now actually show on screen
- Cyrillic (Serbian, Russian, Macedonian, Ukrainian) and Latin letters with
  marks are written in plain Latin on screen (Đorđe → Djordje); long text is
  wrapped and cut with "..."
- `hw_test.py` gained the `quick` test; HARDWARE_TEST.md lists button checks

## New in 0.13.1

**Testing on hardware from a computer.** The serial console can now run every
app command and show what the app would be told, so a script can test two
nodes over USB. See [HARDWARE_TEST.md](HARDWARE_TEST.md).

- `api {"command":"status"}` runs one app (BLE) command and answers on one
  line: `API {"success":true,...}`
- `events on` also prints each notification the app would get as `EVT {...}`
- `echo off` stops echoing typed characters and the prompt (for scripts)
- `tools/hw_test.py --a PORT_A --b PORT_B` runs 18 tests on two nodes (21 with
  `--slow`); `tools/test_hw_test.py` checks the script against simulated nodes

## New in 0.13.0

Still protocol 4: works with 0.8.0 to 0.12.0 nodes.

**Real time on the nodes.** The board has no battery-backed clock, so a node
learns the time from the phone (the app sends it on every connection, or
`setTime` over BLE), from the console (`time set <unix seconds>`), or from the
mesh. Time travels in the existing announce: a node that knows it adds 5 bytes
(UTC seconds and a stratum, flag 32). A node that doesn't know the time sets
flag 64 in its announce, and a backbone node (or a node set from a phone) that
hears it directly answers with its own announce after a random 3-23 s, unless
it hears someone else answer first, and at most once per 10 minutes.

- Stratum is how far the time is from a phone: 1 when set from a phone or the
  console, +1 per hop and +1 per day since it was set, so fresh time wins.
- A node takes mesh time only with a better stratum, and won't let the mesh move
  its clock by more than an hour unless its own time is a week old.
- The time itself isn't kept across a restart, but the moment of the last save
  is: when the node learns the time again, the bulletin board and the archive
  catch up for the time it was switched off (posts expire on time).
- `time` on the console shows the time, source, stratum and counters; `time tz
  60` sets the local offset in minutes. BLE: `time`, `setTime` (`unix`, `tz`);
  `status` has `unix`, and nodes in the network list have `stratum`.

## New in 0.12.0

Still protocol 4: works with 0.8.0 to 0.11.0 nodes.

**Archive of the public channel.** Any node can keep an archive of "svet"
(`archive on` on the console, or from the app): of its own subdomain (`archive
sub`, the default) or of everything it hears (`archive all`). Emergencies and
the node's own messages are always kept, and a message heard twice (a relay, a
history replay) is kept once. Anyone asks it with a direct message:

| Command | Serbian | What it does |
|---|---|---|
| `archive [page]` | `архива` | newest messages, four per answer |
| `archive #N` | `архива #N` | one message in full |
| `find words [page]` | `тражи` | messages holding all the words (text or sender) |
| `from name [page]` | `од` | messages from `name` (any subdomain) or `name@subdomain` |
| `archive ?` | `архива ?` | the commands |

It works next to the bulletin board: other text still goes to the board or the
owner. Each asker gets at most 6 answers per 10 minutes. Messages are appended
to two 256 KB files in flash (about 2000 messages); when one fills up the other
is emptied and takes over, so nothing is rewritten in place. Ages count the
archive's own clock, the minutes the node was running, kept across restarts.

The node says in its announce that it keeps an archive (flag 16). The app gets
`archive` (`offset`, `find`, `from`) and `setArchive` (`enabled`, `scope`
sub/all, `language`, `clear`) over BLE; remote admin has `archive`. On the
console, `archive ask find voda` shows the answer a question would get.

## New in 0.11.0

Still protocol 4: works with 0.8.0, 0.9.0 and 0.10.0 nodes.

**Bulletin board.** Any node can host a board for its area (`board on` on the
console, or from the app). People use it with ordinary direct messages to the
node, so any app or console works, and the answer comes back the same way:

| Command | Serbian | What it does |
|---|---|---|
| `help`, `?` | `помоћ` | the commands |
| `list [page] [#topic]` | `листа` | newest posts, four per answer |
| `new` | `ново` | posts since your last visit |
| `read N` | `читај N` | one post in full |
| `post [#topic] text` | `објави` | add a post (up to 200 bytes) |
| `del N` | `обриши N` | remove your own post (the owner: any) |
| `topics` | `теме` | topics with counts |

The board keeps 40 posts, which expire after 14 days (`board days N`, 0 keeps
them). To spare airtime, each sender gets at most 6 answers per 10 minutes and
3 posts per hour; past that the board stays silent. Text that isn't a command
reaches the owner as an ordinary message, and its sender gets the help at most
once an hour. Answers come in Serbian or English (`board sr`, `board en`). The
node marks its announces with the board flag, so apps can show it.

**Held messages survive a restart.** A backbone node keeps the direct messages
it holds for nodes out of reach in flash (LittleFS on the `spiffs` partition),
with their age, so a power cut or an update doesn't lose them and they still
expire after 24 hours. The board is kept the same way.

## New in 0.10.0

Still protocol 4: works with 0.8.0 and 0.9.0 nodes.

**Backbone filtering.** A backbone node decides what it carries for the wider
network (it only acts while the node is a backbone node):

- *Blocked senders*, `name@subdomain` or a whole `@subdomain` (up to 16): their
  traffic stops at this node. A blocked node of the backbone's own subdomain
  can still send direct messages inside the subdomain; nothing it sends to
  everyone or to other subdomains goes through.
- *Types from or to other subdomains*: public messages, private channels,
  traces (and range tests) and node announces can each be kept here. The
  backbone's own subdomain is never filtered by type, and direct messages,
  ACKs and routing always pass.

An SOS always goes through. What is filtered is not replayed from the public
history either. Client nodes near a backbone still relay public messages
after a delay, so the filter keeps the backbone's long links quiet; it is not
a firewall.

CLI: `filter`, `filter block ana@beograd`, `filter block @spam`,
`filter unblock ...`, `filter public|channels|traces|announces on|off`,
`filter clear`. BLE: `filter`, and `setFilter` with any of `public`,
`channels`, `traces`, `announces` (true/false), `block`, `unblock` or
`"clear":true`. Remote admin: `filter` with the same words as the CLI. Saved
in flash. `stats` adds `filteredSenders` and `filteredTypes`.

## New in 0.9.0

Still protocol 4: 0.8.0 and 0.9.0 nodes work together (0.8.0 ignores the
new notice).

**A route that comes back is announced.** A relay that reported a broken
route remembers it for 30 minutes. When it hears the missing hop again, it
asks for the destination once; when it learns a fresh route that does not go
back through the sender, it tells the sender ("route back", the second kind of
`ROUTE_ANNOUNCE`). The sender and the nodes on the way learn the route, so the
next message goes straight there without a flood. If the two ends talk again
by another way, the report is dropped and nothing is sent. The app gets a
`routeBack` event (`address`, `hops`) to offer resending failed messages.

**Priorities by message type, set on the node.** Defaults: public 64,
private channel 64, direct 128, announce 32, and a backbone cap of 128 for
other subdomains. Change them with `prio public|channel|direct|announce|cap <n>`
or `prio reset` (CLI), or `priorities` / `setPriorities {"public":..,
"channel":..,"direct":..,"announce":..,"globalCap":..}` and `{"reset":true}`
(BLE). Types take 1-199 (direct at least 64), the cap 64-254; 200 and up stay
for important messages and SOS. They are saved in flash. A backbone node now
also flattens another subdomain's public messages and announces to 64 at most.

`stats` adds `routesBackSent` and `routesBackHeard`.

## Installing from the browser

The **Web flasher** workflow (run it from the Actions tab, or push a `v*`
tag) builds the firmware and publishes an install page on GitHub Pages,
using ESP Web Tools. Turn Pages on once first: Settings > Pages > Source:
GitHub Actions. The page keeps the node's name and settings unless you
choose to erase. It walks a newcomer through five steps: a browser check,
picking the device and role, installing, a first setup over USB (name, place,
role, pairing PIN, plus a console) and pairing the phone. The app link points
to the RealMesh-Mobile Releases page, filled by that repository's
**Release APK** workflow. Every build also leaves `realmesh-full.bin` (whole flash
from 0x0, this erases settings) and `realmesh-ota.bin` (for updates from
the app) as an artifact.

## Project Structure

```
src/
├── main.cpp                    # Main application + CLI
├── RealMeshRadio.cpp          # SX1262 LoRa radio driver
├── RealMeshRouter.cpp         # Mesh routing engine
├── RealMeshNode.cpp           # Node identity & management
├── RealMeshPacket.cpp         # Packet serialization
├── RealMeshDisplay.cpp        # Display manager
├── EInkDisplay.cpp            # E-ink display adapter
└── RealMeshMobileAPI.cpp      # BLE API implementation

include/
├── RealMeshConfig.h           # Radio/network configuration
├── RealMeshTypes.h            # Core data structures
├── RealMeshRadio.h            # Radio interface
├── RealMeshRouter.h           # Routing interface
├── RealMeshNode.h             # Node interface
├── RealMeshPacket.h           # Packet definitions
├── RealMeshAirtime.h          # LoRa airtime and hourly duty-cycle budget
├── RealMeshTxQueue.h          # Priority transmit queue
├── RealMeshSeenCache.h        # Duplicate detection
├── RealMeshDisplay.h          # Display interface
└── RealMeshMobileAPI.h        # BLE API interface
```

## Configuration

Edit `include/RealMeshConfig.h` to modify:
- **Radio**: Frequency, power, spreading factor, bandwidth
- **Network**: announce interval, duty-cycle budget, relay delays, ACK timeouts, hop limits
- **Display**: Refresh timing, screen layout
- **BLE**: Service/characteristic UUIDs
- **Debug**: Logging levels

## Node Identity

Nodes are identified by `nodeId@subdomain` format (like email):
- **nodeId**: Unique node name (e.g., "dale", "node1")
- **subdomain**: Domain/group name (e.g., "dale", "mesh", "local")
- **Full address**: `dale@dale`, `node1@mesh`

Identity is stored in NVS (non-volatile storage) and persists across reboots.

### Changing Node Name

```bash
# Via CLI
name mynodename mydomain
reboot

# Via BLE API
{"command": "changeName", "nodeId": "mynodename", "subdomain": "mydomain"}
```

## Development Status

- [x] LoRa radio driver (SX1262)
- [x] Packet serialization/deserialization
- [x] Flood routing for broadcasts
- [x] Direct routing for peer-to-peer
- [x] Node discovery (listen, then a rare announce)
- [x] E-ink display with multi-screen support
- [x] BLE API with notifications
- [x] Serial CLI interface
- [x] Message queue and delivery
- [x] Node identity storage
- [x] Public channel "svet" support
- [x] Smart display refresh (content-aware)
- [x] Duplicate detection for flooded packets
- [x] Multi-hop relay of public broadcasts (flood, hop-limited)
- [x] Multi-hop route learning from ordinary traffic
- [x] ACKs, retries and delivery status for personal messages
- [x] EU duty-cycle budget, priority queue, listen-before-talk
- [x] Encryption of direct messages
- [x] Client and backbone roles, routes on demand
- [x] Long messages (up to 400 bytes), protocol 3
- [x] BLE pairing PIN, range test, power saving on clients
- [x] Per-message status, regions, private channels, QR sharing
- [x] Remote admin, store and forward, MQTT / Home Assistant, map and sensors
- [ ] Time synchronization

## Host Tests

Protocol logic can be tested on a PC without hardware: packet format,
airtime and duty-cycle budget, the transmit queue, and a simulated network of
routers (relaying, relay cancelling, route learning, ACKs, retries, hop limits):

```bash
./host-tests/run.sh
```

The last part runs meshes on realistic air: every packet takes its LoRa
airtime, nodes can't hear while they send, overlapping packets collide, CAD
finds the channel busy, and links can lose a share of packets. Scenarios: a
4-hop chain with 30% loss per link, a 4x4 grid broadcast, a node flooding past
its duty-cycle budget, random 12-node meshes with 10% loss, and 40 000 fuzzed
packets. `RM_STRESS_ONLY=1 ./host-tests/run.sh` runs just these.

It needs only `g++` (or set `CXX`). Arduino and ArduinoJson are replaced by
small stubs in `host-tests/stubs/`.

## Troubleshooting

### Display not updating
- Check if `needsUpdate` flag is being set on content changes
- PRG button should cycle screens (watch serial logs)
- Display refresh takes ~3.7s (e-ink is slow)

### Can't connect via BLE
- Check device name in serial output: `RealMesh-XXXX`
- Verify Bluetooth permissions on mobile device
- Try scanning with nRF Connect app first

### No LoRa communication
- Verify antenna is connected (critical!)
- Check that all nodes run the same firmware version: 0.2.0 moved to 869.525 MHz and protocol version 2,
  so it can't talk to older nodes
- Monitor RSSI: should be > -120 dBm when receiving
- Use `scan` command to check for nearby nodes

### Node name not changing
- Must reboot after `name` command
- Check serial logs for "Pending name change detected"
- Identity stored in NVS partition