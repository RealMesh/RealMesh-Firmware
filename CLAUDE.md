# CLAUDE.md: working on RealMesh firmware

Notes for Claude Code (and anyone else) picking up this repository.
The owner writes in Serbian Cyrillic; answer in Serbian Cyrillic.

## Where things stand

- Firmware **1.0.0**, radio protocol **4** (frozen). Every planned feature is
  built, the host tests pass and CI builds the firmware, but **nothing has
  run on real hardware yet**. The first job is the two-node test in
  [HARDWARE_TEST.md](HARDWARE_TEST.md).
- From now on every release is a **patch version**: 1.0.1, 1.0.2 and so on,
  for fixes and new features alike.
- Work is committed straight to `main` (no pull requests; the owner asked for
  this). Keep commits small and say in the message what changes for a user.
- The phone app is in [RealMesh-Mobile](https://github.com/RealMesh/RealMesh-Mobile);
  a new BLE command usually needs a change there too.

## Documents

| File | Use it for |
|---|---|
| [PROTOCOL.md](PROTOCOL.md) | Wire format, routing, encryption, test vectors. Section 12.1 lists known quirks, section 13 the freeze, the last table maps the protocol to the code |
| [API.md](API.md) | BLE commands and events, serial console (section 5), OTA, MQTT, stability rules (section 8) |
| [HARDWARE_TEST.md](HARDWARE_TEST.md) | Flashing two nodes over USB and running `tools/hw_test.py` (Serbian) |
| [CHANGELOG.md](CHANGELOG.md) | One section per release, newest first |
| [ROADMAP.md](ROADMAP.md) | What was built, what's next, candidate items for 1.0.x (Serbian) |
| [DESIGN.md](DESIGN.md) | The original idea (Serbian). Where it differs from PROTOCOL.md, PROTOCOL.md wins |

## Hardware

Heltec Wireless Paper: ESP32-S3, SX1262 LoRa, 2.13" e-ink (GxEPD2_213_FC1),
USR button. Default radio: EU_868 region, 869.525 MHz, SF12, 125 kHz, 20 dBm.
PlatformIO env `heltec_wireless_paper` is the one that is built and
supported; `heltec_wifi_lora_32_V3` is an old env that CI does not build.

## Commands

```bash
# Firmware (needs PlatformIO: pip install platformio)
pio run -e heltec_wireless_paper                       # build
pio run -e heltec_wireless_paper -t upload --upload-port PORT
pio device monitor -b 115200 -p PORT                   # console; "help" lists commands

# Host tests: g++ and the OpenSSL headers (libssl-dev), no hardware
./host-tests/run.sh                                    # about 9700 checks
RM_V100_ONLY=1 ./host-tests/run.sh                     # one group (V07..V16, V100, STRESS)

# Hardware test kit
python3 tools/test_hw_test.py                          # kit against simulated nodes (~2 min)
python3 tools/hw_test.py --fake --slow                 # whole run against fake nodes
python3 tools/hw_test.py --a PORT_A --b PORT_B         # two real nodes (pip install pyserial)
python3 tools/hw_test.py --a PORT_A --b PORT_B --only direct,packetlog
```

The console accepts `api {json}` (any BLE command; answers on one line as
`API {...}`), `events on` (BLE events printed as `EVT {...}`) and `echo off`.
That is how `hw_test.py` drives the nodes, and it is the easiest way to try a
command by hand.

CI (`.github/workflows/build.yml`) runs the host tests, `test_hw_test.py`
and the firmware build on every push that changes more than Markdown. Check
it with:

```bash
gh api "repos/RealMesh/RealMesh-Firmware/actions/runs?per_page=4" \
  --jq '.workflow_runs[]|[.head_sha[:7],.name,.status,.conclusion]|@tsv'
```

`web-flasher.yml` publishes the install page to
https://realmesh.github.io/RealMesh-Firmware/; it runs by hand or on a `v*`
tag.

## Code map

- `src/main.cpp`: setup, loop, buttons, the serial console (`processCommand`).
- `src/RealMeshRouter.cpp` + `include/RealMeshRouter.h`: everything on air
  (relaying, routes, ACKs, retries, segments, priorities, store and forward).
- `src/RealMeshPacket.cpp`: serialize and parse packets, CRC.
- `src/RealMeshMobileAPI.cpp`: every BLE/`api` command (`if (command == "...")`)
  and every event.
- `src/RealMeshRadio.cpp`: SX1262, CAD, airtime.
- `include/RealMeshConfig.h`: all constants, including `RM_FIRMWARE_VERSION`.
- Smaller features live in a header only (`RealMeshBbs.h`, `RealMeshArchive.h`,
  `RealMeshWaypoints.h`, `RealMeshPacketLog.h`, ...), so host tests can include
  them. Settings that survive a restart go to NVS (`RealMeshSettings`) or
  LittleFS (board, archive, held messages).
- `host-tests/`: `test_main.cpp` plus one `test_vNN.h` per version and
  `test_stress.h` (meshes on simulated air). `test_v100.h` pins the wire bytes
  to PROTOCOL.md appendix A.
- `tools/fake_mesh.py` mirrors the firmware's console and API for the kit's
  own tests. When a command changes in the firmware, change it there too.

## Rules

- **Protocol 4 is frozen.** Allowed: new ESC kinds, new message types that old
  nodes can safely drop. Not allowed: changing any existing layout or the
  meaning of an existing value. If `host-tests/test_v100.h` fails, the wire
  format changed; that is a breaking change, not a test to update.
- **The API is stable.** Keep every command, field and event; add new ones.
  Document every change in API.md, and note the version that added it
  ("Since 1.0.1").
- Every new feature or fix gets host tests first (a failing check that shows
  the problem), and, if it can be checked on a device, a test in
  `tools/hw_test.py` with a matching fake in `tools/fake_mesh.py`, a case in
  `tools/test_hw_test.py` and a row in HARDWARE_TEST.md.
- Respect the air: nothing periodic and chatty, no heartbeats. Today a node
  holds packets back once it has used 9% of the last hour in EU_868 (25% in
  other regions); 1.0.1 adds an override of that budget, on by default (see
  below).
- On real hardware: never change the region, power or radio profile unless
  the owner asks (both nodes must match, and the region sets the legal
  frequency), and don't send `sos` unless asked.
- Don't run the RealMesh-Mobile **Release APK** workflow unless the owner asks.

## Next: 1.0.1, duty-cycle override on by default

The owner wants the next release to let a node ignore the hourly airtime
budget, and to have that override **on by default**. Plan (details in
ROADMAP.md, "После 1.0.0"):

- New setting `dutyOverride` (bool), saved in NVS. A missing key means
  **on**, so new installs and nodes updated from 1.0.0 both get it on.
  It is on in **every build, the public web flasher included**; the owner
  decided this on Dec 15, 2026. Don't add a build with a different default.
- On: the router does not compute the hourly budget and never holds a packet
  for it. The priority queue, CAD and per-packet airtime used by timers
  (relay slots, ACK timeouts) stay as they are.
- Off: today's behaviour (9% in EU_868, 25% elsewhere).
- All regions. `status`, `settings` and `stats` report `dutyOverride`;
  `duty` and `dutyCycleUsed` read 0 while it is on.
- Console `duty override on|off`; BLE `setSettings` field `dutyOverride`;
  a switch in the app's node settings and in the web flasher's first setup,
  each with the warning below.
- Tests: host tests that check the budget set the override off explicitly;
  new checks that nothing is held with it on and that the default is on;
  a `hw_test.py` test with its fake, a `test_hw_test.py` case and a row in
  HARDWARE_TEST.md. Document the field in API.md ("Since 1.0.1") and the
  rule in PROTOCOL.md 2.5 (a local transmit rule, not the wire format, so
  protocol 4 is unchanged).

Warning to show in the docs, the app and the web flasher: in the EU the
869.4-869.65 MHz band (ERC/REC 70-03) allows at most 10% transmit time.
With the override on by default, the owner of each node is responsible for
staying within local rules.

## Making a release

For 1.0.x (example: 1.0.1):

1. `include/RealMeshConfig.h`: `RM_FIRMWARE_VERSION "1.0.1"`.
2. `tools/fake_mesh.py` (`firmware=` default and the docstring) and
   `tools/test_hw_test.py` (`faults.pop("firmware", ...)`): the same version.
3. HARDWARE_TEST.md: the expected `"firmware"` value, if it is named.
4. CHANGELOG.md: move "Unreleased" into a `## 1.0.1` section; say whether
   anything changes on air.
5. README.md: the version in the first line.
6. `./host-tests/run.sh` and `python3 tools/test_hw_test.py` pass; push to
   `main`; wait for the Build workflow to go green.
7. If the app changes with it, bump `version:` in RealMesh-Mobile's
   `pubspec.yaml` (for example `1.0.1+6`; the number after `+` always goes up).
8. Optional: tag `v1.0.1` to publish the web flasher.

## Known open items

- Known quirks in PROTOCOL.md 12.1 (name-conflict notice routing, the name
  contest comparing uptime, case-sensitive subdomain match). They are
  documented, not fixed; fixing them is allowed in 1.0.x as long as the wire
  format stays the same.
- Ideas from DESIGN.md not built yet: automatic subdomain assignment, channel
  remapping on backbone nodes, frequency bridges with two radios, backup
  routes and load balancing.
- The web flasher is live at https://realmesh.github.io/RealMesh-Firmware/
  (published Dec 15, 2026, firmware 1.0.0). Run `web-flasher.yml` again or
  push a `v*` tag after each release so it offers the new version.
