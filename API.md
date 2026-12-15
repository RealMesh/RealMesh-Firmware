# RealMesh firmware API reference

This is the interface a phone app or a computer uses to talk to a RealMesh node.
It describes firmware **1.0.0** as the code implements it. The radio protocol
is **4** (see PROTOCOL.md).

The code is the source of truth:

| Part | Source |
|---|---|
| BLE JSON API (commands, answers, events) | `src/RealMeshMobileAPI.cpp`, `include/RealMeshMobileAPI.h` |
| Mailbox and BLE framing | `include/RealMeshInbox.h` |
| BLE setup, serial console | `src/main.cpp` |
| Firmware update over BLE | `src/RealMeshOta.cpp`, `include/RealMeshOta.h` |
| MQTT bridge | `src/RealMeshMqtt.cpp`, `include/RealMeshMqttTopics.h` |

"Since" gives the firmware version that added a command or event, taken from
the version notes in `README.md`. "Before 0.3.0" means it was there
before those files kept track.

Contents:

1. [Transport](#1-transport)
2. [Envelope](#2-envelope)
3. [Commands](#3-commands)
4. [Events](#4-events)
5. [Serial console](#5-serial-console)
6. [Firmware update (OTA)](#6-firmware-update-ota)
7. [MQTT](#7-mqtt)
8. [Stability](#8-stability)
9. [Appendix: values and limits](#9-appendix-values-and-limits)

---

## 1. Transport

There are three ways to reach the JSON API. All of them run the same command
handler (`RealMeshAPI::processJsonCommand`), so a command gives the same answer
on each.

| Transport | Requests | Answers | Events |
|---|---|---|---|
| Bluetooth LE (the app) | write to the command characteristic | notification | notification |
| Serial console (scripts, tests) | `api {json}` line | `API {json}` line | `EVT {json}` lines after `events on` |
| Wi-Fi access point, TCP 8080 (old, see 1.3) | raw JSON over TCP | HTTP-style reply | none |

### 1.1 Bluetooth LE

#### Advertising

| Item | Value |
|---|---|
| Device name | The node's address (`ana@beograd`) when it has one, otherwise `RealMesh-XXXX` (last 4 hex digits of the MAC) |
| Advertised service | `12345678-1234-1234-1234-123456789abc` |
| Appearance | `0x0080` (generic computer) |
| Interval | About 20-100 ms. About 0.5-1 s while power saving is active on a client node |

The name is chosen when Bluetooth starts (at boot or with `ble on`). A new name
from `changeName` shows after the restart.

#### Service and characteristics

| Characteristic | UUID | Properties | Use |
|---|---|---|---|
| Command | `87654321-4321-4321-4321-cba987654321` | read, write, notify | JSON requests in; answers and events out |
| Firmware update | `87654322-4321-4321-4321-cba987654321` | write | Firmware image chunks (section 6) |

Both are in service `12345678-1234-1234-1234-123456789abc`.

The command characteristic has a read property, but a read only returns the
last value the node set (the last notification frame). Do not use reads.

#### Pairing (PIN)

- The phone must pair before it can read, write or subscribe. The
  characteristics and the notification descriptor (CCCD) need an encrypted,
  authenticated link (`ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM`).
- Pairing uses LE Secure Connections with a static 6-digit passkey and bonding
  (`ESP_LE_AUTH_REQ_SC_MITM_BOND`). The node only displays (`ESP_IO_CAP_OUT`);
  the user types the PIN on the phone.
- The PIN is 100000-999999. A random PIN is made at first boot and kept in
  flash. The node shows it on its info screen while a phone pairs, prints it on
  the serial console at start, and the CLI `pin` command shows it.
- Both sides keep the bond. The phone asks for the PIN only once.
- A new PIN (`setSettings` `blePin`, CLI `pin`) applies to new pairings at
  once. Phones already paired keep working. To remove them, use
  `forgetPhones` or CLI `forget`.
- A paired phone can read the PIN with `settings`.

#### MTU

The node offers an MTU of 517. The phone negotiates the value. One notification
carries at most MTU - 3 bytes. With the default MTU of 23 that is 20 bytes.

#### Writing a request

- Write one whole JSON document (UTF-8) to the command characteristic, with
  response. The characteristic does not offer write without response.
- Leading and trailing white space is removed. An empty write is ignored.
- A request longer than MTU - 3 bytes needs a long (prepared) write. The app
  does this (`allowLongWrite`). The firmware code does not handle prepared
  writes itself; it relies on the ESP32 BLE library to join them before
  `onWrite`. The code sets no size limit of its own. Keep requests short; the
  largest in normal use is a 400-byte message.
- Requests go into a queue. The node runs one request per main loop pass
  (about every 10 ms, longer while the radio or display is busy).
- The queue holds 16 requests. A request that comes when it is full is
  dropped without an answer. The app should wait for each answer before it
  sends the next request.

#### Answers and events

Answers and events both come as notifications on the command characteristic.
Subscribe to notifications on it (write the CCCD) after pairing.

- An answer has a `success` field.
- An event has a `type` field.
- An answer echoes the request's `rid` (section 2.2).

#### Framing

A JSON document longer than one notification (MTU - 3 bytes) is split into
frames:

```
~1/3|{"success":true,"timestamp":51234,"data":{"addre
~2/3|ss":"ana@beograd","state":3, ...
~3/3|...}}
```

- A frame starts with `~`, then the part number, `/`, the number of parts,
  and `|`. The bytes after `|` are the next part of the document.
- Anything that does not start with `~` is a whole document. Short answers
  are never framed, so a client that knows nothing of frames still works for
  them.
- Parts are cut by bytes, not characters. Join the bytes of all parts in
  order, then decode UTF-8.
- The frame payload is MTU - 3 - 10 bytes (10 bytes are kept for the header).
  At an MTU of 23 the payload is still at least 8 bytes.
- The node sends the frames of one document right after each other, about
  8 ms apart. One document's frames never mix with another's: answers and
  events are both sent from the main loop.
- There is no checksum and no resend. If a frame is lost, drop the part-built
  document. The app does this when a part number is out of order. A lost
  event can still be fetched from the mailbox (section 2.4).

#### Disconnect

When the phone disconnects, the node starts advertising again and cancels a
firmware update in progress ("Phone disconnected").

### 1.2 Serial console

USB serial, 115200 baud, lines end with `\r` or `\n`. Three console commands
make it usable by a script:

| Command | Effect |
|---|---|
| `api {json}` | Runs one API command. The answer comes on one line: `API {json}` |
| `events on` / `events off` | Also print every event the app would get as one line `EVT {json}`. Answers: `Events on the console: on` |
| `echo off` / `echo on` | Stop echoing typed characters and the `realmesh> ` prompt. Answers: `Echo: off` |

Details:

- `api` runs the command at once, not through the BLE queue. The answer is the
  same JSON as over BLE, never framed.
- If the API is not running, `api` prints
  `API {"success":false,"error":"Mobile API not running"}`.
- An `EVT` line starts on a new line (the node prints `\n` before `EVT `).
  Events caused by a command (such as `quickSent` from `sendQuick`) are printed
  before that command's `API` line.
- `events on` also prints `rangeProbe` events, which are not kept in the
  mailbox.
- A console line holds at most 2048 bytes. Bytes below 0x20 (other than line
  ends and backspace) are dropped. The receive buffer is 2048 bytes.
- The node also prints log lines on the same port. A script should only look
  at lines that start with `API ` or `EVT `. `tools/hw_test.py` works this way.

Example session:

```
echo off
Echo: off
events on
Events on the console: on
api {"command":"send","address":"mika@test","message":"zdravo"}
API {"success":true,"timestamp":81234,"data":{"id":2864434397,"to":"mika@test","channel":"direct","status":"queued","encrypted":true}}

EVT {"type":"delivery","id":2864434397,"to":"mika@test","status":"delivered","seq":7,"boot":3120458841}
```

### 1.3 Wi-Fi access point (TCP)

This path is old and not used by the app. It is described as the code works.

- CLI `wifi on` starts an access point. Name: `RealMesh-` and the MAC in hex.
  Password: `RM` and the 6-digit pairing PIN. The node is at `192.168.4.1`.
- The node listens on TCP port 8080. On each connection it reads the bytes
  that are already there, runs them as one JSON command and answers with an
  HTTP/1.1 200 header (`Content-Type: application/json`,
  `Access-Control-Allow-Origin: *`) and the JSON answer, then closes.
- Send the raw JSON document, not an HTTP request: HTTP request headers would
  make the text invalid JSON ("Invalid JSON"). The node reads only what has
  already arrived when it checks the connection, so a slow sender may get a
  partial read. Events are not sent on this path.
- `wifi on` uses Wi-Fi in access point mode. The MQTT bridge (section 7) uses
  Wi-Fi as a station. The bridge keeps the access point when it starts, but
  `wifi on` switches Wi-Fi to access point mode only, which may cut the bridge.
  Using both at once is not tested.

### 1.4 Versions

There is no separate API version field. A client tells what a node can do by:

- `firmware` in `status` (for example `"0.16.0"`), and also in `otaStatus`;
- `protocol` in `status`, the radio protocol (4). It is about the radio, not
  this API;
- the answer `Unknown command: <name>` for a command the node does not have.

---

## 2. Envelope

### 2.1 Request

```json
{"command": "send", "rid": "17", "address": "mika@test", "message": "zdravo"}
```

| Field | Type | Required | Meaning |
|---|---|---|---|
| `command` | string | yes | The command name (section 3). Names are case-sensitive |
| `rid` | string | no | Request id. The answer repeats it |
| other | | | Fields of the command |

Unknown fields are ignored. A field of the wrong type is usually treated as
missing (most handlers check the type before they read a field).

### 2.2 Answer

```json
{"success": true, "timestamp": 51234, "rid": "17", "data": {"id": 2864434397, "status": "queued"}}
{"success": false, "timestamp": 51240, "rid": "18", "error": "Address and message required"}
```

| Field | Type | When | Meaning |
|---|---|---|---|
| `success` | bool | always | Whether the command did what was asked |
| `timestamp` | number | always | Node uptime in **milliseconds** when the answer was made |
| `rid` | string | when the request had a non-empty `rid` | The request's `rid` |
| `data` | object | when `success` is true and there is data | The result. All commands in this document send `data` on success |
| `error` | string | when `success` is false | Why, in English, for people |

Notes:

- `data` and `error` never come together.
- `timestamp` in an answer is in milliseconds. `timestamp` in an event is in
  **seconds** of uptime. Both count from the last restart.
- `rid` is sent back as a string even if the request sent a number. The
  firmware reads it as a string; a number `rid` is likely lost (treated as
  empty). Send it as a string.
- Error texts are for people. They may change. A client should show them, not
  parse them.
- Invalid JSON gives `{"success":false,"error":"Invalid JSON"}`. In that case
  the `rid` cannot be read, so the answer has none.
- An unknown command gives `Unknown command: <name>`. With no `command` field
  the name part is whatever ArduinoJson 7 makes of a missing value (it should be
  `null`); the code does not handle that case on its own.
- Commands that need the mesh node answer `Node not initialized` when the node
  failed to start. This applies to almost every command and is not repeated
  below.

### 2.3 Event

```json
{"type": "delivery", "id": 2864434397, "to": "mika@test", "status": "delivered", "seq": 7, "boot": 3120458841}
```

| Field | Type | Meaning |
|---|---|---|
| `type` | string | The event kind (section 4) |
| `seq` | number | Mailbox number, grows by one per event since the last restart, starting at 1 |
| `boot` | number | Random id chosen at each start (32-bit) |
| other | | The event's fields |

Every event except `rangeProbe` has `seq` and `boot` and is kept in the
mailbox. `rangeProbe` is live data only.

Many events carry `timestamp`: node uptime in seconds when the event was made.
`delivery`, `key`, `adminReply` and `rangeTest` have no `timestamp`.

### 2.4 Mailbox (missed events)

The node keeps the last **32** events in RAM so a phone that was away can fetch
what it missed. The mailbox is lost on restart; `boot` then changes.

The client remembers the last `seq` and `boot` it saw (from live events or
from the mailbox). When it connects, it asks with `inbox` (section 3.2) for
the first event after that `seq`, then asks again with the new `seq` while
`remaining` is above 0.

- If the client's `boot` is not the node's `boot`, the node restarted. The
  node answers `restarted: true` and starts from the beginning of its mailbox.
- `missed: true` means events after the client's `seq` were already pushed
  out of the mailbox.
- `status` gives `boot` and `inboxLast` (the newest `seq`) without fetching
  anything.

To turn an event's `timestamp` (uptime seconds) into a clock time, use
`uptime` from the same `inbox` answer: the event happened
`uptime - timestamp` seconds before the answer.

### 2.5 Order

- A command's answer comes after any events the command itself caused. For
  example `sendQuick` sends the `quickSent` event first, and `sendWaypoint`
  sends the `waypoint` event first.
- Events from the mesh can arrive at any time, also between a request and
  its answer.

---

## 3. Commands

### 3.0 Index

| Area | Commands |
|---|---|
| [Status and settings](#31-status-and-settings) | `status`, `settings`, `setSettings`, `changeName`, `reboot`, `forgetPhones` |
| [Messages and delivery](#32-messages-and-delivery) | `send`, `sos`, `inbox`, `history` |
| [Encryption and channels](#33-encryption-and-channels) | `security`, `channels`, `addChannel`, `removeChannel` |
| [Network and diagnostics](#34-network-and-diagnostics) | `nodes`, `stats`, `trace`, `rangeTest`, `probe`, `neighbourInfo`, `askNeighbours`, `packetLog` |
| [Routes and priorities](#35-routes-and-priorities) | `routes`, `setRoute`, `removeRoute`, `priorities`, `setPriorities` |
| [Admin and blocking](#36-admin-and-blocking) | `admins`, `addAdmin`, `removeAdmin`, `admin`, `blocked`, `block`, `unblock` |
| [Backbone services](#37-backbone-services) | `filter`, `setFilter`, `board`, `setBoard`, `archive`, `setArchive` |
| [Time, position and map](#38-time-position-and-map) | `time`, `setTime`, `position`, `announce`, `map` |
| [Waypoints](#39-waypoints) | `waypoints`, `sendWaypoint`, `deleteWaypoint` |
| [Quick messages](#310-quick-messages) | `quickMessages`, `setQuickMessages`, `sendQuick` |
| [MQTT and Wi-Fi](#311-mqtt-and-wi-fi) | `mqtt`, `setMqtt` |
| [Firmware update](#312-firmware-update) | `otaBegin`, `otaStatus`, `otaEnd`, `otaAbort` |
| [LED and display](#313-led-and-display) | `led`, `display` |

In the tables below, "Answer" lists the fields of `data`.

### 3.1 Status and settings

#### `status`

The node's state. Since: before 0.3.0 (fields added over time, noted below).

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `address` | string | Own address, `name@subdomain` |
| `state` | number | Node state, 0-4 (appendix 9.1) |
| `uptime` | number | Seconds since start |
| `stationary` | bool | True for a backbone node (older name for `role`) |
| `role` | string | `client` or `backbone` |
| `backboneNearby` | bool | A backbone node was heard lately (within 2 hours) |
| `powerSave` | bool | Power saving is **active now**. Unlike `settings.powerSave`, this is false on a backbone node even when the setting is on |
| `nameTaken` | object | Only when another node holds this name (0.7.0): `holder` (string, that node's UUID), `heardMinutesAgo` (number), `toldBy` (string, address of the node that said so). Until the name changes, only SOS can be sent |
| `probeRunning` | bool | A "who hears me?" probe is running (0.7.0) |
| `unix` | number | Current UTC time in seconds, 0 while the node does not know it (0.13.0) |
| `firmware` | string | Firmware version, `"0.16.0"` |
| `protocol` | number | Radio protocol, 4 |
| `frequency` | number | MHz of the region in use |
| `region` | string | Region in use (appendix 9.4) |
| `maxPublicLength` | number | Longest public message in bytes |
| `knownNodes` | number | Nodes in the routing table |
| `txQueue` | number | Packets waiting to be sent |
| `boot` | number | Mailbox boot id (section 2.4) |
| `inboxLast` | number | Newest mailbox `seq`, 0 when none yet |
| `radioProfile` | string | Radio profile in use: `long`, `medium`, `fast` |
| `spreadingFactor` | number | 12, 10 or 9 |
| `bandwidth` | number | kHz, always 125.0 |
| `txPower` | number | Transmit power setting in dBm. The radio may use less if the region allows less |
| `position` | object | Only when the phone has given a position: `lat`, `lon` (degrees), `age` (seconds since it was given; left out when the position was loaded from flash after a restart) |
| `battery` | object | `present` (bool). When present also `percent`, `mv` (millivolts) and `level` (`ok`, `low`, `critical`) |
| `batteryPercent` | number | Same as `battery.percent`, only when a battery is present |

```json
{"command": "status"}
```
```json
{"success": true, "timestamp": 512340, "data": {"address": "ana@beograd", "state": 3, "uptime": 512,
 "stationary": false, "role": "client", "backboneNearby": true, "powerSave": false, "probeRunning": false,
 "unix": 1781600000, "firmware": "0.16.0", "protocol": 4, "frequency": 869.525, "region": "EU_868",
 "maxPublicLength": 400, "knownNodes": 6, "txQueue": 0, "boot": 3120458841, "inboxLast": 12,
 "radioProfile": "long", "spreadingFactor": 12, "bandwidth": 125, "txPower": 20,
 "position": {"lat": 44.8125, "lon": 20.4612, "age": 340},
 "battery": {"present": true, "percent": 76, "mv": 3950, "level": "ok"}, "batteryPercent": 76}}
```

#### `settings`

What can be changed, with the allowed values. Since 0.3.0.

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `name` | string | Own node name (before `@`) |
| `subdomain` | string | Own subdomain (after `@`) |
| `stationary` | bool | Backbone role (older name) |
| `role` | string | `client` or `backbone` |
| `txPower` | number | Transmit power setting, dBm |
| `txPowerMin`, `txPowerMax` | number | 2 and 22 |
| `region` | string | Region used **after the next restart** |
| `activeRegion` | string | Region in use now |
| `regionMaxTxPower` | number | Highest power the active region allows, dBm |
| `dutyPercent` | number | Share of each hour the node may transmit in the active region |
| `regions` | string[] | All regions |
| `radioProfile` | string | Profile used after the next restart |
| `activeRadioProfile` | string | Profile in use now |
| `profiles` | string[] | `["long","medium","fast"]` |
| `blePin` | number | Pairing PIN |
| `pairedPhones` | number | Bonded phones |
| `encryptDirect` | bool | Direct messages are encrypted |
| `powerSave` | bool | Power saving setting (client nodes only use it) |
| `powerSaveActive` | bool | Power saving is in effect now |
| `sharePosition` | bool | The stored position goes into this node's announces |
| `hasPosition` | bool | The node has a position from the phone |
| `keyFingerprint` | string | This node's own key fingerprint, 3 groups of 4 hex digits |
| `knownKeys` | number | Keys of other nodes kept |

```json
{"command": "settings"}
```
```json
{"success": true, "timestamp": 9120, "data": {"name": "ana", "subdomain": "beograd", "stationary": false,
 "role": "client", "txPower": 20, "txPowerMin": 2, "txPowerMax": 22, "region": "EU_868",
 "activeRegion": "EU_868", "regionMaxTxPower": 22, "dutyPercent": 9,
 "regions": ["EU_868", "US_915", "ANZ_915", "IN_865"], "radioProfile": "long", "activeRadioProfile": "long",
 "profiles": ["long", "medium", "fast"], "blePin": 482913, "pairedPhones": 1, "encryptDirect": true,
 "powerSave": false, "powerSaveActive": false, "sharePosition": false, "hasPosition": true,
 "keyFingerprint": "8C1D 22AF 90B3", "knownKeys": 3}}
```

#### `setSettings`

Changes any subset of the settings. Since 0.3.0; `role`, `encryptDirect`,
`powerSave`, `blePin` 0.4.0; `region`, `sharePosition` 0.5.0.

| Request field | Type | Meaning |
|---|---|---|
| `txPower` | integer | 2-22 dBm. Applies now |
| `role` | string | `client` or `backbone`. Applies now |
| `stationary` | bool | Older form of `role` (true = backbone) |
| `radioProfile` | string | `long`, `medium` or `fast`. Applies after a restart |
| `region` | string | Region name, any letter case. Applies after a restart |
| `encryptDirect` | bool | Encrypt direct messages |
| `powerSave` | bool | Power saving on a client node |
| `sharePosition` | bool | Put the stored position in announces. Turning it on with a stored position also asks for an announce now (at most one per 5 minutes) |
| `blePin` | number | New pairing PIN, 100000-999999 |

The fields are applied in the order of this table's code: `txPower`,
`stationary`, `role`, `radioProfile`, `region`, `encryptDirect`, `powerSave`,
`sharePosition`, `blePin`. They are **not** applied all-or-nothing: on an error,
the fields before the bad one are already saved. If both `stationary` and
`role` are given, `role` wins.

Answer:

| Field | Type | Meaning |
|---|---|---|
| `blePin`, `txPower`, `stationary`, `role`, `encryptDirect`, `powerSave`, `powerSaveActive`, `sharePosition` | | As in `settings` |
| `radioProfile`, `region` | string | Values for after the restart |
| `rebootRequired` | bool | The profile or region differs from the one in use |

Errors: `txPower must be 2-22 dBm`, `role must be backbone or client`,
`Unknown radio profile: <name>`, `Unknown region: <name>`,
`blePin must have 6 digits and not start with 0`.


```json
{"command": "setSettings", "txPower": 14, "role": "backbone", "radioProfile": "medium"}
```
```json
{"success": true, "timestamp": 10230, "data": {"blePin": 482913, "txPower": 14, "stationary": true,
 "role": "backbone", "encryptDirect": true, "powerSave": false, "powerSaveActive": false,
 "sharePosition": false, "radioProfile": "medium", "region": "EU_868", "rebootRequired": true}}
```

#### `changeName`

Stores a new name. It is used after the next restart. Since before 0.3.0.

| Request field | Type | Meaning |
|---|---|---|
| `nodeId` | string | New name (before `@`). Required |
| `subdomain` | string | New subdomain. Required |

| Answer field | Type | Meaning |
|---|---|---|
| `oldAddress` | string | Address now |
| `newAddress` | string | Address after the restart |
| `rebootRequired` | bool | Always true |

Error: `Both nodeId and subdomain are required`.

This command does not check the characters of the name. What the node does at
boot with a name it cannot use is not covered here.

```json
{"command": "changeName", "nodeId": "ana", "subdomain": "zemun"}
```
```json
{"success": true, "timestamp": 11000, "data": {"oldAddress": "ana@beograd", "newAddress": "ana@zemun", "rebootRequired": true}}
```

#### `reboot`

Restarts the node about 1.5 s after the answer. Since 0.3.0.

Request: no fields. Answer: `{"rebooting": true}`.

```json
{"command": "reboot"}
```
```json
{"success": true, "timestamp": 12000, "data": {"rebooting": true}}
```

#### `forgetPhones`

Removes every bonded phone, about 1.5 s after the answer. The phone that asked
is removed too and must enter the PIN again next time. Since 0.4.0.

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `forgotten` | number | Phones bonded when the command came |

```json
{"command": "forgetPhones"}
```
```json
{"success": true, "timestamp": 13000, "data": {"forgotten": 2}}
```

### 3.2 Messages and delivery

#### `send`

Queues a message. Since before 0.3.0; `important` and `priority` 0.8.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `address` | string | required | `svet` or `@` for the public channel, `#name` for a private channel, `name@subdomain` for a direct message |
| `message` | string | required | The text, UTF-8. See limits below |
| `important` | bool | false | Direct messages: priority 200 |
| `priority` | integer | | Direct messages: priority, clamped to 64-254. Overrides `important` |

Without `important` or `priority`, a direct message gets the node's own
priority for direct messages (`priorities`, default 128). Public and channel
messages ignore both fields; they use the node's per-type priorities.

Length: a message is at most 400 bytes and is sent in up to 4 radio packets.
The real limit depends on the address and encryption. `status.maxPublicLength`
gives it for `svet`, `channels.maxLength` for private channels. A direct
message to a long address with encryption has a little less room.

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `id` | number | always | Message id (32-bit). `delivery` events use it |
| `to` | string | always | `svet` for public, otherwise the address as given |
| `channel` | string | always | `svet`, `#name` or `direct` |
| `status` | string | always | Always `queued`: the message is in the send queue, not delivered |
| `important` | bool | direct, priority 200 or more | |
| `encrypted` | bool | direct, encryption setting on | The `encryptDirect` setting is on. The node also needs its own keys to be ready to encrypt; the answer does not check that |
| `waitingForKey` | bool | with `encrypted` | No key for that node yet; the node asks for it first, so delivery takes longer |

Errors: `Address and message required`, or `Not sent: <reason>` where the
reason is one of `node not running`, `empty message`,
`messages can't start with ESC`, `name taken: pick another name`,
`unknown channel #<name>`, `message too long (max <n> bytes)`,
`invalid address, use name@subdomain`, `that is this node's own address`,
`message refused`.

What follows: a direct message gets `delivery` events (`relayed`, then
`delivered` or `failed`). Public and channel messages get none.

```json
{"command": "send", "address": "mika@test", "message": "Stizem za 10 minuta", "important": true}
```
```json
{"success": true, "timestamp": 20100, "data": {"id": 2864434397, "to": "mika@test", "channel": "direct",
 "status": "queued", "important": true, "encrypted": true}}
```

#### `sos`

Sends an emergency message to everyone, the same as holding the USR button for
3 seconds. It is sent again 2 times, 30 s apart. Since 0.3.0.

The text is made by the node: `SOS! Treba mi pomoc.`, the last position from
the phone (with its age) or `Pozicija nepoznata`, and the battery level if it
fits in one packet.

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `id` | number | Message id |
| `text` | string | The text sent |
| `repeats` | number | Extra sends, 2 |

Error: `SOS not sent: <reason>` (`node not running` or `message refused`). An
SOS is allowed even when the name is taken.

An SOS from this command does **not** produce an `sos` event. Only an SOS from
the node's button does.

```json
{"command": "sos"}
```
```json
{"success": true, "timestamp": 30500, "data": {"id": 1234567, "text": "SOS! Treba mi pomoc. Pozicija 44.81250,20.46120 (pre 3 min). Baterija 76%", "repeats": 2}}
```

#### `inbox`

Fetches one kept event (section 2.4). Since 0.3.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `since` | number | 0 | Last `seq` the client has. The answer has the first event after it |
| `boot` | number | 0 | The `boot` id that `since` belongs to. 0 means "don't know" |

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `boot` | number | always | The node's boot id now |
| `last` | number | always | Newest `seq` |
| `restarted` | bool | always | The given `boot` was not 0 and not the node's: the node restarted and `since` was treated as 0 |
| `uptime` | number | always | Node uptime, seconds |
| `item` | object | when there is an event | The event, as it was sent live (with `type`, `seq`, `boot`) |
| `remaining` | number | always | Events after `item`. 0 when none |
| `missed` | bool | only when true | Events after `since` were already dropped from the mailbox |

```json
{"command": "inbox", "since": 41, "boot": 3120458841}
```
```json
{"success": true, "timestamp": 5021000, "data": {"boot": 3120458841, "last": 44, "restarted": false, "uptime": 5021,
 "item": {"type": "message", "id": 77, "from": "mika@test", "message": "Gde si?", "channel": "direct",
  "priority": 128, "encrypted": true, "hops": 1, "rssi": -97, "snr": 4.5, "timestamp": 4990, "seq": 42, "boot": 3120458841},
 "remaining": 2}}
```

#### `history`

Asks a backbone node nearby for public and channel messages this node missed.
They arrive as `message` events with `history: true`. Since 0.6.0.

Request: no fields. Answer: `{"asked": true}`.

Error: `No backbone node nearby, or asked less than 30 s ago`. The same error
comes while the node is not yet operational.

```json
{"command": "history"}
```
```json
{"success": true, "timestamp": 40000, "data": {"asked": true}}
```

### 3.3 Encryption and channels

#### `security`

The security code with another node, and key actions. Since 0.4.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `address` | string | required | `name@subdomain` |
| `forget` | bool | false | Drop the stored key of that node (after it changed) |
| `request` | bool | false | Ask that node for its key now |

`forget` runs before `request`.

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `address` | string | always | As given |
| `haveKey` | bool | always | A key for that node is stored |
| `code` | string | when there is a key | Security code to compare in person: 3 groups of 4 hex digits, like `3FA2 91C0 7D4E`. Empty if this node's own keys are not ready |
| `ownFingerprint` | string | always | This node's key fingerprint |

Errors: `address required: name@subdomain` (no `@`, or `@` first),
`Unknown node` (with `request`, when the node cannot ask).

```json
{"command": "security", "address": "deki@zemun"}
```
```json
{"success": true, "timestamp": 50000, "data": {"address": "deki@zemun", "haveKey": true, "code": "3FA2 91C0 7D4E", "ownFingerprint": "8C1D 22AF 90B3"}}
```

#### `channels`, `addChannel`, `removeChannel`

Private channels. Messages to `#name` are encrypted with the channel key. Since
0.5.0.

| Command | Request fields | Effect |
|---|---|---|
| `channels` | none | List |
| `addChannel` | `name` (string, a leading `#` is removed), `key` (string, optional) | Joins a channel with that key, or makes a new one with a random key when `key` is left out |
| `removeChannel` | `name` (string, a leading `#` is removed) | Leaves the channel |

Name: 2-16 characters, lowercase letters, digits, `_` or `-`. Key: 16 bytes as
22 base64 characters. At most 8 channels.

All three answer with the list after the change:

| Answer field | Type | Meaning |
|---|---|---|
| `channels` | object[] | `name` (without `#`) and `key` (22 characters) |
| `max` | number | 8 |
| `maxLength` | number | Longest channel message in bytes |

Errors: `Channel name: 2-16 lowercase letters, digits, _ or -`,
`Channel key must be 22 characters (base64)`, `No room for more channels (max 8)`,
`Unknown channel: <name>`.

The key is secret: anyone with it can read the channel. The answer shows it
because the phone is paired.

```json
{"command": "addChannel", "name": "porodica"}
```
```json
{"success": true, "timestamp": 60000, "data": {"channels": [{"name": "porodica", "key": "q9X2mB7tVf0rK1sLp4ZcAw"}], "max": 8, "maxLength": 384}}
```

### 3.4 Network and diagnostics

#### `nodes`

Known nodes, closest first (fewest hops, then most recently heard), 4 per
answer. Since before 0.3.0; telemetry fields 0.5.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `offset` | number | 0 | Index of the first node to return |

| Answer field | Type | Meaning |
|---|---|---|
| `nodes` | object[] | Up to 4 nodes, see below |
| `count` | number | All known nodes |
| `offset` | number | As asked |

Each node:

| Field | Type | When | Meaning |
|---|---|---|---|
| `address` | string | always | |
| `hops` | number | always | Hops away |
| `rssi` | number | always | dBm of the last packet heard |
| `snr` | number | always | dB |
| `lastHeard` | number | always | Seconds ago |
| `stationary` | bool | always | Backbone node |
| `backbone` | bool | always | Same value as `stationary` |
| `mv`, `bat` | number | node sent its battery | Millivolts, percent |
| `temp` | number | node sent a temperature | °C, the chip's own sensor |
| `bbs` | bool | only true | Hosts a bulletin board |
| `archive` | bool | only true | Keeps an archive of the public channel |
| `stratum` | number | node knows the time | Time stratum (0.13.0) |
| `lat`, `lon` | number | node shares its position | Degrees |
| `tAge` | number | any telemetry above | Seconds since that announce |

Ask with `offset` 0, 4, 8, ... until `offset + 4 >= count`.

```json
{"command": "nodes", "offset": 0}
```
```json
{"success": true, "timestamp": 70000, "data": {"nodes": [
 {"address": "bora@beograd", "hops": 1, "rssi": -97, "snr": 4.5, "lastHeard": 12, "stationary": true, "backbone": true,
  "mv": 4100, "bat": 92, "temp": 31.5, "bbs": true, "stratum": 2, "tAge": 1800}],
 "count": 1, "offset": 0}}
```

#### `stats`

Counters since start. Since before 0.3.0; fields added up to 0.10.0.

Request: no fields.

| Answer field | Meaning |
|---|---|
| `messagesSent` | Messages this node sent |
| `messagesReceived` | Messages for this node |
| `messagesForwarded` | Packets relayed for others |
| `messagesDropped` | Duplicates dropped |
| `relaysCancelled` | Flood relays skipped because neighbours relayed first |
| `hopResends` | Resends to the next hop (0.6.0) |
| `unsentTries` | Send attempts that did not go out (0.6.0) |
| `messagesDelivered`, `messagesFailed` | Direct messages acknowledged or given up |
| `routingTableSize` | Routes known |
| `avgRSSI` | Average RSSI, dBm (decimal number) |
| `lastAnnounce` | Uptime in **milliseconds** of this node's last announce, 0 if none |
| `airtimeUsedMs` | Own airtime in the last hour, ms |
| `dutyCycleUsed` | Percent of the hourly airtime budget used |
| `heldMessages`, `heldReleased` | Backbone: direct messages kept for nodes out of reach, and sent on |
| `staticRouted` | Sent along a static route (0.7.0) |
| `nameConflicts` | Nodes told their name is taken (0.7.0) |
| `prioritiesCapped` | Backbone: other subdomains' messages lowered to the cap (0.8.0) |
| `routesLostSent`, `routesLostHeard` | Broken-route notices sent and acted on (0.8.0) |
| `filteredSenders`, `filteredTypes` | Backbone filter: packets kept here (0.10.0) |
| `routesBackSent`, `routesBackHeard` | "Route back" notices sent and heard (0.9.0) |
| `noiseFloor` | dBm, only once measured (0.6.0) |
| `receiveErrors` | Packets heard but not decoded (0.6.0) |
| `channelBusy` | Times the channel was busy before sending (0.6.0) |

All are numbers.

```json
{"command": "stats"}
```
```json
{"success": true, "timestamp": 80000, "data": {"messagesSent": 12, "messagesReceived": 30, "messagesForwarded": 41,
 "messagesDropped": 55, "relaysCancelled": 9, "hopResends": 2, "unsentTries": 0, "messagesDelivered": 10,
 "messagesFailed": 1, "routingTableSize": 6, "avgRSSI": -101.4, "lastAnnounce": 60500, "airtimeUsedMs": 41200,
 "dutyCycleUsed": 13, "heldMessages": 0, "heldReleased": 0, "staticRouted": 0, "nameConflicts": 0,
 "prioritiesCapped": 0, "routesLostSent": 0, "routesLostHeard": 0, "filteredSenders": 0, "filteredTypes": 0,
 "routesBackSent": 0, "routesBackHeard": 0, "noiseFloor": -121, "receiveErrors": 3, "channelBusy": 1}}
```

#### `trace`

Traceroute to a node. The result comes later as a `trace` event. Since 0.3.0.

| Request field | Type | Meaning |
|---|---|---|
| `target` | string | `name@subdomain`, required |

| Answer field | Type | Meaning |
|---|---|---|
| `id` | number | Trace id; the `trace` event has the same `id` |
| `target` | string | As given |

Errors: `node not running`, `invalid address, use name@subdomain`,
`that is this node's own address`, `too many traces running, try again soon`
(at most 4 wait at a time). These come without a `Not sent:` prefix.

```json
{"command": "trace", "target": "deki@zemun"}
```
```json
{"success": true, "timestamp": 90000, "data": {"id": 9876, "target": "deki@zemun"}}
```

#### `rangeTest`

A series of traceroutes to one node, with loss and signal statistics. Each
probe gives a `rangeProbe` event; the end gives a `rangeTest` event. Only one
test runs at a time; a new one stops the old one. Since 0.4.0.

Three forms:

| Request | Effect |
|---|---|
| `{"command":"rangeTest","target":"deki@zemun","count":20,"interval":30}` | Start |
| `{"command":"rangeTest","stop":true}` | Stop |
| `{"command":"rangeTest"}` (no `target`) | Report the test that runs |

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `target` | string | | Another node's `name@subdomain` |
| `count` | number | 20 | Probes, clamped to 1-100 |
| `interval` | number | 30 | Seconds between probes, clamped to 10-600 |
| `stop` | bool | | Must be exactly `true` |

Start answer: `active` (true), `target`, `count`, `interval` (seconds, after
clamping).

Stop answer: `{"stopped": true}`. A `rangeTest` event with `stopped: true`
follows (before the answer).

Report answer: `active`. When active also `target`, `interval`, and the
statistics `sent`, `answered`, `count`, `lossPercent`, and when something was
answered `avgRssi`, `minRssi`, `maxRssi`, `avgSnr`.

Errors: `Give the address of another node, like deki@zemun`,
`No range test running` (stop with nothing running).

```json
{"command": "rangeTest", "target": "deki@zemun", "count": 10, "interval": 20}
```
```json
{"success": true, "timestamp": 100000, "data": {"active": true, "target": "deki@zemun", "count": 10, "interval": 20}}
```

#### `probe`

"Who hears me?": asks the neighbours (one hop) how well they hear this node.
The answers come as one `probe` event. Since 0.7.0.

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `started` | bool | true |
| `seconds` | number | Longest time it can take |

Errors: `Already asking; wait for the answers`,
`Asked less than a minute ago; try again later`.

```json
{"command": "probe"}
```
```json
{"success": true, "timestamp": 110000, "data": {"started": true, "seconds": 140}}
```

#### `neighbourInfo`

This node's own list of direct neighbours (what it would answer if asked), and
whether it answers such questions. Since 0.15.0.

| Request field | Type | Meaning |
|---|---|---|
| `on` | bool | Optional. Answer other nodes' questions or not. Kept across restarts |

| Answer field | Type | Meaning |
|---|---|---|
| `backbone` | bool | This node is a backbone node |
| `neighbours` | object[] | Nodes heard directly (1 hop) in the last 2 hours: `address`, `snr` (dB, one decimal), `rssi` (dBm), `ageMin` (minutes since heard) |
| `on` | bool | Answers questions |
| `answered`, `refused` | number | Questions answered, and not answered (limit or switched off) |

An answer sent over the air holds at most 16 neighbours. This list is not cut.

```json
{"command": "neighbourInfo", "on": true}
```
```json
{"success": true, "timestamp": 120000, "data": {"backbone": false,
 "neighbours": [{"address": "bora@beograd", "snr": 4.5, "rssi": -97, "ageMin": 3}], "on": true, "answered": 2, "refused": 0}}
```

#### `askNeighbours`

Asks another node which nodes it hears directly. The answer comes as a
`neighbours` event. A node answers each asker at most once a minute. Since 0.15.0.

| Request field | Type | Meaning |
|---|---|---|
| `address` | string | `name@subdomain`, required |

| Answer field | Type | Meaning |
|---|---|---|
| `messageId` | number | Id of the question message |
| `address` | string | As given |

Errors (no prefix): `invalid address, use name@subdomain`, `node not running`,
`name taken: pick another name`, `that is this node's own address`, `too long`,
`message refused`.

```json
{"command": "askNeighbours", "address": "mika@test"}
```
```json
{"success": true, "timestamp": 130000, "data": {"messageId": 445566, "address": "mika@test"}}
```

#### `packetLog`

The last packets this node heard, sent and dropped, kept in RAM (48 entries).
Counters keep counting while the log is off. Since 0.16.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `on` | bool | | Keep new entries or not (not kept across restarts; on after start) |
| `clear` | bool | false | Empty the log. Numbers keep counting, so a reader sees the gap |
| `limit` | number | 10 | Entries to return, clamped to 1-20 |
| `since` | number | | Return entries with `seq` above this, oldest first. Without it: the newest `limit` entries, oldest first |

`on` and `clear` are applied first, then entries are read.

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `entries` | object[] | always | See below |
| `lastSeq` | number | always | Newest `seq` given out (0 when none) |
| `oldestSeq` | number | always | Oldest `seq` still kept; `lastSeq + 1` when empty |
| `lost` | number | with `since` | Entries after `since` that fell out (or were cleared) before this read |
| `more` | bool | with `since` | Newer entries remain; ask again with the last `seq` |
| `on` | bool | always | Log is on |
| `capacity` | number | always | 48 |
| `received`, `sent`, `dropped` | number | always | Counters since start |
| `drops` | object | always | Drops by reason. Keys: `duplicate`, `own echo`, `invalid`, `blocked`, `filtered`, `queue full`, `send failed` (some keys hold a space) |

Each entry:

| Field | Type | When | Meaning |
|---|---|---|---|
| `seq` | number | always | Entry number |
| `ageMs` | number | always | Milliseconds ago |
| `dir` | string | always | `R` heard, `T` sent, `D` dropped |
| `type` | string | always | Packet type name (appendix 9.2) |
| `typeCode` | number | always | Packet type number |
| `id` | number | always | Message id |
| `part` | number | always | Part (segment) number |
| `hops`, `maxHops` | number | always | Hop count and limit |
| `len` | number | always | Payload bytes |
| `prio` | number | always | Priority 0-255 |
| `from`, `to` | string | always | Addresses; may be empty when unknown |
| `rssi`, `snr` | number | `R`, and `D` with a signal | dBm; dB with one decimal |
| `reason` | string | `D` | One of the `drops` keys |

```json
{"command": "packetLog", "since": 41, "limit": 2}
```
```json
{"success": true, "timestamp": 140000, "data": {"entries": [
 {"seq": 42, "ageMs": 3200, "dir": "R", "type": "DATA", "typeCode": 1, "id": 447755, "part": 0, "hops": 1, "maxHops": 5,
  "len": 40, "prio": 64, "from": "mika@test", "to": "", "rssi": -87, "snr": 7.5},
 {"seq": 43, "ageMs": 1100, "dir": "D", "type": "DATA", "typeCode": 1, "id": 447755, "part": 0, "hops": 2, "maxHops": 5,
  "len": 40, "prio": 64, "from": "mika@test", "to": "", "rssi": -101, "snr": -2.0, "reason": "duplicate"}],
 "lastSeq": 43, "oldestSeq": 1, "lost": 0, "more": false, "on": true, "capacity": 48,
 "received": 30, "sent": 12, "dropped": 9,
 "drops": {"duplicate": 9, "own echo": 0, "invalid": 0, "blocked": 0, "filtered": 0, "queue full": 0, "send failed": 0}}}
```

### 3.5 Routes and priorities

#### `routes`, `setRoute`, `removeRoute`

Static routes, used only when no route was learned. Since 0.7.0.

| Command | Request fields | Effect |
|---|---|---|
| `routes` | none | List |
| `setRoute` | `pattern`, `via` (strings) | Adds or changes a route |
| `removeRoute` | `pattern` (string) | Removes a route |

`pattern` is `*` (everything), `@subdomain` or `name@subdomain`. The most
specific match wins. `via` is a neighbour's `name@subdomain`. At most 8 routes.
Kept across restarts.

All three answer:

| Answer field | Type | Meaning |
|---|---|---|
| `routes` | object[] | `pattern`, `via` |
| `max` | number | 8 |
| `used` | number | Messages sent along static routes since start |

Errors: `Use *, @subdomain or name@subdomain, and a neighbour's name@subdomain; at most 8 routes`,
`No route for <pattern>`.

```json
{"command": "setRoute", "pattern": "*", "via": "kula@divcibare"}
```
```json
{"success": true, "timestamp": 150000, "data": {"routes": [{"pattern": "*", "via": "kula@divcibare"}], "max": 8, "used": 0}}
```

#### `priorities`, `setPriorities`

The node's priority for each kind of its own traffic, and the cap a backbone
node applies to other subdomains. Higher goes first. Since 0.9.0.

| Request field (`setPriorities`) | Type | Range | Default |
|---|---|---|---|
| `public` | integer | 1-199 | 64 |
| `channel` | integer | 1-199 | 64 |
| `direct` | integer | 64-199 | 128 |
| `announce` | integer | 1-199 | 32 |
| `globalCap` | integer | 64-254 | 128 |
| `reset` | bool | | Start from the defaults, then apply the other fields |

`setPriorities` checks every field before it saves anything: one bad value
changes nothing. `priorities` takes no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `public`, `channel`, `direct`, `announce`, `globalCap` | number | Values now |
| `default` | bool | All values are the defaults |
| `important` | number | 200, the priority of an important direct message |
| `min`, `max` | number | 1, 199 |
| `directMin` | number | 64 |
| `capMin`, `capMax` | number | 64, 254 |
| `capped` | number | Messages lowered to the cap since start |

Error: `Priorities are 1-199 (direct from 64), the global cap 64-254`.

```json
{"command": "setPriorities", "direct": 150, "globalCap": 100}
```
```json
{"success": true, "timestamp": 160000, "data": {"public": 64, "channel": 64, "direct": 150, "announce": 32, "globalCap": 100,
 "default": false, "important": 200, "min": 1, "max": 199, "directMin": 64, "capMin": 64, "capMax": 254, "capped": 0}}
```

### 3.6 Admin and blocking

#### `admins`, `addAdmin`, `removeAdmin`

Who may send remote admin commands to this node. Since 0.5.0.

| Command | Request fields |
|---|---|
| `admins` | none |
| `addAdmin` | `address` (string, `name@subdomain`) |
| `removeAdmin` | `address` (string) |

| Answer field | Type | Meaning |
|---|---|---|
| `admins` | string[] | Addresses |
| `max` | number | 8 |

Errors: `Use name@subdomain; at most 8 admins`, `Not on the list: <address>`.

```json
{"command": "addAdmin", "address": "ana@beograd"}
```
```json
{"success": true, "timestamp": 170000, "data": {"admins": ["ana@beograd"], "max": 8}}
```

#### `admin`

Sends a remote admin command to another node, as an encrypted direct message.
The answer comes later as an `adminReply` event with the same `tag`. Since 0.5.0.

| Request field | Type | Meaning |
|---|---|---|
| `to` | string | Target `name@subdomain` |
| `cmd` | string | Remote command, 1-120 characters (table below) |

| Answer field | Type | Meaning |
|---|---|---|
| `tag` | number | Request tag (16-bit) |
| `to` | string | As given |

Errors (no prefix): `node not running`, `encryption keys are not ready`,
`invalid address, use name@subdomain` (also for own address),
`empty or too long command`, `message refused`.

The target answers only if this node is on its admin list, and only to an
encrypted direct message. Otherwise it replies `{"err":"not allowed"}`.

Remote commands and their reply (the `reply` object of the `adminReply` event).
Every reply has `c`, the command word. A failure adds `err`.

| `cmd` | Reply fields |
|---|---|
| `status` | `v` firmware, `up` uptime s, `role`, `region`, `tx` dBm in use, `nodes`, `queue`, `duty` %, `held` (backbone), `mv` and `bat` (with battery) |
| `air` | `nf` noise floor dBm (once known), `rssi` average, `rx`, `rxErr`, `busy`, `sent`, `sendErr`, `airS` airtime s in the last hour, `duty`, `fwd`, `skip`, `again`, `dup`, `nodes` |
| `get` | `role`, `tx`, `power` (`save`/`full`), `region` (after restart), `encrypt` |
| `set tx\|role\|power\|region <value>` | `ok`, `key`, `reboot` (region changed); or `err`: `unknown setting`, `bad value` |
| `probe` | `ok`, `s` seconds; or `err`: `running`, `too soon` |
| `heard` | `run` (probe running), `n`: up to 10 rows `[address, SNR there, SNR here]`, `more` (rows left out) |
| `routes` | `r`: `"pattern>via"` strings, `used` |
| `route <pattern> <via>`, `route del <pattern>` | `ok`, or `err`: `bad route` |
| `filter [words]` | `ok`/`err` when words given; `t` 4 characters for public, channels, traces, announces; `s` blocked senders; `fs`, `ft` counters; `client` (true when the filter waits) |
| `board [words]` | `ok`/`err`; `on`, `n` posts, `lang`, `days`, `a` answered, `r` refused |
| `archive [words]` | `ok`/`err`; `on`, `n`, `all` (scope everything), `lang`, `kb`, `a`, `r` |
| `reboot` | `ok`; the node restarts about 20 s later |
| anything else | `err`: `unknown command` |

The words for `filter`, `board` and `archive` are the same as the serial
console's (section 5). In the `filter` reply, `t` is four `0`/`1` characters
for public, channels, traces and announces, `1` meaning "kept here".

```json
{"command": "admin", "to": "krov@zemun", "cmd": "status"}
```
```json
{"success": true, "timestamp": 180000, "data": {"tag": 4211, "to": "krov@zemun"}}
```

#### `blocked`, `block`, `unblock`

Nodes whose messages this node hides. It still relays their packets for
others and acknowledges their direct messages. An SOS always gets through.
Since 0.6.0.

| Command | Request fields |
|---|---|
| `blocked` | none |
| `block` | `address` (string, `name@subdomain`) |
| `unblock` | `address` (string) |

| Answer field | Type | Meaning |
|---|---|---|
| `blocked` | string[] | Addresses |
| `max` | number | 16 |
| `hidden` | number | Messages hidden since start |

Errors: `Use name@subdomain; at most 16 blocked`, `Not blocked: <address>`.

```json
{"command": "block", "address": "spam@negde"}
```
```json
{"success": true, "timestamp": 190000, "data": {"blocked": ["spam@negde"], "max": 16, "hidden": 0}}
```

### 3.7 Backbone services

#### `filter`, `setFilter`

What a backbone node carries for the wider network. It only acts while the
node is a backbone node. Since 0.10.0.

| Request field (`setFilter`) | Type | Meaning |
|---|---|---|
| `public` | bool | Keep other subdomains' public messages here |
| `channels` | bool | Keep other subdomains' channel messages here |
| `traces` | bool | Keep traces (and range tests) across subdomains here |
| `announces` | bool | Keep other subdomains' announces here |
| `block` | string | Add a blocked sender: `name@subdomain` or `@subdomain` |
| `unblock` | string | Remove a blocked sender (no error if not listed) |
| `clear` | bool | Start from an empty filter, then apply the other fields |

`unblock` is applied before `block`. If `block` fails, nothing is saved.
`filter` takes no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `public`, `channels`, `traces`, `announces` | bool | Settings |
| `blocked` | string[] | Blocked senders |
| `max` | number | 16 |
| `active` | bool | The node is a backbone node, so the filter acts |
| `keptSenders`, `keptTypes` | number | Packets kept here since start |

Error: `Use name@subdomain or @subdomain, not already listed, at most 16`.

```json
{"command": "setFilter", "public": true, "block": "@spam"}
```
```json
{"success": true, "timestamp": 200000, "data": {"public": true, "channels": false, "traces": false, "announces": false,
 "blocked": ["@spam"], "max": 16, "active": true, "keptSenders": 0, "keptTypes": 0}}
```

#### `board`, `setBoard`

The node's bulletin board. Other people use it with direct messages to the
node (README "New in 0.11.0"). Since 0.11.0.

| Request field | Command | Type | Meaning |
|---|---|---|---|
| `offset` | `board` | number | First post to return, newest first. Default 0 |
| `enabled` | `setBoard` | bool | Board on or off |
| `language` | `setBoard` | string | `sr` or `en`, the language of the board's answers |
| `maxAgeDays` | `setBoard` | integer | 0 (keep forever) to 255. Default 14 |
| `delete` | `setBoard` | integer | Remove the post with this id |
| `clear` | `setBoard` | bool | Remove all posts |

`setBoard` applies `language`, `maxAgeDays`, `delete`, `clear`, `enabled` in
this order. On an error, the fields before it are already applied.
`setBoard` answers like `board` at offset 0.

| Answer field | Type | Meaning |
|---|---|---|
| `enabled` | bool | |
| `language` | string | `sr` or `en` |
| `maxAgeDays` | number | |
| `answered`, `refused` | number | Answers sent, and questions not answered (over the limit) |
| `max` | number | 40 posts |
| `count` | number | Posts kept |
| `offset` | number | As asked |
| `posts` | object[] | Up to 3: `id`, `author`, `topic` (only when set), `text` (up to 200 bytes), `age` (minutes) |

Errors: `Language is sr or en`, `Days are 0 (forever) to 255`, `No such post`.

```json
{"command": "board", "offset": 0}
```
```json
{"success": true, "timestamp": 210000, "data": {"enabled": true, "language": "sr", "maxAgeDays": 14, "answered": 5,
 "refused": 0, "max": 40, "count": 1, "offset": 0,
 "posts": [{"id": 3, "author": "mika@test", "topic": "voda", "text": "Cesma na trgu radi", "age": 95}]}}
```

#### `archive`, `setArchive`

The node's archive of the public channel. Since 0.12.0.

| Request field | Command | Type | Meaning |
|---|---|---|---|
| `offset` | `archive` | number | First match to return, newest first. Default 0 |
| `find` | `archive` | string | Only messages holding all these words (text or sender), any letter case |
| `from` | `archive` | string | Only messages from this sender: `name` (any subdomain) or `name@subdomain` |
| `enabled` | `setArchive` | bool | Archive on or off |
| `scope` | `setArchive` | string | `sub` (own subdomain) or `all` (everything heard) |
| `language` | `setArchive` | string | `sr` or `en`, for answers over the air |
| `clear` | `setArchive` | bool | Remove all messages |

`setArchive` applies `scope`, `language`, `clear`, `enabled` in this order and
answers like `archive` at offset 0 with no search.

| Answer field | Type | Meaning |
|---|---|---|
| `enabled` | bool | |
| `scope` | string | `sub` or `all` |
| `language` | string | `sr` or `en` |
| `count` | number | Messages kept |
| `bytes`, `maxBytes` | number | Flash used and available |
| `recorded`, `skipped` | number | Messages stored, and not stored (duplicates, out of scope) |
| `answered`, `refused` | number | Questions over the air answered and refused |
| `errors` | number | Flash write errors |
| `total` | number | Messages that match the search |
| `window` | number | 512: a search only looks through the newest 512 matches |
| `offset` | number | As asked |
| `messages` | object[] | Up to 3: `id`, `author`, `text` (up to 400 bytes), `age` (minutes, counted by the archive's own clock), `own` (only true), `sos` (only true) |

Errors: `Scope is sub or all`, `Language is sr or en`.

```json
{"command": "archive", "find": "voda", "offset": 0}
```
```json
{"success": true, "timestamp": 220000, "data": {"enabled": true, "scope": "sub", "language": "sr", "count": 120,
 "bytes": 18432, "maxBytes": 524288, "recorded": 120, "skipped": 4, "answered": 2, "refused": 0, "errors": 0,
 "total": 1, "window": 512, "offset": 0, "messages": [{"id": 88, "author": "mika@test", "text": "Nestalo vode u ulici", "age": 300}]}}
```

### 3.8 Time, position and map

#### `time`, `setTime`

The node's clock. The board has no battery-backed clock, so the time comes from
the phone, the console or the mesh. Since 0.13.0.

| Request field (`setTime`) | Type | Meaning |
|---|---|---|
| `unix` | number | UTC seconds since 1970. Must be from 2026-01-01 up to 2100-01-01 |
| `tz` | integer | Local offset in minutes, -840 to 840. Kept across restarts |

Both are optional. `tz` is applied before `unix`, so a bad `unix` still leaves
a new `tz` saved. `time` takes no fields.

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `valid` | bool | always | The node knows the time |
| `unix` | number | always | UTC seconds now, 0 when not known |
| `tz` | number | always | Offset in minutes |
| `source` | string | always | `phone`, `mesh`, `cli` or `none` |
| `stratum` | number | when valid | 1 when set from a phone or the console, +1 per hop and per day since |
| `ageMin` | number | when valid | Minutes since it was set |
| `fromPhone`, `fromMesh`, `refused` | number | always | Times taken from a phone and the mesh, and times refused |
| `answers` | number | always | Times this node answered another node's request for the time |
| `caughtUpMin` | number | always | Minutes the archive and board ages were moved on for the time the node was off |

Errors: `Time zone is minutes from UTC, -840 to 840`,
`Not a time between 2026 and 2100`.

```json
{"command": "setTime", "unix": 1781600000, "tz": 60}
```
```json
{"success": true, "timestamp": 230000, "data": {"valid": true, "unix": 1781600000, "tz": 60, "source": "phone",
 "stratum": 1, "ageMin": 0, "fromPhone": 3, "fromMesh": 0, "refused": 0, "answers": 0, "caughtUpMin": 0}}
```

#### `position`

The phone's position. The node uses it in the SOS text and, with
`sharePosition`, in its announces. Since 0.3.0.

| Request field | Type | Meaning |
|---|---|---|
| `lat` | number | -90 to 90, required |
| `lon` | number | -180 to 180, required |

Answer: `{"stored": true}`. Errors: `lat and lon required`, `Invalid position`.

Kept in flash only when it moved about 100 m from what is stored.

```json
{"command": "position", "lat": 44.8125, "lon": 20.4612}
```
```json
{"success": true, "timestamp": 240000, "data": {"stored": true}}
```

#### `announce`

Sends this node's announce (battery, temperature, time, and position when
shared) now. Since 0.5.0.

Request: no fields. Answer: `{"announced": true}`.

Error: `Not sent: the node is still starting, or it announced a few minutes ago; try again later`. At most one announce per
5 minutes. The same error comes while the node is not yet operational, even
though the reason is different.

```json
{"command": "announce"}
```
```json
{"success": true, "timestamp": 250000, "data": {"announced": true}}
```

#### `map`

This node and every node whose announce carried telemetry, 4 nodes per answer.
Since 0.5.0.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `offset` | number | 0 | Index of the first node |

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `self` | object | offset 0 | `address`, `backbone`, the telemetry fields as in `nodes` (`mv`, `bat`, `temp`, `bbs`, `archive`, `stratum`), `lat` and `lon` (the stored position, also when it is not shared), `shared` (bool) |
| `nodes` | object[] | always | Up to 4: `address`, telemetry fields as in `nodes`, `tAge` |
| `count` | number | always | Nodes with telemetry |
| `offset` | number | always | As asked |

The node keeps telemetry of up to 32 nodes.

Note: `self.stratum` is not filled in. This node's own telemetry does not
include its time, so `self` never has `stratum`.

```json
{"command": "map", "offset": 0}
```
```json
{"success": true, "timestamp": 260000, "data": {"self": {"address": "ana@beograd", "backbone": false, "mv": 3950,
 "bat": 76, "temp": 33.0, "lat": 44.8125, "lon": 20.4612, "shared": false},
 "nodes": [{"address": "bora@beograd", "mv": 4100, "bat": 92, "lat": 44.81, "lon": 20.45, "tAge": 1800}], "count": 1, "offset": 0}}
```

### 3.9 Waypoints

A waypoint is a named place sent to `svet`, a private channel or one node.
Each node keeps up to 32 waypoints, at most 8 per author (8 of its own), in
flash. Expired ones drop out. Since 0.15.0.

Waypoint object (in answers and in the `waypoint` event):

| Field | Type | Meaning |
|---|---|---|
| `id` | number | 1-65535, unique per author |
| `author` | string | Address of the node that made it |
| `lat`, `lon` | number | Degrees (7 decimals) |
| `name` | string | Up to 30 bytes |
| `note` | string | Up to 100 bytes, may be empty |
| `icon` | string | One letter `a`-`z`, or `-` for none |
| `expires` | number | UTC seconds, 0 = no end |
| `to` | string | `""` = svet, `#channel`, or an address |
| `ageSec` | number | Seconds since this node sent or heard it |

The console shows ids as 4 hex digits. The API uses plain numbers.

#### `waypoints`

Request: no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `waypoints` | object[] | All kept waypoints |
| `max` | number | 32 |
| `maxOwn` | number | 8 |
| `maxName`, `maxNote` | number | 30, 100 (bytes) |

```json
{"command": "waypoints"}
```
```json
{"success": true, "timestamp": 270000, "data": {"waypoints": [{"id": 12, "author": "ana@beograd", "lat": 45.2671, "lon": 19.8335,
 "name": "Kod mosta", "note": "", "icon": "f", "expires": 0, "to": "", "ageSec": 40}], "max": 32, "maxOwn": 8, "maxName": 30, "maxNote": 100}}
```

#### `sendWaypoint`

Sends a new waypoint, or moves one of this node's own (same `id`).

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `lat` | number | required | -90 to 90 |
| `lon` | number | required | -180 to 180 |
| `name` | string | required | 1-30 bytes, no `;`, no line breaks |
| `note` | string | `""` | Up to 100 bytes, no line breaks |
| `icon` | string | `-` | One letter `a`-`z`, or `-` |
| `to` | string | svet | `svet`, `@` or `""` for svet, `#channel`, or `name@subdomain` |
| `id` | integer | new | 1-65535. An own waypoint's id moves it. Without it, a free id is picked |
| `expiresMin` | integer | no end | 1-525600 minutes from now. Needs the node to know the time |

| Answer field | Type | Meaning |
|---|---|---|
| `messageId` | number | Id of the message that carried it |
| `waypoint` | object | The waypoint as kept |

A `waypoint` event with `deleted: false` comes before the answer.

Errors: `lat must be a number from -90 to 90`,
`lon must be a number from -180 to 180`, `Icon must be a letter a-z`,
`id must be 1-65535`, `expiresMin must be 1-525600`,
`The node doesn't know the time: connect the app or set it`,
`No position (0, 0)`, `A waypoint needs a name`, `Name longer than 30 bytes`,
`Name cannot hold ';'`, `Note longer than 100 bytes`,
`Line breaks are not allowed`, `Expiry is not a real time`,
`Expiry is in the past`, `At most 8 own waypoints: delete one first`, and the
send errors listed under `askNeighbours` plus `unknown channel #<name>`.

```json
{"command": "sendWaypoint", "lat": 45.2671, "lon": 19.8335, "name": "Kod mosta", "icon": "f", "to": "#planina", "expiresMin": 120}
```
```json
{"success": true, "timestamp": 280000, "data": {"messageId": 99887, "waypoint": {"id": 12, "author": "ana@beograd",
 "lat": 45.2671, "lon": 19.8335, "name": "Kod mosta", "note": "", "icon": "f", "expires": 1781607200, "to": "#planina", "ageSec": 0}}}
```

#### `deleteWaypoint`

Deletes one of this node's own waypoints and tells everyone it was sent to.

| Request field | Type | Meaning |
|---|---|---|
| `id` | integer | 1-65535, required |

| Answer field | Type | Meaning |
|---|---|---|
| `messageId` | number | Id of the message that carried the deletion |
| `id` | number | As given |

A `waypoint` event with `deleted: true` comes before the answer.

Errors: `id is needed`, `id must be 1-65535`, `No own waypoint with that id`,
and the send errors.

```json
{"command": "deleteWaypoint", "id": 12}
```
```json
{"success": true, "timestamp": 290000, "data": {"messageId": 99901, "id": 12}}
```

### 3.10 Quick messages

The texts the node's button sends (short press: next text, long press: send).
Since 0.14.0.

#### `quickMessages`, `setQuickMessages`

| Request field (`setQuickMessages`) | Type | Meaning |
|---|---|---|
| `texts` | string[] | 1-8 texts, each 1-60 bytes after trimming, no line breaks or control characters. Replaces the whole list |
| `reset` | bool | Use the built-in texts instead (`texts` is then ignored) |

The list changes only if every text is valid. `quickMessages` takes no fields.

| Answer field | Type | Meaning |
|---|---|---|
| `texts` | string[] | The texts |
| `default` | bool | The built-in texts are in use |
| `max` | number | 8 |
| `maxBytes` | number | 60 |

Errors: `texts must be a list`, `Every text must be a string`,
`At least one text is needed`, `At most 8 texts`, `Empty text`,
`Text longer than 60 bytes`, `Text has a line break or control character`.

```json
{"command": "setQuickMessages", "texts": ["OK", "Stizem", "Gde si?"]}
```
```json
{"success": true, "timestamp": 300000, "data": {"texts": ["OK", "Stizem", "Gde si?"], "default": false, "max": 8, "maxBytes": 60}}
```

#### `sendQuick`

Sends one quick message, as the button would.

| Request field | Type | Default | Meaning |
|---|---|---|---|
| `index` | integer | required | 0-based index into `texts` |
| `to` | string | `""` | `""` for svet, `#channel` or `name@subdomain` |

| Answer field | Type | Meaning |
|---|---|---|
| `id` | number | Message id |
| `index` | number | As given |
| `text` | string | The text sent |
| `to` | string | As given (`""` = svet) |

A `quickSent` event with `button: false` comes before the answer.

Errors: `index must be 0-<n-1>`, and the send errors of the node (no prefix),
like `unknown channel #<name>` or `invalid address, use name@subdomain`. The
node refuses the same text to the same place within 10 s only for the button,
not for this command (the check is in the button logic).

```json
{"command": "sendQuick", "index": 1, "to": "mika@test"}
```
```json
{"success": true, "timestamp": 310000, "data": {"id": 556677, "index": 1, "text": "Stizem", "to": "mika@test"}}
```

### 3.11 MQTT and Wi-Fi

#### `mqtt`, `setMqtt`

The MQTT bridge (section 7). Since 0.5.0. These commands work even if the mesh
node failed to start.

| Request field (`setMqtt`) | Type | Limit | Meaning |
|---|---|---|---|
| `enabled` | bool | | Bridge on or off |
| `ssid` | string | 32 bytes | Wi-Fi name (trimmed) |
| `wifiPass` | string | 64 bytes | Wi-Fi password |
| `host` | string | 64 bytes | Broker host name or IP (trimmed) |
| `port` | integer | 1-65535 | Broker port, default 1883 |
| `user` | string | 64 bytes | Broker user, may be empty |
| `pass` | string | 64 bytes | Broker password |
| `prefix` | string | 1-32 bytes, no `#`, `+`, `/` or space | Topic prefix, default `realmesh` (trimmed) |

A field left out keeps its value. A field sent as `""` is set to empty, so
send a password only to change it. Turning the bridge on needs `ssid` and
`host`. Saving restarts the bridge with the new values. `port` must be 1-65535
(error `port must be 1-65535`).

| Answer field | Type | Meaning |
|---|---|---|
| `enabled` | bool | |
| `ssid`, `host`, `user`, `prefix` | string | |
| `port` | number | |
| `wifiPassSet`, `passSet` | bool | A password is stored. Passwords are never sent back |
| `state` | string | `off`, `wifi` (joining Wi-Fi), `broker` (connecting to the broker), `online` |
| `topic` | string | Base topic, `<prefix>/<node>`. Left out if the node is not running |

Error (one text for every problem):
`Needs a Wi-Fi name and a server to turn on; the prefix can't hold # + / or spaces`.
It is also given for a value over its length limit or port 0.

```json
{"command": "setMqtt", "enabled": true, "ssid": "Kuca", "wifiPass": "tajna123", "host": "192.168.1.10", "port": 1883}
```
```json
{"success": true, "timestamp": 320000, "data": {"enabled": true, "ssid": "Kuca", "wifiPassSet": true, "host": "192.168.1.10",
 "port": 1883, "user": "", "passSet": false, "prefix": "realmesh", "state": "wifi", "topic": "realmesh/ana_beograd"}}
```

### 3.12 Firmware update

Since 0.3.0. See section 6 for the whole procedure.

#### `otaBegin`

| Request field | Type | Meaning |
|---|---|---|
| `size` | number | Image size in bytes, 1 to `maxSize` |
| `md5` | string | MD5 of the image, 32 hex characters (any case) |

A running update is cancelled first. Answers like `otaStatus`.

Errors: `Image size <n> does not fit (max <m>)`, `md5 must be 32 hex characters`,
`Update.begin failed: <reason>`, `Invalid md5`.

```json
{"command": "otaBegin", "size": 1376256, "md5": "9e107d9d372bb6826bd81d3542a419d6"}
```
```json
{"success": true, "timestamp": 330000, "data": {"active": true, "received": 0, "size": 1376256, "maxSize": 1966080, "firmware": "0.16.0"}}
```

#### `otaStatus`

Request: no fields.

| Answer field | Type | When | Meaning |
|---|---|---|---|
| `active` | bool | always | An update is running |
| `received` | number | always | Bytes written so far |
| `size` | number | always | Bytes announced |
| `maxSize` | number | always | Largest image that fits |
| `firmware` | string | always | Version running now |
| `error` | string | after a failure | Why the last update stopped |

`otaStatus` always answers `success: true`. Check `active` and `error`.

```json
{"command": "otaStatus"}
```
```json
{"success": true, "timestamp": 340000, "data": {"active": true, "received": 524288, "size": 1376256, "maxSize": 1966080, "firmware": "0.16.0"}}
```

#### `otaEnd`

Checks that all bytes came and the MD5 matches, marks the new image for boot
and restarts about 1.5 s after the answer.

Request: no fields. Answer: `{"rebooting": true}`.

Errors: `No update in progress` (or the reason the last one stopped),
`Only <n> of <m> bytes arrived`, `Verification failed: <reason>`.

```json
{"command": "otaEnd"}
```
```json
{"success": true, "timestamp": 350000, "data": {"rebooting": true}}
```

#### `otaAbort`

Cancels a running update ("Cancelled from the app"). Answers like `otaStatus`.
With no update running it changes nothing.

```json
{"command": "otaAbort"}
```
```json
{"success": true, "timestamp": 360000, "data": {"active": false, "received": 524288, "size": 1376256, "maxSize": 1966080, "firmware": "0.16.0", "error": "Cancelled from the app"}}
```

### 3.13 LED and display

Since before 0.3.0. The app does not use these.

#### `led`

| `action` | Other fields | Answer `data` |
|---|---|---|
| `on`, `off` | | `{"state":"on"}` / `{"state":"off"}` |
| `toggle` | | `{"state":"on"\|"off"}` |
| `heartbeat` | `enabled` (bool, false when left out) | `{"heartbeat": bool}` |
| `interval` | `interval` (ms, 100-10000) | `{"interval": n}` |
| `status` | | `state`, `heartbeat`, `interval` |
| `flash` | `pattern`: `success`, `error` or `warning` | `{"flash": pattern}` |

Errors: `LED manager not available`, `Invalid interval (100-10000ms)`,
`Invalid flash pattern`, `Invalid LED action`.

```json
{"command": "led", "action": "flash", "pattern": "success"}
```
```json
{"success": true, "timestamp": 370000, "data": {"flash": "success"}}
```

#### `display`

| `action` | Other fields | Answer `data` |
|---|---|---|
| `next`, `prev` | | `{"screen": n}` |
| `set` | `screen` (0-4: home, messages, quick message, neighbours, node info) | `{"screen": n}` |
| `message` | `title`, `message` (strings), `type` (`info` default, `error`, `warning`, `success`), `duration` (ms, default 5000) | `{"message":"shown"}` |
| `status` | | `currentScreen`, `batteryPercent`, `unreadMessages` |

Screens: 0 home, 1 messages, 2 quick message, 3 neighbours, 4 about this node.

Errors: `Display manager not available`, `Invalid screen number (0-4)`,
`Invalid display action`.

```json
{"command": "display", "action": "message", "title": "Test", "message": "Zdravo", "duration": 3000}
```
```json
{"success": true, "timestamp": 380000, "data": {"message": "shown"}}
```

---

## 4. Events

Events come on their own, as notifications (section 1.1), as `EVT` lines
(section 1.2) and, except `rangeProbe`, from the mailbox (section 2.4). Every
event below has `type`, and all but `rangeProbe` also have `seq` and `boot`.
They are not repeated in the tables.

| `type` | When | Since |
|---|---|---|
| [`message`](#message) | A message for this node arrived | before 0.3.0 |
| [`delivery`](#delivery) | A direct message this node sent changed state | before 0.3.0 |
| [`sos`](#sos) | The node's button sent an SOS | 0.3.0 |
| [`battery`](#battery) | The battery level changed | 0.3.0 |
| [`trace`](#trace) | A traceroute finished | 0.3.0 |
| [`rangeProbe`](#rangeprobe) | One range test probe finished | 0.4.0 |
| [`rangeTest`](#rangetest) | A range test ended | 0.4.0 |
| [`key`](#key) | Something happened to another node's key | 0.4.0 |
| [`adminReply`](#adminreply) | A remote admin answer arrived | 0.5.0 |
| [`probe`](#probe) | "Who hears me?" finished | 0.7.0 |
| [`nameTaken`](#nametaken) | Another node holds this node's name | 0.7.0 |
| [`routeBack`](#routeback) | A node that could not be reached can be reached again | 0.9.0 |
| [`quickSent`](#quicksent) | A quick message was sent | 0.14.0 |
| [`waypoint`](#waypoint) | A waypoint was added, moved or deleted | 0.15.0 |
| [`neighbours`](#neighbours) | Another node answered `askNeighbours` | 0.15.0 |

#### `message`

A message for this node: direct, public (`svet`), on a joined channel, or
replayed from history. Messages from blocked nodes are not reported (except
SOS). Messages the node handles itself are not reported as `message`: admin
commands and replies, waypoints, neighbour questions and answers, and
questions to this node's board or archive that it answers.

| Field | Type | When | Meaning |
|---|---|---|---|
| `id` | number | always | Message id |
| `from` | string | always | Sender address |
| `message` | string | always | Text |
| `channel` | string | always | `svet`, `direct` or `#name` |
| `emergency` | bool | only true | SOS |
| `important` | bool | only true | Priority 200 or more (not with `emergency`) |
| `priority` | number | not for SOS | 0-255 (0.8.0) |
| `encrypted` | bool | only true | Was encrypted (direct or channel) |
| `history` | bool | only true | Missed earlier and replayed by a backbone node (0.6.0) |
| `ageMin` | number | with `history` | About how many minutes ago it was sent |
| `hops` | number | always | Hops it took. 0 for a `history` replay |
| `rssi`, `snr` | number | always | Signal of the last hop |
| `timestamp` | number | always | Uptime seconds when it arrived |

```json
{"type": "message", "id": 77, "from": "mika@test", "message": "Gde si?", "channel": "direct", "priority": 128,
 "encrypted": true, "hops": 1, "rssi": -97, "snr": 4.5, "timestamp": 4990, "seq": 42, "boot": 3120458841}
```

#### `delivery`

| Field | Type | Meaning |
|---|---|---|
| `id` | number | The `id` from the `send` answer |
| `to` | string | Recipient address |
| `status` | string | `relayed` (a neighbour passed it on, 0.5.0), `delivered` (the recipient acknowledged it) or `failed` (no acknowledgement after all retries) |

A message that `failed` can still turn `delivered` later, when a late
acknowledgement comes (store and forward). No `timestamp`.

```json
{"type": "delivery", "id": 2864434397, "to": "mika@test", "status": "delivered", "seq": 43, "boot": 3120458841}
```

#### `sos`

Only for an SOS from the node's button, not for the `sos` command.

| Field | Type | Meaning |
|---|---|---|
| `id` | number | Message id |
| `message` | string | The SOS text |
| `timestamp` | number | Uptime seconds |

```json
{"type": "sos", "id": 12345, "message": "SOS! Treba mi pomoc. Pozicija nepoznata. Baterija 40%", "timestamp": 700, "seq": 3, "boot": 3120458841}
```

#### `battery`

When the battery level changes between `ok`, `low` and `critical`.

| Field | Type | Meaning |
|---|---|---|
| `level` | string | `ok`, `low` or `critical` |
| `percent` | number | |
| `mv` | number | Millivolts |
| `timestamp` | number | Uptime seconds |

```json
{"type": "battery", "level": "low", "percent": 18, "mv": 3655, "timestamp": 9000, "seq": 5, "boot": 3120458841}
```

#### `trace`

The result of a `trace` command (not of range test probes, see `rangeProbe`).

| Field | Type | When | Meaning |
|---|---|---|---|
| `id` | number | always | The `id` from the `trace` answer |
| `target` | string | always | |
| `success` | bool | always | False when no answer came in time |
| `timestamp` | number | always | Uptime seconds |
| `forward` | object[] | success | Hops on the way there: `node` (the node that received the packet), `rssi`, `snr` (how it heard the previous node) |
| `back` | object[] | success | Hops on the way back, same fields |

`node` is an address when this node knows it. Otherwise it is `?` and the
node's short id as two hex digits, like `?3f`.

```json
{"type": "trace", "id": 9876, "target": "deki@zemun", "success": true, "timestamp": 1200,
 "forward": [{"node": "bora@beograd", "rssi": -97, "snr": 4.5}, {"node": "deki@zemun", "rssi": -118, "snr": -12.0}],
 "back": [{"node": "bora@beograd", "rssi": -116, "snr": -11.5}, {"node": "ana@beograd", "rssi": -95, "snr": 5.0}],
 "seq": 8, "boot": 3120458841}
```

#### `rangeProbe`

One probe of a range test. **Live only**: not kept in the mailbox, no `seq`,
no `boot`, no `timestamp`. Sent over BLE only while a phone is connected.

| Field | Type | When | Meaning |
|---|---|---|---|
| `target` | string | always | |
| `id` | number | always | The probe's trace id |
| `success` | bool | always | The probe was answered |
| `hops` | number | success | Hops to the target |
| `rssiThere`, `snrThere` | number | success | How the target heard the last hop |
| `rssiBack`, `snrBack` | number | success | How this node heard the last hop back |
| `sent`, `answered`, `count`, `lossPercent` | number | always | Totals so far |
| `avgRssi`, `minRssi`, `maxRssi`, `avgSnr` | number | something answered | Statistics of the answered probes |

```json
{"type": "rangeProbe", "target": "deki@zemun", "id": 9900, "success": true, "hops": 1, "rssiThere": -110, "snrThere": -6.5,
 "rssiBack": -108, "snrBack": -5.0, "sent": 3, "answered": 3, "count": 10, "lossPercent": 0,
 "avgRssi": -109, "minRssi": -112, "maxRssi": -106, "avgSnr": -5.8}
```

#### `rangeTest`

A range test ended: all probes done, stopped, or replaced by a new test.

| Field | Type | When | Meaning |
|---|---|---|---|
| `target` | string | always | |
| `stopped` | bool | always | Ended early |
| `sent`, `answered`, `count`, `lossPercent` | number | always | Totals |
| `avgRssi`, `minRssi`, `maxRssi`, `avgSnr` | number | something answered | Statistics |

No `timestamp`.

```json
{"type": "rangeTest", "target": "deki@zemun", "stopped": false, "sent": 10, "answered": 9, "count": 10, "lossPercent": 10,
 "avgRssi": -109, "minRssi": -115, "maxRssi": -104, "avgSnr": -6.1, "seq": 20, "boot": 3120458841}
```

#### `key`

| Field | Type | Meaning |
|---|---|---|
| `peer` | string | The other node's address |
| `event` | string | `learned` (a key was stored), `changed` (the node has a new key; compare the security code), `noAnswer` (no key came; the message waits) |

No `timestamp`.

```json
{"type": "key", "peer": "deki@zemun", "event": "changed", "seq": 9, "boot": 3120458841}
```

#### `adminReply`

The answer to an `admin` command.

| Field | Type | When | Meaning |
|---|---|---|---|
| `from` | string | always | The node that answered |
| `tag` | number | always | The `tag` from the `admin` answer |
| `reply` | object | the answer is JSON | The remote node's answer (section 3.6 table) |
| `text` | string | the answer is not JSON | The answer as text |

No `timestamp`.

```json
{"type": "adminReply", "from": "krov@zemun", "tag": 4211, "reply": {"c": "status", "v": "0.16.0", "up": 86400,
 "role": "backbone", "region": "EU_868", "tx": 20, "nodes": 14, "queue": 0, "duty": 4, "held": 1}, "seq": 11, "boot": 3120458841}
```

#### `probe`

"Who hears me?" answers, best first.

| Field | Type | Meaning |
|---|---|---|
| `timestamp` | number | Uptime seconds |
| `nodes` | object[] | `address`, `rssiThere`, `snrThere` (how the neighbour heard the question), `rssiHere`, `snrHere` (how this node heard the answer), `backbone` (bool) |

```json
{"type": "probe", "timestamp": 3000, "nodes": [{"address": "bora@beograd", "rssiThere": -96, "snrThere": 5.0,
 "rssiHere": -97, "snrHere": 4.5, "backbone": true}], "seq": 12, "boot": 3120458841}
```

#### `nameTaken`

Another node holds this node's name. Until the name changes, only SOS can be
sent. `status.nameTaken` has the same details.

| Field | Type | Meaning |
|---|---|---|
| `address` | string | This node's address (the taken name) |
| `holder` | string | UUID of the node that holds it |
| `heardMinutesAgo` | number | When the holder was last heard |
| `toldBy` | string | Address of the node that said so |
| `timestamp` | number | Uptime seconds |

```json
{"type": "nameTaken", "address": "ana@beograd", "holder": "1A2B3C4D5E6F7081", "heardMinutesAgo": 12, "toldBy": "bora@beograd",
 "timestamp": 400, "seq": 2, "boot": 3120458841}
```

#### `routeBack`

A node that could not be reached can be reached again. The app may offer to
resend failed messages to it.

| Field | Type | Meaning |
|---|---|---|
| `address` | string | The node |
| `hops` | number | Hops from the node that reported it on to the destination |
| `timestamp` | number | Uptime seconds |

```json
{"type": "routeBack", "address": "deki@zemun", "hops": 2, "timestamp": 5000, "seq": 14, "boot": 3120458841}
```

#### `quickSent`

A quick message left this node, from its button, the CLI `quick send`, or the
`sendQuick` command.

| Field | Type | Meaning |
|---|---|---|
| `id` | number | Message id |
| `index` | number | 0-based index of the text |
| `text` | string | The text |
| `to` | string | `""` for svet, `#channel` or an address |
| `button` | bool | True only when sent from the node's button |
| `timestamp` | number | Uptime seconds |

```json
{"type": "quickSent", "id": 556677, "index": 1, "text": "Stizem", "to": "", "button": true, "timestamp": 6000, "seq": 15, "boot": 3120458841}
```

#### `waypoint`

A waypoint was added, moved or deleted: this node's own (from `sendWaypoint`,
`deleteWaypoint` or the CLI) or one heard from the mesh.

Fields: the waypoint object (section 3.9), plus:

| Field | Type | Meaning |
|---|---|---|
| `deleted` | bool | The waypoint is gone |
| `timestamp` | number | Uptime seconds |

```json
{"type": "waypoint", "id": 12, "author": "mika@test", "lat": 45.2671, "lon": 19.8335, "name": "Kod mosta", "note": "Ponesi vodu",
 "icon": "f", "expires": 0, "to": "", "ageSec": 0, "deleted": false, "timestamp": 7000, "seq": 16, "boot": 3120458841}
```

#### `neighbours`

Another node's answer to `askNeighbours`.

| Field | Type | Meaning |
|---|---|---|
| `from` | string | The node that answered |
| `backbone` | bool | It is a backbone node |
| `neighbours` | object[] | Up to 16: `address`, `snr` (dB), `rssi` (dBm), `ageMin` |
| `timestamp` | number | Uptime seconds |

```json
{"type": "neighbours", "from": "mika@test", "backbone": false, "neighbours": [{"address": "bora@beograd", "snr": 6.5, "rssi": -92, "ageMin": 1}],
 "timestamp": 8000, "seq": 17, "boot": 3120458841}
```

---

## 5. Serial console

USB serial at 115200 baud. Type a command and press Enter. The first word is
not case-sensitive; the rest is used as typed. Answers are plain text for
people, except `api` and `EVT` lines (section 1.2). `help` prints the list.

| Command | Meaning |
|---|---|
| `help` | List the commands |
| `status` | Node, network and Bluetooth/Wi-Fi status |
| `reboot` | Restart in 3 seconds |
| `name <id> <subdomain>` | Store a new name; used after a restart |
| `role [client\|backbone]` | Show or set the role. `type mobile\|stationary` is the old form |
| `power [save\|full]` | Power saving on a client node (also `on`/`off`) |
| `region [EU_868\|US_915\|ANZ_915\|IN_865]` | Show the region, or set it for after a restart |
| `led on\|off\|toggle` | LED |
| `led heartbeat [on\|off]` | LED heartbeat |
| `led interval [ms]` | Heartbeat interval, 100-10000 ms |
| `screen next\|prev\|<0-4>` | Change screen: home, messages, quick message, neighbours, node info |
| `wifi on\|off` | Wi-Fi access point for the TCP API (section 1.3) |
| `ble on\|off` | Bluetooth on or off |
| `pin` | Show the pairing PIN and paired phones |
| `pin new\|<6 digits>` | New random PIN, or set one |
| `forget` | Remove every paired phone |
| `key` | Own key fingerprint, keys known, encryption on/off |
| `code <addr>` | Security code with a node |
| `forgetkey <addr>` | Forget a node's key |
| `encrypt [on\|off]` | Encrypt direct messages |
| `channel` | List private channels with keys (`channels` works too) |
| `channel add <name> [key]` | Join a channel, or make one with a random key |
| `channel remove <name>` | Leave a channel |
| `send <addr> <text>` | Send. `svet` or `@` for public, `#name` for a channel |
| `important <addr> <text>` | Direct message with priority 200 |
| `broadcast <text>` | Same as `send svet <text>` |
| `prio` | Show priorities |
| `prio public\|channel\|direct\|announce\|cap <n>` | Set one priority (clamped to its range) |
| `prio reset` | Default priorities |
| `filter` | Show the backbone filter |
| `filter block\|unblock <name@sub\|@sub>` | Block or unblock a sender |
| `filter public\|channels\|traces\|announces on\|off` | Keep a type here or let it pass |
| `filter clear` | Empty the filter |
| `board` | Show the bulletin board |
| `board on\|off\|sr\|en\|days <n>\|del <n>\|clear` | Change the board |
| `archive` | Show the archive and its 5 newest messages |
| `archive on\|off\|sub\|all\|sr\|en\|clear` | Change the archive |
| `archive ask <text>` | Show the answer the archive would give to `<text>` |
| `time` | Time, source, stratum, counters |
| `time set <unix>` | Set the time (UTC seconds) |
| `time tz <minutes>` | Set the local offset |
| `quick` | List quick messages |
| `quick add <text>` | Add a text |
| `quick set <n> <text>` | Change text `n` (from 1) |
| `quick del <n>` | Remove text `n` |
| `quick reset` | Built-in texts |
| `quick send <n> [addr]` | Send text `n` (to svet without an address) |
| `wp` | List waypoints (ids in hex) |
| `wp add <lat> <lon> <name>[ \| note]` | Send a waypoint to svet |
| `wp del <hex id>` | Delete an own waypoint |
| `nb` | Own neighbour list and whether questions are answered |
| `nb on\|off` | Answer other nodes' questions or not |
| `nb <addr>` | Ask a node which nodes it hears (answer printed as `NEIGHBOURS of ...`) |
| `log [n]` | Packet log: counters and the last `n` entries (default 20, at most 48) |
| `log on\|off\|clear` | Keep entries or not; empty the log |
| `log live\|quiet` | Print each new entry as `PKT ...`, or stop |
| `api <json>` | Run an API command; answer `API {json}` |
| `events on\|off` | Print events as `EVT {json}` |
| `echo on\|off` | Echo and prompt on or off |
| `trace <addr>` | Traceroute |
| `range <addr> [count] [seconds]` | Range test (default 20 probes, 30 s) |
| `range stop` | Stop the range test |
| `whohears` | "Who hears me?" (`probe` works too) |
| `routes` | List static routes (`route` works too) |
| `route add <pattern> <via>` | Add a static route |
| `route del <pattern>` | Remove one (`remove` works too) |
| `route clear` | Remove all |
| `admin` | List admins |
| `admin add\|remove <addr>` | Allow or stop an admin |
| `admin send <addr> [cmd]` | Send a remote admin command (default `status`) |
| `block [addr]` | Block a node, or list blocked nodes with no address |
| `unblock <addr>` | Unblock |
| `history` | Ask a backbone node for missed public messages |
| `mqtt` | MQTT state and settings |
| `mqtt on\|off` | Bridge on or off |
| `mqtt wifi <ssid> [password]` | Wi-Fi for the bridge |
| `mqtt server <host> [port] [user] [password]` | Broker. Words are split at spaces, so set passwords with spaces from the app |
| `mqtt prefix <p>` | Topic prefix |
| `map` | Own position and the telemetry heard from others |
| `map share on\|off` | Put the position in announces |
| `map announce` | Send an announce now |
| `scan` | Known nodes with signal |

---

## 6. Firmware update (OTA)

The image is `realmesh-ota.bin` (the application image the build makes). It is
written to the unused OTA partition. The running firmware keeps working until
the new image is complete and checked.

Steps:

1. Pair and connect (section 1.1). Ask for the largest MTU you can get.
2. Optional: `otaStatus` to read `maxSize` and the running `firmware`.
3. Send `{"command":"otaBegin","size":<bytes>,"md5":"<32 hex>"}`. Wait for
   `success: true`.
4. Write the image in order to the firmware update characteristic
   `87654322-4321-4321-4321-cba987654321`, **with response**, in chunks of at
   most MTU - 3 bytes. Write the next chunk only after the previous write is
   confirmed: the node writes each chunk to flash in the Bluetooth task before
   it confirms.
5. Optional: `otaStatus` shows progress (`received`).
6. Send `{"command":"otaEnd"}`. On success the node answers
   `{"rebooting":true}` and restarts into the new firmware about 1.5 s later.
7. Reconnect and check `status.firmware`.

The update stops (and the old firmware keeps running) when:

| Cause | `error` text |
|---|---|
| The phone disconnects | `Phone disconnected` |
| No data for 60 s | `No data for 60 seconds` |
| More bytes than `size` | `More data than announced` |
| A flash write fails | `Flash write failed: <reason>` |
| `otaAbort` | `Cancelled from the app` |
| `otaEnd` before all bytes came | `Only <n> of <m> bytes arrived` |
| The MD5 does not match | `Verification failed: <reason>` |

Notes:

- A write to the update characteristic while no update runs is ignored
  without an error. A write that fails (the cases above) is still confirmed
  at the BLE level; the failure shows only in `otaStatus.error` and in the
  `otaEnd` answer. Check `otaStatus` if in doubt.
- Writes without response are not offered by the characteristic.
- The node does not check that the image is RealMesh firmware or newer. The
  ESP32 update library checks the image header and the MD5 only.
- Nothing is lost by a failed update: settings, keys and stored data stay.

---

## 7. MQTT

A node within reach of Wi-Fi (usually a powered backbone node) can join it as
a station and connect to an MQTT broker (plain TCP, no TLS). It is set up with
`setMqtt` (section 3.11) or the CLI `mqtt` commands. It starts once the node is
operational and has its name.

Wi-Fi is retried every 30 s, the broker every 15 s. When the node's address
changes, the bridge reconnects with the new topics.

### 7.1 Topics

`<node>` is the node's address in lower case with every character outside
`a-z 0-9 _ -` turned into `_`: `ana@beograd` becomes `ana_beograd`.

| Topic | Direction | Retained | Payload |
|---|---|---|---|
| `<prefix>/<node>/status` | node publishes | yes | `online`; `offline` as the last will (QoS 1) and on a clean stop |
| `<prefix>/<node>/message` | node publishes | no | Every message received (JSON, 7.2) |
| `<prefix>/<node>/telemetry` | node publishes | yes | Soon after the first connection, then every 5 minutes while connected (JSON, 7.2) |
| `<prefix>/<node>/sent` | node publishes | no | Result of each message sent through MQTT (JSON, 7.2) |
| `<prefix>/<node>/send` | node subscribes | | `{"to":"svet\|#channel\|name@subdomain","text":"..."}` |
| `<prefix>/<node>/send/svet` | node subscribes | | Plain text, sent to the public channel |

- Client id: `realmesh-<node>`. Keep-alive 60 s. Optional user and password.
- Publishes other than the last will use QoS 0.
- Incoming payloads over 1000 bytes, empty payloads and payloads whose `to`
  or (trimmed) `text` is empty are ignored without a `sent` reply. A `send`
  payload that is not JSON is ignored too.
- Messages sent through MQTT use the node's default priority.

### 7.2 Payloads

`message`:

| Field | Type | When | Meaning |
|---|---|---|---|
| `from` | string | always | Sender |
| `to` | string | always | `svet`, `#channel`, or this node's address for a direct message |
| `text` | string | always | |
| `hops` | number | always | |
| `rssi` | number | always | dBm |
| `snr` | number | always | dB |
| `emergency` | bool | only true | SOS |

Messages replayed from history are not published (they were published when
new, if the bridge was up). Messages from blocked nodes are not published.

```json
{"from": "mika@test", "to": "svet", "text": "Ima li koga?", "hops": 2, "rssi": -104, "snr": -3.5}
```

`telemetry`:

| Field | Type | When | Meaning |
|---|---|---|---|
| `bat` | number | battery present | Percent |
| `mv` | number | battery present | Millivolts |
| `temp` | number | sensor available | Chip temperature, °C |
| `nodes` | number | always | Known nodes |
| `duty` | number | always | Percent of the hourly airtime budget used |
| `held` | number | always | Messages held for nodes out of reach |
| `role` | string | always | `client` or `backbone` |
| `up` | number | always | Uptime, seconds |
| `v` | string | always | Firmware version |

```json
{"bat": 100, "mv": 4180, "temp": 38.5, "nodes": 14, "duty": 4, "held": 0, "role": "backbone", "up": 86400, "v": "0.16.0"}
```

`sent`:

| Field | Type | When | Meaning |
|---|---|---|---|
| `to` | string | always | As asked |
| `ok` | bool | always | The message was queued |
| `error` | string | when not ok | The node's send error (`message too long (max 400 bytes)`, `unknown channel #x`, ...) |

```json
{"to": "mika@test", "ok": true}
```

### 7.3 Home Assistant discovery

On the first connection after start (or after a settings change), the node
publishes retained discovery configs. They all belong to one device:

- identifiers `["realmesh_<node>"]`, name `RealMesh <address>`, manufacturer
  `RealMesh`, model `Heltec Wireless Paper`, `sw_version` the firmware version;
- availability topic `<prefix>/<node>/status`.

| Config topic | Entity | State topic | Value |
|---|---|---|---|
| `homeassistant/sensor/realmesh_<node>_battery/config` | Battery (%) | telemetry | `bat` |
| `homeassistant/sensor/realmesh_<node>_voltage/config` | Battery voltage (V) | telemetry | `mv` / 1000 |
| `homeassistant/sensor/realmesh_<node>_temperature/config` | Chip temperature (°C, diagnostic) | telemetry | `temp` |
| `homeassistant/sensor/realmesh_<node>_nodes/config` | Known nodes | telemetry | `nodes` |
| `homeassistant/sensor/realmesh_<node>_airtime/config` | Airtime used (%) | telemetry | `duty` |
| `homeassistant/sensor/realmesh_<node>_last_message/config` | Last message | message | `from: text` (text cut to 200 characters) |
| `homeassistant/sensor/realmesh_<node>_last_rssi/config` | Last message RSSI (dBm) | message | `rssi` |
| `homeassistant/text/realmesh_<node>_send/config` | Send to svet (text, max 200) | command topic `<prefix>/<node>/send/svet` | |

Unique ids are `realmesh_<node>_<entity>`, with the entity names in the
config topics above.

---

## 8. Stability

From firmware **1.0.0** on:

- Existing command names, request fields, answer fields and event types are
  kept, with the same meaning and type.
- New commands, new fields in requests, answers and events, and new event
  types may be added in any later version.
- Clients must ignore answer and event fields they do not know.
- Clients must ignore event `type` values they do not know. They should still
  note the event's `seq` for the mailbox.
- A client must not depend on the order of fields in a JSON object, or on the
  text of `error` strings.
- A client should check `firmware` in `status`, or handle
  `Unknown command: <name>`, before it uses a command that a node may not have.
- Limits (list sizes, page sizes, lengths) are reported in answers where they
  matter (`max`, `maxLength`, `capacity`, ...). A client should read them
  rather than hard-code them.
- The radio protocol number (`protocol`) is separate from this API. It changes
  only when nodes can no longer talk to each other over the air.

---

## 9. Appendix: values and limits

### 9.1 Node state (`status.state`)

| Value | Meaning |
|---|---|
| 0 | Starting |
| 1 | Name conflict |
| 2 | Discovering the network |
| 3 | Operational |
| 4 | Error |

### 9.2 Packet types (`packetLog` `type`)

| Code | Name | | Code | Name |
|---|---|---|---|---|
| 1 | `DATA` | | 9 | `TRACE` |
| 2 | `CTRL` | | 10 | `TREP` |
| 3 | `BEAT` | | 11 | `KREQ` |
| 4 | `ACK` | | 12 | `KREP` |
| 5 | `NACK` | | 13 | `HIST` |
| 6 | `RREQ` | | 14 | `PROBE` |
| 7 | `RREP` | | 15 | `PREP` |
| 8 | `NAME` | | 16 | `ROUTE` |

Any other code is shown as `T` and two hex digits, for example `T00`.

### 9.3 Priorities

| Value | Use |
|---|---|
| 255 | SOS only |
| 200-254 | Important direct messages (`important`, `priority`) |
| 128 | Direct messages (default) |
| 64 | Public and channel messages (default) |
| 32 | Announces and system traffic (default) |

### 9.4 Regions and radio profiles

| Region | MHz | Max dBm | Duty % |
|---|---|---|---|
| `EU_868` | 869.525 | 22 | 9 |
| `US_915` | 906.875 | 22 | 25 |
| `ANZ_915` | 919.875 | 22 | 25 |
| `IN_865` | 866.375 | 22 | 25 |

Planned for 1.0.1: a `dutyOverride` setting (bool, on by default) that turns
the duty limit off in every region. While it is on, `duty` and
`dutyCycleUsed` read 0. The EU band allows at most 10% transmit time, so
with the override on the node's owner is responsible for local rules.

| Profile | Spreading factor | Bandwidth |
|---|---|---|
| `long` | 12 | 125 kHz |
| `medium` | 10 | 125 kHz |
| `fast` | 9 | 125 kHz |

Every node in a network needs the same region and profile.

### 9.5 Limits

| Item | Limit |
|---|---|
| BLE request queue | 16 requests |
| Mailbox | 32 events |
| Message text | 400 bytes, up to 4 radio packets (less for long addresses and encryption) |
| `nodes`, `map` page | 4 |
| `board`, `archive` page | 3 |
| Private channels | 8; name 2-16 characters; key 22 base64 characters |
| Admins | 8 |
| Blocked nodes | 16 |
| Backbone filter senders | 16 |
| Static routes | 8 |
| Board | 40 posts of 200 bytes; topic 16 bytes |
| Archive search window | 512 newest matches |
| Waypoints | 32 kept, 8 per author; name 30 bytes, note 100 bytes |
| Quick messages | 8 texts of 60 bytes |
| Packet log | 48 entries; 20 per read |
| Telemetry kept | 32 nodes |
| Traces waiting | 4 |
| Range test | 1-100 probes, 10-600 s apart |
| Remote admin command | 120 characters |
| PIN | 100000-999999 |
| Transmit power | 2-22 dBm |
| Time | 2026-01-01 to 2100-01-01; offset -840 to 840 minutes |
| Serial line | 2048 bytes |
| MQTT incoming payload | 1000 bytes |
