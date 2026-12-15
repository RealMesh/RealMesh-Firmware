# RealMesh Firmware

Firmware **1.0.0**, radio protocol **4** (frozen). ESP32-S3 firmware for
RealMesh mesh nodes with a LoRa radio and an e-ink display. Buttons: USR
press = next screen, hold 3 s = SOS to everyone.

| Document | What it holds |
|---|---|
| [CHANGELOG.md](CHANGELOG.md) | What changed in each version |
| [PROTOCOL.md](PROTOCOL.md) | The radio protocol byte by byte, with test vectors |
| [API.md](API.md) | Every BLE command and event, the serial console, OTA and MQTT |
| [HARDWARE_TEST.md](HARDWARE_TEST.md) | Testing two nodes over USB (in Serbian) |
| [CLAUDE.md](CLAUDE.md) | How to work on this code: build, tests, rules, releases |
| [DESIGN.md](DESIGN.md) | The original idea (in Serbian) |
| [ROADMAP.md](ROADMAP.md) | What was built, and what comes after 1.0.0 (in Serbian) |

The phone app is [RealMesh-Mobile](https://github.com/RealMesh/RealMesh-Mobile).

**Status:** every planned feature is built and passes the host tests and the
CI build, but nothing has run on real hardware yet. The next step is the
two-node test in HARDWARE_TEST.md. Releases after 1.0.0 are patch versions
only (1.0.1, 1.0.2, ...); see [Versions and releases](#versions-and-releases).

## Hardware Support

- **Primary**: Heltec Wireless Paper (ESP32-S3 + SX1262 + 2.13" e-ink)
- **Radio**: SX1262 LoRa @ 869.525 MHz (EU)
- **Display**: GxEPD2_213_FC1 (250x122px e-ink)
- **Platform**: ESP32-S3 with Arduino framework

## Features

### 📡 LoRa Mesh Networking
- **Frequency**: 869.525 MHz (EU 869.4-869.65 MHz sub-band: 10% duty cycle, up to 500 mW ERP)
- **Airtime budget**: at most 9% of any hour; every packet's airtime is calculated before sending.
  Planned for 1.0.1: an override of this budget, on by default in every build, web flasher included (see ROADMAP.md). The EU band
  allows at most 10% transmit time, so with the override on each node's owner is responsible
  for staying within local rules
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
- Protocol 4 (frozen since 1.0.0): 18-byte header, CRC-16 over the whole
  packet, numeric priorities 0-255, messages up to 400 bytes sent in up to
  4 parts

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
  `key`, `code`, `encrypt`, `trace`, `range`, `reboot` and many more; `help`
  lists them all, and API.md section 5 describes them
- `api {json}` runs any BLE command over USB; `events on` prints BLE events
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

The first install on a board has to be over USB (from here, or from the web
flasher below). After that, the app can update the firmware over Bluetooth.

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

The app talks to the node over one BLE characteristic with JSON commands,
answers and events. [API.md](API.md) is the full reference: transport and
framing, every command with its fields and answers, every event, OTA, MQTT,
and what stays stable from 1.0.0 on.

- Service UUID: `12345678-1234-1234-1234-123456789abc`
- Characteristic: `87654321-4321-4321-4321-cba987654321` (commands, answers, events)
- Firmware update characteristic: `87654322-4321-4321-4321-cba987654321`
- Device name: `RealMesh-XXXX` (last 4 MAC characters)

```json
{"command": "status"}
{"command": "send", "address": "node1@mesh", "message": "Hello!"}
```

## Installing from the browser

The **Web flasher** workflow (run it from the Actions tab, or push a `v*`
tag) builds the firmware and publishes the install page at
https://realmesh.github.io/RealMesh-Firmware/, using ESP Web Tools. The page keeps the node's name and settings unless you
choose to erase. It walks a newcomer through five steps: a browser check,
picking the device and role, installing, a first setup over USB (name, place,
role, pairing PIN, plus a console) and pairing the phone. The app link points
to the RealMesh-Mobile Releases page, filled by that repository's
**Release APK** workflow. Every build also leaves `realmesh-full.bin` (whole flash
from 0x0, this erases settings) and `realmesh-ota.bin` (for updates from
the app) as an artifact.

## Project Structure

```
src/                 main.cpp (setup, loop, serial console, buttons) and the
                     larger modules: radio, router, node identity, packet,
                     display, BLE API, admin, battery, channels, crypto, keys,
                     MQTT, OTA, settings
include/             RealMeshConfig.h (every constant, RM_FIRMWARE_VERSION),
                     RealMeshTypes.h, and one header per module; small modules
                     (queue, airtime, archive, BBS, waypoints, packet log, ...)
                     live in their header only
host-tests/          g++ tests with stubs for Arduino; test_vNN.h per version,
                     test_stress.h (simulated air), test_v100.h (wire vectors)
tools/               hw_test.py (two real nodes over USB), fake_mesh.py
                     (simulated nodes), test_hw_test.py (tests of the kit)
web-flasher/         install page published to GitHub Pages
.github/workflows/   build.yml (host tests + firmware build), web-flasher.yml
```

PROTOCOL.md ends with a table of where each part of the protocol lives in
the code.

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

## Versions and releases

- After 1.0.0, every release is a patch version: 1.0.1, 1.0.2 and so on,
  for fixes and new features alike.
- Protocol 4 stays as it is. A release may add new ESC kinds or new message
  types that older nodes can drop; anything else needs protocol 5 and breaks
  compatibility, so avoid it (PROTOCOL.md, section 13).
- The API keeps every existing command, field and event; new ones may be
  added (API.md, section 8).
- The steps to make a release are in [CLAUDE.md](CLAUDE.md#making-a-release).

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

It needs only `g++` (or set `CXX`) and the OpenSSL headers. Arduino and
ArduinoJson are replaced by small stubs in `host-tests/stubs/`.
`RM_V100_ONLY=1` (and the same for other versions) runs one group.

The hardware test kit has its own tests against simulated nodes, no device
needed:

```bash
python3 tools/test_hw_test.py
python3 tools/hw_test.py --fake --slow
```

## Troubleshooting

### Display not updating
- Check if `needsUpdate` flag is being set on content changes
- A short press of USR should change the screen (watch serial logs)
- Display refresh takes ~3.7s (e-ink is slow)

### Can't connect via BLE
- Check device name in serial output: `RealMesh-XXXX`
- Verify Bluetooth permissions on mobile device
- Try scanning with nRF Connect app first

### No LoRa communication
- Verify antenna is connected (critical!)
- Check that all nodes run 0.8.0 or later (protocol 4); 1.0.x is best.
  Older protocols can't talk to it
- Check that all nodes use the same region and radio profile (`status`)
- Monitor RSSI: should be > -120 dBm when receiving
- Use `scan` command to check for nearby nodes

### Node name not changing
- Must reboot after `name` command
- Check serial logs for "Pending name change detected"
- Identity stored in NVS partition