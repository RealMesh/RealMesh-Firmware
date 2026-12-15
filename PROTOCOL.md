# RealMesh over-the-air protocol, version 4

This document specifies the RealMesh radio protocol, version 4, as the
firmware implements it. It is the frozen reference for firmware 1.0.0.
It is meant to be enough to write a compatible node without reading the
firmware.

Since 1.0.0 the wire format is frozen (section 13). The byte layouts and
test vectors in appendix A are checked by the firmware's own host tests
(`host-tests/test_v100.h`), so the code cannot drift from them unnoticed.
Where the text and the code still differ on behaviour, report it: one of
them has a bug, and the fix must not change bytes on air. Where the code
does not decide a point, this document says "not specified by the code".

## 1. Scope and conventions

- "Node" means any device that runs the protocol.
- "Backbone" means a node with role STATIONARY (2). "Client" means a node
  with role MOBILE (1). Section 11 says how a node learns the role of
  another.
- "Neighbour" means a node heard directly, with hop count 0.
- All multi-byte integers on the air are little-endian, unless a section
  says otherwise.
- `u8`, `u16`, `u32` are unsigned. `i8`, `i16`, `i32` are two's-complement
  signed.
- Offsets count from 0.
- Strings are bytes with no terminator. The firmware writes ASCII and
  UTF-8 and does not check the encoding on receive.
- `ESC` is the byte 0x1B.
- Times called "random 0..N" are uniform random integers in that range,
  as the firmware draws them. The exact random source is not part of the
  protocol.
- Timers in this document (retry delays, hold times and so on) describe
  what the reference firmware does. They are behaviour, not wire format. A
  compatible node should keep them close, because other nodes plan around
  them, but a different timer does not break parsing.

What this document does not cover: the phone app API (BLE/USB), MQTT,
the CLI, the display, and the stored settings format.

## 2. Radio layer

### 2.1 Modulation

| Parameter | Value |
|---|---|
| Modulation | LoRa, explicit header |
| Bandwidth | 125 kHz |
| Coding rate | 4/5 |
| Preamble | 8 symbols |
| Sync word | 0x12 (RadioLib value; on SX126x this is the "private" sync word, registers 0x0740/0x0741 = 0x14, 0x24) |
| LoRa payload CRC | on |
| IQ | normal (not inverted) |
| Low data rate optimisation | not set by the firmware; RadioLib turns it on when the symbol time is 16 ms or more (SF11 and SF12 at 125 kHz) |
| Maximum LoRa payload | 255 bytes |
| Default TX power | 20 dBm; the maximum the firmware allows is 22 dBm |

All nodes in one mesh must use the same region and the same radio profile.
There is no negotiation and no way to tell the profile from a packet.

### 2.2 Radio profiles

| Value | Name | Spreading factor |
|---|---|---|
| 0 | LONG (default) | SF12 |
| 1 | MEDIUM | SF10 |
| 2 | FAST | SF9 |

### 2.3 Regions

| Value | Region | Frequency | Duty cycle limit |
|---|---|---|---|
| 0 | EU_868 (default) | 869.525 MHz | 9% per rolling hour (the code treats this as a legal limit, kept with a margin) |
| 1 | US_915 | 906.875 MHz | 25% per rolling hour (fair share, not a legal limit) |
| 2 | ANZ_915 | 919.875 MHz | 25% per rolling hour (fair share) |
| 3 | IN_865 | 866.375 MHz | 25% per rolling hour (fair share) |

One frequency per region. There is no channel hopping.

### 2.4 Airtime

Airtime is computed with the Semtech formula (AN1200.13) for the values in
2.1, with low data rate optimisation counted when the symbol time is 16 ms
or more. The firmware uses airtime for duty cycle accounting and for many
timers below. "airtime(n)" in this document means the airtime of an
n-byte packet at the current profile.

### 2.5 Transmit rules

- Duty cycle: the node keeps 60 one-minute buckets of its own airtime. A
  packet whose airtime would take the last hour over the limit stays in the
  queue until it fits. Received airtime is not counted.
  Planned for 1.0.1: a node setting `dutyOverride`, on by default, turns
  this rule off. It is a local transmit rule, not part of the wire format,
  so protocol 4 does not change. The EU 869.4-869.65 MHz band allows at most
  10% transmit time; with the override on, the node's owner is responsible
  for staying within local rules.
- Listen before talk: before each transmission the node runs channel
  activity detection (CAD). If the channel is busy it waits
  700 ms × attempt + random 0..499 ms and tries again. After 5 attempts the
  packet is dropped.
- The transmit queue has five lanes, served in this order:
  1. EMERGENCY: any packet with priority 255.
  2. DIRECT: own DATA packets with priority ≥ 128.
  3. CONTROL: all non-DATA packets (announces, ACKs, route and key
     packets and so on).
  4. PUBLIC: own DATA packets with priority < 128.
  5. RELAY: DATA packets being relayed for others.

  Inside a lane, a higher priority goes first, then the older entry.
  Entries older than 10 minutes are dropped, except in the EMERGENCY lane.
  This order is local behaviour. It is described because it explains the
  delays other nodes will see.

## 3. Packet format

A packet is one LoRa payload of 18 to 255 bytes:

```
+----------------+----------------+---------------------+---------+-------+
| fixed header   | source address | destination address | payload | CRC   |
| 16 bytes       | variable       | variable            | 0..237  | 2     |
+----------------+----------------+---------------------+---------+-------+
```

"The 18-byte header" in the code (`RM_HEADER_SIZE`) is the 16 fixed header
bytes plus the 2 CRC bytes.

### 3.1 Fixed header

| Offset | Size | Field | Type | Values |
|---|---|---|---|---|
| 0 | 1 | version | u8 | must be 4 |
| 1 | 4 | messageId | u32 LE | 1..0xFFFFFFFF; 0 is never sent |
| 5 | 2 | sequence | u16 LE | 0..65535, wraps |
| 7 | 1 | type | u8 | see section 5 |
| 8 | 1 | priority | u8 | 0..255, see 4.4 |
| 9 | 1 | flags | u8 | bit field, see 4.5 |
| 10 | 1 | hops | u8 | high nibble: hopCount (0..15); low nibble: maxHops (0..15) |
| 11 | 1 | payloadLength | u8 | 0..237 |
| 12 | 1 | nextHop | u8 | short ID of the next relay, 0 = none |
| 13 | 3 | pathHistory | 3 × u8 | short IDs of the last transmitters, newest first, 0 = empty |

The sender clamps hopCount and maxHops to 15 when it writes byte 10. The
firmware never sets maxHops above 10.

### 3.2 Addresses

Right after the fixed header, at offset 16, come the two addresses.

Source address:

| Size | Field |
|---|---|
| 1 | length of node name, n (0..255) |
| n | node name |
| 1 | length of subdomain, s (0..255) |
| s | subdomain |
| 8 | source UUID |

Destination address:

| Size | Field |
|---|---|
| 1 | length of node name, n (0..255) |
| n | node name |
| 1 | length of subdomain, s (0..255) |
| s | subdomain |

The destination has no UUID.

The written form of an address is `name@subdomain`. The firmware creates
names and subdomains of 3 to 20 characters from `[A-Za-z0-9_-]`. A
receiver accepts any lengths and any bytes that fit in the packet.

Destination forms:

| Node name | Subdomain | Meaning |
|---|---|---|
| set | set | unicast to that node |
| empty | empty | broadcast to the whole mesh ("svet", the public channel) |
| empty | set | broadcast to one subdomain |

A receiver treats a subdomain broadcast as addressed to it when the
subdomain equals its own (byte comparison, case-sensitive). The firmware
never sends a subdomain broadcast. A packet with an empty node name is a
broadcast for all routing purposes.

### 3.3 Payload

`payloadLength` bytes. Its meaning depends on the type and flags (sections
5 to 10).

The largest payload for a given pair of addresses is
`min(255 − 18 − address bytes, 237)`, where address bytes =
`1 + n_src + 1 + s_src + 8 + 1 + n_dst + 1 + s_dst`.

### 3.4 CRC

The last 2 bytes are a CRC-16/CCITT-FALSE over every byte before them,
stored low byte first.

| Parameter | Value |
|---|---|
| Polynomial | 0x1021 |
| Initial value | 0xFFFF |
| Input and output reflected | no |
| Final XOR | none |
| Check value of "123456789" | 0x29B1 |

The CRC covers hopCount, nextHop and pathHistory, so every relay computes
it again after it changes them.

### 3.5 Receive checks

A receiver drops the packet, silently, if any of these fail:

1. The packet is at least 18 bytes long.
2. The CRC matches.
3. `payloadLength` ≤ 237.
4. The two addresses parse inside the packet.
5. The bytes left after the destination address, not counting the CRC,
   are exactly `payloadLength`. Trailing bytes are not allowed.
6. `version` = 4. Any other value is dropped, including 3 and 5.

The smallest packet that can pass is 30 bytes (empty names, empty payload).
The code's own first length check is 18, which is harmless.

## 4. Header field rules

### 4.1 Short ID

A node's short ID is byte 0 of its UUID. The value 0 means "no node" in
`nextHop` and `pathHistory`. Short IDs are not unique. They are only
compared between nodes in radio range of each other, and a collision
makes a relay think it already relayed a packet, or two relays accept the
same `nextHop`.

The UUID is 8 random bytes made once and kept in flash. Byte 0 is never 0
(since 1.0.0).

### 4.2 messageId

- Chosen by the original sender. Relays never change it.
- Unique per source UUID. It does not need to be unique across sources.
- Never 0.
- The firmware mixes (with a murmur3 finaliser) a seed drawn at boot,
  the 8 UUID bytes, the seconds since boot and the sequence number. Any
  method that does not repeat soon for one source is compatible.
- A retry of a message keeps the same messageId.
- Each part of a long message (section 7) has its own messageId.

### 4.3 sequence

A 16-bit counter of the sending node, one value per packet sent, wrapping.
At boot it starts from the top 16 bits of the boot seed.

- A retry uses a new sequence value with the same messageId.
- Relays never change it.
- Together with messageId it identifies one transmission for duplicate
  detection (section 6.2). This is how a retry gets through relays that
  already carried the first try.
- A store-and-forward copy (6.9) uses `sequence + 0x40 + attempt`.

### 4.4 priority

Higher means more urgent.

| Value | Name | Used for |
|---|---|---|
| 32 | CONTROL | announces, probes, ROUTE_ANNOUNCE |
| 64 | PUBLIC | public messages, channel messages, history requests |
| 128 | DIRECT | direct messages (default), ACKs, key packets, route requests and replies, traces |
| 200 | IMPORTANT | direct messages marked important |
| 254 | USER_MAX | highest a user may choose |
| 255 | EMERGENCY | SOS only |

Rules:

- Priority 255 means SOS. Any DATA packet with priority 255 is an
  emergency message, and receivers treat it so (no backbone cap, no client
  relay skipping, never dropped from the queue for age).
- The owner may change the defaults: public, channel and announce priority
  in 1..199; direct priority in 64..199; a direct message's own priority is
  clamped to 64..254.
- Relays keep the priority except for the backbone cap (6.6).

In protocol 3 the priority byte had the inverted meaning (0 = emergency,
lower value first). This is why protocols 3 and 4 do not interoperate,
even though the rest of the header is the same.

### 4.5 flags

| Bit | Name | Meaning |
|---|---|---|
| 0x01 | DIRECT | relay only if your short ID equals `nextHop` |
| 0x02 | RETRY | this is a repeat of a message already sent |
| 0x04 | FLOOD | any node may relay |
| 0x08 | INTERMEDIARY_ASSIST | defined, never set, never read; send 0 |
| 0x10 | ENCRYPTED | payload is end-to-end encrypted (8.1) |
| 0x20 | SEGMENT | payload starts with a segment header (section 7) |
| 0x40 | CHANNEL | payload is a private channel message (8.2) |
| 0x80 | HISTORY | this is a replay from a backbone's history (6.10) |

- A packet with neither DIRECT nor FLOOD is not relayed by anyone.
- The firmware never sets DIRECT and FLOOD together. A relay rewrites
  them (6.5).
- ENCRYPTED and CHANNEL are not set together.

### 4.6 hopCount and maxHops

- The sender sets hopCount = 0.
- Each relay adds 1 to hopCount in the copy it sends.
- A node does not relay a packet when `hopCount + 1 ≥ maxHops`.
  So maxHops = 1 means "neighbours only", and a packet with maxHops = m
  is transmitted at most m times along one path.
- A receiver reads "hops from the source" as `hopCount + 1`.
- Default maxHops is 10.

### 4.7 pathHistory

- The sender zeroes it and writes its own short ID at [0].
- Each relay shifts it right by one ([1]→[2], [0]→[1]) and writes its own
  short ID at [0].
- So [0] is always the short ID of the node that transmitted the packet
  last.
- A node never relays a packet whose pathHistory already holds its own
  short ID.
- Exception: in a HISTORY replay (6.10) pathHistory holds the age of the
  message instead.

### 4.8 nextHop

The short ID of the node that should relay a DIRECT packet next. 0 when the
packet is FLOOD. On a packet addressed to a neighbour (for example an ACK
to the node that just sent us data) it is the destination's own short ID.

## 5. Message types

| Value | Name | Sent by 1.0.0 | Section |
|---|---|---|---|
| 0x01 | DATA | yes | 5.1 |
| 0x02 | CONTROL | no; reserved | 5.2 |
| 0x03 | HEARTBEAT (announce) | yes | 5.3, 10 |
| 0x04 | ACK | yes | 5.4 |
| 0x05 | NACK | reserved; ignored | 5.5 |
| 0x06 | ROUTE_REQUEST | yes | 5.6 |
| 0x07 | ROUTE_REPLY | yes | 5.7 |
| 0x08 | NAME_CONFLICT | yes | 5.8 |
| 0x09 | TRACE | yes | 5.9 |
| 0x0A | TRACE_REPLY | yes | 5.9 |
| 0x0B | KEY_REQUEST | yes | 5.10 |
| 0x0C | KEY_REPLY | yes | 5.10 |
| 0x0D | HISTORY_REQUEST | yes | 5.11 |
| 0x0E | PROBE | yes | 5.12 |
| 0x0F | PROBE_REPLY | yes | 5.12 |
| 0x10 | ROUTE_ANNOUNCE | yes | 5.13 |

Values 0x00 and 0x11..0xFF are unassigned.

For each type the table gives the addressing and header values the
firmware uses. "Unicast" means the destination is one node. "Broadcast"
means the empty/empty destination.

### 5.1 DATA (0x01)

Carries a text message.

| Kind | Destination | Flags at origin | maxHops | Priority |
|---|---|---|---|---|
| Direct message | unicast | DIRECT or FLOOD (6.5), optional ENCRYPTED, SEGMENT | 10 | 128 default, 64..254 |
| Public ("svet") | broadcast | FLOOD, optional SEGMENT | 10 | 64 default |
| Channel | broadcast | FLOOD, CHANNEL, optional SEGMENT | 10 | 64 default |
| SOS | broadcast | FLOOD | 10 | 255 |

Payload, when not encrypted and not a channel: the text bytes, optionally
preceded by a segment header (section 7). When ENCRYPTED or CHANNEL is
set, the payload is the sealed form (section 8) and the segment header,
if any, is inside the plaintext.

There is no terminator and no length prefix. A text that starts with ESC
is a machine-readable message (section 9), never shown as chat.

Receiver behaviour:

- A unicast DATA addressed to us is answered with an ACK (5.4) on every
  copy that passes the duplicate check (6.2), so every retry gets its own
  ACK. It is delivered to the user once per (source UUID, messageId). Exception: an ENCRYPTED message we cannot
  decrypt gets no ACK (8.1).
- A broadcast DATA is never ACKed. It is delivered once and relayed.
- SOS is sent once and then repeated 2 times, 30 s apart, with the same
  messageId and a new sequence each time. It is always one packet; the
  sender refuses a text that does not fit.

### 5.2 CONTROL (0x02)

Defined and never sent. A 1.0.0 node that receives it addressed to itself
or as a broadcast drops it without relaying. A unicast CONTROL for someone
else is relayed like any packet. Reserved; do not reuse.

### 5.3 HEARTBEAT, the announce (0x03)

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| broadcast | FLOOD | 2 | 32 (announce priority) |

Payload:

| Offset | Size | Field | Values |
|---|---|---|---|
| 0 | 1 | role | 1 = client (MOBILE), 2 = backbone (STATIONARY) |
| 1 | 1 | protocol version | 4; written, never read by receivers |
| 2 | 0..21 | telemetry | section 10.2; may be absent |

A payload shorter than 1 byte is read as role 1. Role values 0 (OFFLINE)
and 3 (CONFLICT) are defined in the code and never sent. A receiver treats
only role 2 as backbone; what other values mean is not specified by the
code.

### 5.4 ACK (0x04)

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, to the source of the acked DATA | DIRECT or FLOOD (6.5) | 10 | 128 |

Payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | messageId of the acked DATA packet, u32 LE |

A receiver reads the first 4 bytes and ignores the rest. A payload shorter
than 4 bytes is ignored.

The ACK is queued with a random delay of 0..499 ms. Its own messageId is
new. The firmware writes the acked ID with `memcpy` from a native `u32`;
on the ESP32 that is little-endian, and little-endian is the protocol.

### 5.5 NACK (0x05)

Reserved. No firmware sends it. Since 1.0.0 a receiver ignores it (it is
not relayed and does not mark anything delivered). Firmware 0.8.0 to
0.16.0 handled a NACK like an ACK, so a future protocol must not give 0x05
another meaning.

### 5.6 ROUTE_REQUEST (0x06)

Asks "how do I reach this node?".

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the node being looked for | FLOOD | 10 | 128 |

Payload: empty (length 0).

Handling:

- The destination answers with a ROUTE_REPLY (5.7) with hops = 0.
  It answers each request messageId once.
- A backbone that is not the destination answers for it, with a
  ROUTE_REPLY carrying the number of hops from itself to the destination,
  when all of these hold:
  - its route to the destination was confirmed by a packet heard within
    the last 15 minutes;
  - that route's next hop is neither the asker nor the node that
    transmitted the request (pathHistory[0], or the source when hopCount
    is 0);
  - the request could still be relayed (`hopCount + 1 < maxHops`).

  A backbone that answers does not relay the request.
- Otherwise the request is relayed as in 6.4.

### 5.7 ROUTE_REPLY (0x07)

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the asker | DIRECT or FLOOD (6.5) | 10 | 128 |

Payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | length n of the target's node name |
| 1 | n | target node name |
| 1+n | 1 | length s of the target's subdomain |
| 2+n | s | target subdomain |
| 2+n+s | 8 | target UUID |
| 10+n+s | 1 | hops: hops from the replier to the target (0 when the target itself replies) |

Every node that receives or relays a ROUTE_REPLY with hops > 0 learns a
route to the target: next hop = the node it heard the reply from
(pathHistory[0]), distance = `hopCount + 1 + hops`. With hops = 0 the
ordinary source learning (6.3) already gives the route.

A node answering for another (5.6) dedupes on `requestId XOR 0x5A5A5A5A`,
so it answers each request once.

### 5.8 NAME_CONFLICT (0x08)

Tells a node that its name is already held by another UUID. See 11.

| Destination | Flags at origin | maxHops | Priority |
|---|---|---|---|
| unicast, the newcomer's address | FLOOD | min(10, hopCount of the offending packet + 2) | 32 |

The newcomer's address is also the holder's address, since they share the
name. Both nodes therefore treat the notice as addressed to them; the UUID
in the payload tells them apart.

Payload, 20 bytes:

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 8 | newcomer UUID (the node told to give up the name) | bytes |
| 8 | 8 | holder UUID | bytes |
| 16 | 2 | holder age: minutes since the sender last heard the holder (0 when the sender is the holder), capped at 0xFFFF | u16 LE |
| 18 | 2 | sender's use: minutes since the sender's boot, capped at 0xFFFE, when the sender is the holder; 0xFFFF otherwise | u16 LE |

A receiver ignores a NAME_CONFLICT whose payload is shorter than 20 bytes
(extra bytes are ignored). A receiver whose UUID is not the newcomer UUID
relays the notice. Section 11 gives the rest.

### 5.9 TRACE (0x09) and TRACE_REPLY (0x0A)

A route trace that records each hop and its signal.

Hop record, 3 bytes:

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 1 | short ID of the node that received the packet | u8 |
| 1 | 1 | minus RSSI, in dBm (so 0..255 stands for 0..−255 dBm) | u8 |
| 2 | 1 | SNR × 4, in dB | i8 |

TRACE:

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the target | DIRECT or FLOOD (6.5) | 10 | 128 |

Payload: a list of hop records, empty at the origin. Each relay appends its
own record (for the copy it received) before sending the packet on, if the
record fits in the packet. The target appends its own record too, then
answers.

RSSI is rounded and clamped to 0..255 after negation. SNR × 4 is rounded
half away from zero and clamped to −128..127.

TRACE_REPLY:

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the asker | DIRECT or FLOOD (6.5) | 10 | 128 |

Payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | messageId of the TRACE, u32 LE |
| 4 | 1 | count f of forward records |
| 5 | 3f | forward records, as received by the target (its own included); cut to what fits in the reply |
| 5+3f | 3r | return records, appended by each relay of the reply |

The number of return records is `(payloadLength − 5 − 3f) / 3`, rounded
down. The asker adds its own reading of the last hop locally; that record
is not on the air. The asker ignores a reply whose request ID it is not
waiting for, and waits twice the ACK timeout (6.8) for the reply.

The range test in the app is a series of TRACE packets. It has no type of
its own.

### 5.10 KEY_REQUEST (0x0B) and KEY_REPLY (0x0C)

Exchange of X25519 public keys for direct encryption (8.1).

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the peer | DIRECT or FLOOD (6.5); RETRY on a second request | 10 | 128 |

Payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 32 | sender's X25519 public key, raw |

A payload shorter than 32 bytes is ignored. Extra bytes are ignored.

The receiver:

1. Dedupes on (source UUID, messageId); a repeated request gets no second
   answer.
2. Learns the key, pinned to the source UUID (8.1). A key that differs
   from the pinned one is refused and the user is warned.
3. Answers a KEY_REQUEST with a KEY_REPLY carrying its own key.

A sender that has no key for the peer sends a KEY_REQUEST and holds the
message. It waits 45 s, asks a second time, waits 45 s more, and then
reports the message as failed.

### 5.11 HISTORY_REQUEST (0x0D)

A client asks a backbone for public messages it missed. See 6.10.

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, a backbone; or broadcast | DIRECT or FLOOD | 1 | 64 |

Payload:

| Offset | Size | Field | Values |
|---|---|---|---|
| 0 | 1 | wanted: how many messages the asker wants | the firmware sends 6 |
| 1 | 1 | count k of known IDs | 0..4 |
| 2 | 4k | messageIds of public messages the asker already has, newest first | u32 LE each |

### 5.12 PROBE (0x0E) and PROBE_REPLY (0x0F)

A neighbour scan: "who hears me, and how well?".

PROBE:

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| broadcast | FLOOD | 1 | 32 |

Payload:

| Offset | Size | Field | Values |
|---|---|---|---|
| 0 | 1 | slots: number of answer slots | the firmware sends 6..16 |
| 1 | 1 | round | 0, 1, 2 |
| 2 | 1 | count k | 0.. |
| 3 | k | short IDs already heard in earlier rounds | u8 each |

A node that hears a PROBE:

- ignores it unless hopCount = 0;
- ignores it if round ≥ 3;
- ignores it if its own short ID is in the list;
- in round 0, answers the same asker at most once every 30 s;
- treats slots = 0 or slots > 32 as 6;
- picks a random slot in 0..slots−1 and answers after
  `slot × slotLength + random 0..199` ms, where
  `slotLength = airtime(PROBE_REPLY) + 300` ms.

The asker sends at most 3 rounds per probe. The time between rounds is
local behaviour and not specified by the protocol. A later round lists the
nodes that already answered, so only the others answer again. A node
starts a new probe at most once every 60 s.

PROBE_REPLY:

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the asker | DIRECT, nextHop = asker | 1 | 32 |

Payload, 8 bytes:

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 4 | messageId of the PROBE | u32 LE |
| 4 | 2 | RSSI of the PROBE as received, dBm | i16 LE |
| 6 | 1 | SNR of the PROBE × 4, dB | i8 |
| 7 | 1 | role of the replier | 1 or 2 |

### 5.13 ROUTE_ANNOUNCE (0x10)

Tells a sender that a route broke (LOST) or came back (BACK).

| Destination | Flags | maxHops | Priority |
|---|---|---|---|
| unicast, the original sender of the failed packet | DIRECT or FLOOD (6.5) | 10 | 32 |

Payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | kind: 1 = LOST, 2 = BACK |
| 1 | 1 | LOST: short ID of the dead next hop. BACK: hops from the reporter to the destination |
| 2 | 8 | UUID of the destination whose route changed |
| 10 | rest | destination address as ASCII `name@subdomain`, no length prefix, no terminator; runs to the end of the payload |

Receivers ignore unknown kinds.

LOST is sent by a relay when all of these hold:

- it forwarded a DATA packet as DIRECT, and both hop resends (6.7) went
  unanswered;
- the dead next hop was not heard at all in the last 60 s;
- the dead next hop is not the final destination.

It sends at most one LOST per destination per 30 s.

A node that relays a LOST (it is not the addressee) drops its own route to
the destination if that route's next hop is the node it heard the LOST
from. The addressee drops its route to the destination, and every message
to that destination that is still waiting for an ACK and was sent along a
learned route is retried at once (by flood, since the route is gone).

BACK is sent by a relay that sent a LOST in the last 30 minutes and then
learns a fresh route to the same destination that does not go through the
node it reports to. It carries the hop count of the new route. Every node
that receives or relays a BACK with hops > 0 learns a route to the
destination with next hop = the node that transmitted the BACK
(pathHistory[0], or the source when hopCount is 0), distance
`hopCount + 1 + hops`. BACK with hops = 0 is ignored.

The address at offset 10 is cut short if it does not fit in the packet.

When a relay that sent LOST hears the dead hop again, it sends one
ROUTE_REQUEST for the destination.

## 6. Routing

### 6.1 Is a packet for me?

A packet is addressed to node N when one of these holds:

- the destination's `name@subdomain` equals N's own, byte for byte;
- the destination node name and subdomain are both empty;
- the destination node name is empty and the subdomain equals N's own.

The UUID is not part of this check; the destination carries none.

### 6.2 Duplicates

Each node remembers, per source UUID, the key
`messageId XOR (sequence × 0x9E3779B1)` (32-bit arithmetic) of every packet
it heard. A packet whose key was already heard from the same source UUID in
the last 10 minutes is a duplicate. The firmware keeps 64 entries.

A duplicate is not relayed. Some duplicates still matter:

- A unicast DATA addressed to us, already delivered, arriving again with
  DIRECT set and nextHop = our short ID, gets its ACK again (the sender did not hear the
  first one).
- A duplicate counts toward cancelling a pending flood relay (6.5).
- A duplicate with a higher hopCount than a packet we forwarded ends the
  hop watch for that packet (6.7).

Separately, the user-facing layer delivers each (source UUID, messageId)
once. So a retry (same messageId, new sequence) passes the radio duplicate
check, is relayed, and is ACKed, but not shown twice.

### 6.3 Learning routes

From every packet that is not a duplicate and not our own, a node learns:

- a route to the source, with next hop = pathHistory[0] (the node that
  transmitted it), distance = hopCount + 1;
- when hopCount = 0, the source is a neighbour and the route is direct.

An existing route is replaced when the new one has the same next hop,
fewer hops, or the old one is stale (reliability below 50). A packet with
the RETRY flag also replaces it, because the old route just failed.

Route lifetime: an entry expires after 1 hour on a client and 6 hours on a
backbone without being heard again. It is forgotten after 24 hours. These
are local values.

Reliability starts at 100. It goes up 10 on an ACK through the route and
down 30 on a timeout. Below 50 the route is stale.

Packets with an own source UUID ("echoes") teach nothing. Nor does a
packet whose source uses a name held by another UUID (section 11). A DATA echo with
hopCount > 0 tells the sender its message left radio range.

### 6.4 Relaying

A node that receives a packet that is not for it (or is a broadcast)
relays it unless one of these holds:

1. It is a duplicate (6.2).
2. `hopCount + 1 ≥ maxHops`.
3. Its own short ID is in pathHistory.
4. DIRECT is set and nextHop is not its own short ID.
5. Neither DIRECT nor FLOOD is set.
6. It is a client, a backbone was heard in the last 2 hours (6.11), the
   packet arrived FLOOD, is not SOS and not RETRY, and it is a unicast DATA,
   ROUTE_REQUEST, KEY_REQUEST or TRACE. The client lets the backbone carry
   the first try.
7. It is a backbone and its local relay filter rejects the packet (owner
   settings; local behaviour).
8. It is addressed only to us (6.1, unicast) with a type this firmware
   does not know. Such a packet is dropped. A broadcast of unknown type is
   not handled but is relayed under rules 1-7 (since 1.0.0), so newer
   nodes behind an older one still get it.

Broadcast DATA, CHANNEL data, HEARTBEAT and NAME_CONFLICT packets that are
addressed to us (as broadcasts are) are both handled and relayed.

The relayed copy differs from the received one in:

- hopCount + 1;
- pathHistory shifted, own short ID at [0];
- routing flags and nextHop (6.5);
- priority, on a backbone (6.6);
- TRACE and TRACE_REPLY: one hop record appended (5.9);
- the CRC.

Everything else, including messageId, sequence, source, destination, the
other flag bits and the payload, is sent unchanged.

### 6.5 Direct and flood

For a unicast packet, the sender and every relay choose the routing again:

1. If the node has a learned route to the destination (full address
   `name@subdomain`), it sets DIRECT, clears FLOOD, and sets nextHop to
   the route's next hop short ID.
2. Else, if the owner configured a static route for that destination and
   the packet is not a RETRY, it does the same with the static next hop.
3. Else it sets FLOOD, clears DIRECT, and sets nextHop = 0.

Broadcasts are always FLOOD with nextHop = 0.

Timing:

- A DIRECT relay waits random 0..499 ms.
- A FLOOD relay waits `200 + slotIndex × slot + random 0..199` ms, where:
  - `slot = airtime(size of the packet) + 300` ms;
  - `slotIndex = round((clamp(SNR, −20, 10) + 20) / 30 × 2) + random 0..5`,
    so nodes that heard the packet weakly (farther away) tend to go first;
  - a client that heard a backbone in the last 2 hours adds 2 slots for a
    broadcast that is not SOS.
- While waiting, a flood relay listens. It cancels its own relay when it
  hears 2 other copies, or 1 copy transmitted by a backbone heard in the
  last 2 hours.

A backbone that relays a unicast DATA keeps a copy for store and forward
(6.9).

### 6.6 Backbone priority cap

A backbone relaying a packet whose source subdomain differs from its own
(case-insensitive comparison), and which is not SOS, caps the priority:

- broadcast and HEARTBEAT packets: at `min(globalCap, 64)`;
- all others: at `globalCap`.

`globalCap` is an owner setting in 64..254, default 128.

### 6.7 Hop watch

A node that sends or relays a DIRECT packet listens for the next hop to
pass it on. The deadline is `2 × airtime(packet) + 2500` ms. The watch
ends when the node hears the same packet (same duplicate key, 6.2) with a
higher hopCount, or an ACK from the destination. If the deadline passes,
the node sends the identical packet again, up to 2 times. After that a
relay may send ROUTE_ANNOUNCE LOST (5.13), and the original sender falls
back to one flood retry.

### 6.8 End-to-end delivery

For each unicast DATA it originates, the sender waits for an ACK.

ACK timeout, with `hops` = the known route length (1 if unknown) and
`airtime` = airtime of the packet:

- sent DIRECT: `10000 + 2 × hops × (airtime + 500)` ms;
- sent FLOOD: `30000 + 4 × airtime + 3 × (slot × 4)` ms, with `slot` as
  in 6.5.

On timeout it retries up to 3 times, after 5 s, 15 s and 45 s. Each retry
has the same messageId, a new sequence, the RETRY flag, and no static
route. A learned route that failed is removed before the retry.

When no route is known, the sender first sends a ROUTE_REQUEST and waits
`max(20 s, the time for 3 flood hops each way)`. If no ROUTE_REPLY comes,
it sends the message by flood.

A message with several parts (section 7) counts as delivered when every
part is ACKed, and as failed when any part fails.

### 6.9 Store and forward (backbone)

A backbone keeps a copy of each unicast DATA it relays, up to 16 copies,
each for at most 24 hours. It drops a copy when it hears an ACK from the
destination for that messageId.

When it hears any packet from the destination it sends the copy again if:

- at least 240 s passed since it stored the copy;
- at least 60 s passed since its last try;
- it tried fewer than 3 times.

The copy goes out with sequence `+ 0x40 + attempt`, the RETRY flag, and
routing chosen as in 6.5. The destination ACKs it as usual. Because the
messageId is unchanged, the destination shows it once.

### 6.10 History replay (backbone)

A backbone keeps the last 20 public messages (broadcast DATA, including
CHANNEL packets, which it may not be able to read) for 6 hours. Messages
its local relay filter rejects are not kept.

A backbone answers a HISTORY_REQUEST (5.11) only when it heard the request
directly (hopCount 0). It picks the stored messages that:

- are not in the asker's list of known IDs (compared by messageId only);
- were not sent by the asker;
- are not older than 6 hours;
- when the asker's list is full (4 IDs), come after the oldest stored
  message that is in the list.

Of these it sends the newest `min(wanted, 6)`, oldest first. It answers
each asker at most once every 2 minutes. A broadcast request is answered
in a random one of 3 slots. A backbone that hears another backbone's
replay for the same asker cancels its own replays for that asker and
counts the asker as answered.

A replayed packet is the stored packet with these changes:

| Field | Value |
|---|---|
| flags | `(original flags & (SEGMENT \| CHANNEL)) \| DIRECT \| HISTORY` |
| nextHop | short ID of the asker |
| destination | unchanged (the broadcast destination) |
| maxHops | `hopCount + 1` (so no one relays it) |
| pathHistory[0..1] | age of the message in minutes, u16 LE |
| pathHistory[2] | 0 |
| everything else | unchanged, including source, messageId and sequence |

A receiver handles a packet with the HISTORY flag before any other
processing:

- No node relays it, and no node learns routes from it.
- A node that is not the nextHop ignores it (a backbone uses it only to
  cancel its own replays, as above).
- The asker drops it unless it is a broadcast DATA from another source.
- The asker runs the normal duplicate check (6.2) on it. Because the
  replay keeps messageId and sequence, a message heard before is dropped.
- Otherwise the asker reads pathHistory as the age and handles the
  message as a public or channel message. It is not ACKed.

When a client asks:

- when it hears a backbone for the first time, or again after 30 minutes
  without one: 3 to 6 s later, addressed to that backbone;
- at boot, if no backbone was heard: after 45 s + random 0..60 s,
  as a broadcast;
- by hand: at most once every 30 s, addressed to the backbone heard most
  recently.

### 6.11 Backbone detection

A node marks a neighbour (by short ID) as a backbone when it hears that
neighbour's own announce directly (hopCount 0) with role 2. Any later
packet that the neighbour transmits, as source or as relay, keeps the mark
fresh. An announce from it with role 1 removes the mark. "A backbone was
heard in the last 2 hours" refers to these marks.

## 7. Long messages (segmentation)

A DATA text that does not fit one packet is sent as 2 to 4 DATA packets,
each with the SEGMENT flag.

Segment header, at the start of the (plaintext) payload:

| Offset | Size | Field | Values |
|---|---|---|---|
| 0 | 2 | group | u16 LE, random, the same for all parts of one message |
| 2 | 1 | index << 4 \| (total − 1) | index 0..total−1 in the high nibble; total 2..4 |

The part's text follows. Each part must carry at least 1 byte of text.

Rules:

- Room per packet: `single` = the largest payload for the addresses
  (3.3); minus 12 for an encrypted or channel message (section 8).
  A message that fits in `single` is sent unsegmented.
- Otherwise the text is cut into `count = ceil(length / (single − 3))`
  parts, with count ≤ 4, as evenly as possible (each part
  `ceil(length / count)` bytes, the last one shorter).
- The longest message is `max(single, min(4 × (single − 3), 400))` bytes.
- Parts are cut on byte boundaries, so a UTF-8 character may be split.
  The receiver joins bytes, not characters.
- Each part is a separate packet with its own messageId, its own ACK, its
  own retries.
- For ENCRYPTED and CHANNEL messages the segment header is part of the
  plaintext, so it is encrypted with the text.
- The receiver collects parts by (source, group). It keeps up to 6
  unfinished messages and forgets one after 180 s. When all parts are in,
  it shows the joined text once, with the first part's messageId.
- A segment header with total < 2, total > 4, or index ≥ total, or a
  part with no text, is invalid. That part is not shown. A unicast part
  is still ACKed, because the ACK is sent before the payload is read.

## 8. Encryption

### 8.1 Direct messages (ENCRYPTED, 0x10)

Primitives:

| Purpose | Algorithm |
|---|---|
| Key agreement | X25519 (RFC 7748), private key clamped as usual |
| Encryption | AES-128-CCM, 13-byte nonce, 8-byte tag |
| Hash | SHA-256 |

Each node has one long-lived X25519 key pair. Keys are exchanged with
KEY_REQUEST and KEY_REPLY (5.10). A receiver pins the first key it sees
for a UUID and refuses a different one later. A shared secret of all
zero bytes is refused.

Session key, the same at both ends:

```
lo, hi = the two public keys, ordered by memcmp (lo is the smaller)
sessionKey = SHA-256("RealMesh-v1" || X25519(own private, peer public) || lo || hi)[0..15]
```

`"RealMesh-v1"` is 11 ASCII bytes with no terminator.

Sealed payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | random bytes R |
| 4 | L | ciphertext |
| 4+L | 8 | CCM tag |

Overhead: 12 bytes.

Nonce, 13 bytes:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | messageId, u32 LE |
| 4 | 4 | R |
| 8 | 5 | source UUID bytes 0..4 |

Associated data (authenticated, not sent):

```
messageId (u32 LE, 4 bytes)
|| type (1 byte)
|| source UUID (8 bytes)
|| source "name@subdomain" (ASCII)
|| 0x00
|| destination "name@subdomain" (ASCII)
```

The plaintext is the DATA payload: the optional segment header and the
text.

Only unicast DATA packets are encrypted. ACKs, key packets and other
control packets are not.

A node that receives an ENCRYPTED DATA it cannot open (no key, or the tag
does not verify) sends no ACK and sends a KEY_REQUEST to the source, at
most once a minute. The sender's retries then go through once keys
match.

Key fingerprint, for users to compare: the first 6 bytes of
SHA-256(public key) as upper-case hex in three groups of four digits,
e.g. `1AEB 44C4 F0F5`. Pair code: the first 6 bytes of
SHA-256(lo || hi) in the same form. These are shown to users and never
sent.

### 8.2 Private channels (CHANNEL, 0x40)

A channel is a name and a 16-byte key shared out of band.

- Name: 2 to 16 characters of `[a-z0-9_-]`.
- Key, as text: the 16 bytes in base64url without padding (22
  characters).
- A node keeps up to 8 channels.

Channel tag, 1 byte:

```
tag = SHA-256("realmesh-channel" || name || 0x00 || key)[0]
```

`"realmesh-channel"` is 16 ASCII bytes with no terminator.

Channel messages are broadcast DATA packets with CHANNEL set and
ENCRYPTED clear, FLOOD, default priority 64.

Sealed payload:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | channel tag |
| 1 | 3 | random bytes R |
| 4 | L | ciphertext, AES-128-CCM with the channel key |
| 4+L | 8 | CCM tag |

Overhead: 12 bytes.

Nonce, 13 bytes:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | messageId, u32 LE |
| 4 | 3 | R |
| 7 | 1 | channel tag |
| 8 | 5 | source UUID bytes 0..4 |

Associated data:

```
messageId (u32 LE) || type (1 byte) || source UUID (8 bytes) || channel tag (1 byte)
```

The receiver tries each of its channels whose tag matches until one opens
the packet. A packet no channel opens is not shown, but it is still
relayed like any broadcast. Channel messages are never ACKed.

## 9. ESC texts

A DATA text whose first byte is ESC (0x1B) is a machine-readable message.
It is never shown as chat. Users cannot type a text that starts with ESC;
the firmware refuses it.

The second byte is the kind:

| Kind | Name | Since |
|---|---|---|
| 'A' (0x41) | admin request | 0.8.0 |
| 'R' (0x52) | admin reply | 0.8.0 |
| 'W' (0x57) | waypoint | 0.15.0 |
| 'N' (0x4E) | neighbour info | 0.15.0 |

All other kinds are unassigned. A receiver drops an ESC text with an
unknown kind silently. It is still ACKed if it was a direct message, and
still relayed if it was a broadcast. Firmware older than 0.15.0 drops W
and N texts this way.

ESC texts travel as ordinary DATA: they can be direct (and encrypted),
public, or on a channel, and can be segmented.

### 9.1 Admin request and reply

Request: `ESC 'A' <tag> ' ' <command>`

- tag: decimal, 1..65535, chosen by the asker.
- command: up to 120 characters of the CLI command language. The command
  set is not part of this document.

Reply: `ESC 'R' <tag> ' ' <JSON>`

- tag: the request's tag.
- JSON: the result. A sender that is not on the node's admin list gets
  `{"err":"not allowed"}`.

Rules:

- A request is accepted only as an ENCRYPTED direct message.
- A reply is accepted only for a tag the node is waiting for (up to 4 at
  a time, for 10 minutes each).

### 9.2 Waypoint

Add or move:

```
ESC 'W' <id> ';' <lat> ';' <lon> ';' <expires> ';' <icon> ';' <name> ';' <note>
```

Delete:

```
ESC 'W' <id> ";del"
```

| Field | Format | Range |
|---|---|---|
| id | exactly 4 hex digits (sent lower case; either case accepted) | 0000..ffff |
| lat | decimal integer, optional '-', at most 10 digits | degrees × 10^7, −900000000..900000000 |
| lon | same | −1800000000..1800000000 |
| expires | decimal integer | unix seconds, 0 = never; otherwise ≥ 1767225600 (2026-01-01) and ≤ 4294967295 |
| icon | one character | 'a'..'z' or '-' for none |
| name | 1..30 bytes | no ';', no control characters (< 0x20 or 0x7F) |
| note | 0..100 bytes, the rest of the text | may contain ';', no control characters |

- (lat, lon) = (0, 0) is invalid.
- A waypoint is named by (author address, id). Sending the same id again
  replaces it. Only the author can replace or delete it.
- Accepted from public, channel and direct messages.
- A node keeps up to 32 waypoints, at most 8 per author.
- A malformed waypoint text is dropped.

### 9.3 Neighbour info

Question: `ESC 'N' '?'` (exactly 3 bytes).

Answer: `ESC 'N' '=' <role> ';' <entry> [',' <entry>]...`

- role: 'b' (backbone) or 'c' (client).
- entry: `<address> ':' <snr> ':' <rssi> ':' <age>`
  - address: `name@subdomain` of a neighbour; contains no ':' or ','.
  - snr: SNR in tenths of a dB, decimal, −500..500.
  - rssi: dBm, decimal, −200..0.
  - age: minutes since last heard, decimal, 0..65535.
- At most 16 entries, best SNR first, neighbours heard in the last 2 hours,
  and the whole text at most 300 bytes.

A node answers a question only when it came as a direct message, not as a
history replay, at most once a minute per asker, and only if the owner has
not turned answering off. It never answers an answer.

### 9.4 Plain-text services

The bulletin board (BBS) and the public archive are reached with plain
direct-message commands, not ESC texts. Nodes that host them say so with
telemetry flags 0x08 and 0x10 (10.2). Their command language is not part
of this document.

## 10. Announces, telemetry and time

### 10.1 When a node announces

- Once after boot, after listening for 30 s.
- Every 6 hours.
- When its role changes.
- When the owner asks, at most once every 5 minutes.
- As a time answer (10.3).

Format: 5.3.

### 10.2 Telemetry

Telemetry starts at announce payload offset 2. It is optional; a 2-byte
announce payload is valid.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | flags |
| then | per flags | fields in the order below, each present only when its flag is set |

Flags:

| Bit | Name | Data |
|---|---|---|
| 0x01 | BATTERY | 3 bytes: millivolts u16 LE, percent u8 (0..100) |
| 0x02 | TEMPERATURE | 2 bytes: tenths of a °C, i16 LE |
| 0x04 | POSITION | 8 bytes: latitude i32 LE, longitude i32 LE, degrees × 10^7 |
| 0x08 | BBS | none: the node hosts a bulletin board |
| 0x10 | ARCHIVE | none: the node keeps an archive of the public channel |
| 0x20 | TIME | 5 bytes: unix seconds u32 LE, stratum u8 |
| 0x40 | WANTS_TIME | none: the node does not know the time |
| 0x80 | (free) | none defined |

Field order on the wire: battery, temperature, position, time.

Maximum telemetry size: 1 + 3 + 2 + 8 + 5 = 19 bytes; the firmware allows
21.

Receiver rules:

- Unknown flag bits are ignored. A new flag added later must carry no data,
  or put its data after the time field, so that old receivers still parse
  the known fields.
- A field cut short by the end of the payload is dropped, with every field
  after it.
- Battery with percent > 100 is dropped.
- Position outside ±90° / ±180°, or exactly (0, 0), is dropped.
- Time with unix seconds 0 or stratum 0 is dropped.
- WANTS_TIME is ignored when TIME is also set.

The sender sets TIME when it knows the time with a stratum of 14 or less,
and WANTS_TIME otherwise.

### 10.3 Time

Stratum says how far a time is from a trusted source:

- 1: set from a phone or by hand.
- A node that takes a time from the mesh gets the sender's stratum + 1.
- Each full day since the node's clock was last set adds 1.
- The value is capped at 15. A time with stratum 15 is not sent.
- A node that does not know the time counts as stratum 16.

A time is plausible from 2026-01-01 (unix 1767225600) up to 2100.

A node accepts a heard time when:

- the sender's stratum is 1..14, and
- `sender's stratum + 1 < own stratum` (a node with no time has
  stratum "infinity"), and
- the time is plausible, and
- it moves the node's clock by at most 1 hour, unless the node's own time
  is at least 7 days old.

The accepted time is the heard time plus `hops` seconds (hops =
hopCount + 1) for the delay. The new own stratum is the sender's stratum
+ 1, whatever the hop count.

Answering WANTS_TIME:

- Only to an announce heard directly (hopCount 0).
- Only with own time of stratum ≤ 4. A backbone answers; a client answers
  only with stratum 1.
- At most once per 10 minutes since the node's own last announce.
- After 3 s + random 0..20 s. The answer is cancelled if another announce
  with a time is heard first.
- The answer is an ordinary announce (10.1), with TIME set.

## 11. Names

### 11.1 Uniqueness

A node's address `name@subdomain` should be unique. The UUID tells two
nodes with the same name apart.

- A backbone keeps a registry of up to 64 names and the UUID that holds
  each, from every packet it hears. A name is held for 72 hours after its
  holder was last heard.
- A client compares every packet it hears against its own name.

A NAME_CONFLICT (5.8) is sent to the source of a packet in two cases:

- Any node (client or backbone) that hears a packet with its own
  `name@subdomain` and another UUID sends one, unless it has itself been
  told its name is taken. It names itself as the holder, with holder age 0
  and use = minutes since its boot.
- A backbone that hears a name its registry holds for another UUID sends
  one with the registry's holder, holder age = minutes since it last
  heard the holder, and use = 0xFFFF. When the holder has been silent for
  72 hours, the backbone gives the name to the new UUID instead.

A node sends at most one notice per offending UUID per 10 minutes. The
packet that caused the notice teaches no route. NAME_CONFLICT packets
themselves are not checked.

### 11.2 Receiving a notice

A node whose UUID equals the newcomer UUID in the notice:

1. ignores the notice if the holder UUID is its own;
2. if use ≠ 0xFFFF, compares its own use (minutes since its boot) with
   the sender's use. It keeps the name, and ignores the notice, if its use
   is longer, or equal with its UUID lower than the holder's (memcmp);
3. otherwise marks its name as taken and tells the user to choose
   another. A notice with use = 0xFFFF (from a backbone) always leads here.

A node whose name is taken keeps sending with the old name until the user
changes it, and stops sending notices about that name.

### 11.3 Case

Names are compared byte for byte, case-sensitive, in routing and
addressing. Some local features (admin list, block list, the backbone
priority cap and relay filter) compare case-insensitively. A compatible
node should treat names that differ only in case as different on the
wire, and should not create such names.

## 12. Compatibility rules

Every protocol-4 node must:

1. Drop packets whose version is not 4.
2. Drop packets with a bad CRC, a payloadLength over 237, or bytes after
   the payload.
3. Ignore flag bit 0x08 and never set it.
4. Ignore unknown telemetry flags.
5. Ignore unknown ROUTE_ANNOUNCE kinds.
6. Ignore unknown ESC kinds, but still ACK and relay the DATA packet that
   carried them.
7. Read only the fields it knows in ACK (first 4 bytes), KEY packets
   (first 32 bytes) and announces (role, then telemetry); ignore extra
   bytes.
8. Ignore NACK (0x05).
9. Relay packets of unknown type that are addressed to others or
   broadcast, using the normal rules (6.4); drop those addressed only to it.

How 1.0.0 nodes treat new things:

| New thing | Effect on 1.0.0 nodes |
|---|---|
| New ESC kind in DATA | dropped by the receiver; direct ones are ACKed; broadcasts are relayed |
| New message type, unicast | relayed by nodes on the way; dropped by the destination if it does not know the type |
| New message type, broadcast | not handled, but relayed like any broadcast (1.0.0 and later; 0.16.0 and older drop it) |
| New message type, addressed to a 1.0.0 node | dropped by that node |
| New telemetry flag without data, or with data after the time field | ignored |
| New flag bit in the header | carried unchanged by relays; otherwise ignored, unless it changes how the packet must be read |
| New byte at the end of a known payload | depends on the type; see rule 7 |
| Any change to the fixed header or the address encoding | breaks all nodes |

### 12.1 Known quirks of the reference firmware

A compatible node must live with these. They are part of protocol 4 as
deployed.

- A UUID whose first byte is 0 has short ID 0, which means "none". Such a
  node cannot be a DIRECT next hop. Firmware before 1.0.0 could generate
  such a UUID and replaced it at the next boot; 1.0.0 never makes one.
- Firmware 0.16.0 and older drop broadcasts of unknown type instead of
  relaying them, so a new broadcast type does not cross such nodes.
- NAME_CONFLICT is flooded at the origin, but relays apply 6.5 to it like
  any unicast packet. A relay with a route to the shared name sends the
  notice DIRECT toward the node it knows under that name, which may be the
  holder rather than the newcomer.
- The "use" compared in 11.2 is time since boot, not time the name was
  held.
- Byte 1 of the announce payload (protocol version) is written but never
  read. Do not rely on it to detect versions; byte 0 of the header does
  that.
- Whether a subdomain broadcast or a whole-mesh broadcast is "for us"
  uses a case-sensitive comparison, while the backbone priority cap and
  relay filter compare subdomains case-insensitively.

## 13. Freeze

From firmware 1.0.0, protocol 4 is frozen.

Allowed without changing the version:

- new ESC kinds (section 9);
- new message types that old nodes can safely drop (section 12).

Not allowed in protocol 4:

- changing any existing layout: the fixed header, the address encoding,
  the CRC, any payload in section 5, the segment header, the sealed forms
  in section 8, the telemetry fields, or the ESC text formats;
- changing the meaning of an existing value (type, flag, priority,
  role, kind);
- reusing reserved values: type 0x02, type 0x05, flag 0x08.

Any such change is a breaking change. It needs protocol 5, with version
byte 5. Protocol 4 nodes will drop protocol 5 packets, and the reverse.

## Appendix A: test vectors

All values in hex. These were made by running the firmware's own
serializer and crypto code on a PC.

### A.1 CRC

`crc16("123456789")` = 0x29B1.

### A.2 Unicast DATA

- Source: `ana@bgd`, UUID `A1 B2 C3 D4 E5 F6 07 18`.
- Destination: `marko@bgd`.
- messageId 0x12345678, sequence 0x0102, type DATA, priority 128,
  flags FLOOD, hopCount 0, maxHops 10, nextHop 0, pathHistory A1 00 00.
- Payload: "Zdravo".

50 bytes:

```
04 78 56 34 12 02 01 01 80 04 0A 06 00 A1 00 00
03 61 6E 61 03 62 67 64 A1 B2 C3 D4 E5 F6 07 18
05 6D 61 72 6B 6F 03 62 67 64 5A 64 72 61 76 6F
73 1C
```

CRC = 0x1C73, sent as 73 1C.

### A.3 Public broadcast

Same source and header, but priority 64, destination empty/empty,
payload "Hi". 38 bytes:

```
04 78 56 34 12 02 01 01 40 04 0A 02 00 A1 00 00
03 61 6E 61 03 62 67 64 A1 B2 C3 D4 E5 F6 07 18
00 00 48 69 C7 E3
```

### A.4 Direct encryption

Node A private key: bytes 10 11 12 ... 2F (32 bytes, counting up).
Node B private key: bytes 80 81 82 ... 9F.

```
pubA   = D8 9E 3B AD 79 43 7D BE D9 F8 43 41 83 04 F4 60
         FF 05 C7 FE 81 FE 4A 95 77 A8 04 CB 93 67 FF 66
pubB   = 49 3E 82 FC 74 46 4A 59 26 88 17 62 3D 20 53 C5
         EB 8E 2C C4 A9 88 B4 FE E1 79 EC 6B 01 0D 53 1D
shared = E4 B5 98 75 FF CE 45 12 8F 49 13 7D 01 56 55 39
         D2 4E 31 9E C3 79 6E DA 59 8E D1 7C EC CF 7C 70
sessionKey = 03 3F AC 24 32 E8 3F 75 CA 9E F6 E7 5C 1D 9E 68
```

Fingerprint of A: `1AEB 44C4 F0F5`. Pair code of A and B:
`5645 CFBC BAE7`.

Message from `ana@bgd` (UUID `A1 B2 C3 D4 E5 F6 07 18`, key A) to
`marko@bgd` (UUID `5B 00 11 22 33 44 55 66`, key B), messageId 0x12345678,
type DATA, plaintext "Zdravo". Sealed payload (18 bytes; the first 4 are
the random bytes R used):

```
AB 0F 68 2E 2F 4E C9 56 64 66 BC 67 06 01 CA 69 4B 6E
```

### A.5 Channel

Channel `planinari`, key 00 01 02 ... 0F.

- Key as text: `AAECAwQFBgcICQoLDA0ODw`.
- Tag: 0x4E.

Message from `ana@bgd` (UUID `A1 B2 C3 D4 E5 F6 07 18`), messageId
0x0A0B0C0D, type DATA, plaintext "Hi". Sealed payload (14 bytes; bytes
1..3 are the random bytes R used):

```
4E ED D4 E5 06 80 ED 72 65 17 4A BF 1B 1C
```

## Where in the code

Paths are relative to the repository root.

| Topic | Location |
|---|---|
| Protocol version, timing constants | include/RealMeshConfig.h:78-244 |
| Types, flags, roles, priorities | include/RealMeshTypes.h |
| Configurable priorities | include/RealMeshPriorities.h |
| Regions and profiles | include/RealMeshRegion.h, include/RealMeshSettings.h |
| Radio setup, CAD | src/RealMeshRadio.cpp:117, src/RealMeshRadio.cpp:231 |
| Airtime | include/RealMeshAirtime.h |
| Transmit lanes | include/RealMeshTxQueue.h:37-45 |
| CRC | src/RealMeshPacket.cpp:47 |
| Serialize / deserialize | src/RealMeshPacket.cpp:59, src/RealMeshPacket.cpp:87 |
| messageId | src/RealMeshPacket.cpp:139 |
| Receive dispatch | src/RealMeshRouter.cpp:107 |
| Route learning | src/RealMeshRouter.cpp:275 |
| Announce handling | src/RealMeshRouter.cpp:479 |
| Relaying | src/RealMeshRouter.cpp:559 |
| Store and forward | src/RealMeshRouter.cpp:692 |
| Segmentation | src/RealMeshRouter.cpp:901, include/RealMeshSegments.h |
| Trace | src/RealMeshRouter.cpp:1057, src/RealMeshRouter.cpp:1072 |
| ACK timeout | src/RealMeshRouter.cpp:1361 |
| History | src/RealMeshRouter.cpp:1451, src/RealMeshRouter.cpp:1505 |
| Hop watch | src/RealMeshRouter.cpp:1600 |
| ROUTE_ANNOUNCE | src/RealMeshRouter.cpp:1707, src/RealMeshRouter.cpp:1838 |
| Client relay skip | src/RealMeshRouter.cpp:1941 |
| Route reply, proxy answer | src/RealMeshRouter.cpp:1975, src/RealMeshRouter.cpp:2010 |
| Duplicate key, validity | src/RealMeshRouter.cpp:2267, src/RealMeshRouter.cpp:2283 |
| Time answer | src/RealMeshRouter.cpp:2409 |
| Probe | src/RealMeshRouter.cpp:2437-2523 |
| Names | src/RealMeshRouter.cpp:2611-2700 |
| Direct encryption | src/RealMeshKeys.cpp, src/RealMeshCrypto.cpp |
| Channels | src/RealMeshChannels.cpp |
| Telemetry | include/RealMeshTelemetry.h |
| Clock | include/RealMeshClock.h |
| ESC texts | src/RealMeshNode.cpp:941-958, include/RealMeshWaypoints.h, include/RealMeshNeighbourInfo.h, src/RealMeshAdmin.cpp |
