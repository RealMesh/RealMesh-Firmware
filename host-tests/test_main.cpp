// Host-side tests for RealMesh protocol logic (packet format, duplicate
// detection, flood routing). Runs on a PC with no radio:  ./run.sh
#include "Arduino.h"
#include "RealMeshBattery.h"
#include "RealMeshSettings.h"
#include "RealMeshRangeTest.h"
#include "RealMeshInbox.h"
#include "RealMeshBbs.h"
#include "RealMeshArchive.h"
#include "RealMeshClock.h"
#include "RealMeshPacket.h"
#include "RealMeshSegments.h"
#include "RealMeshKeys.h"
#include "RealMeshChannels.h"
#include "RealMeshAdmin.h"
#include "RealMeshNoiseFloor.h"
#include "RealMeshMqttTopics.h"
#include "RealMeshRouter.h"
#include "RealMeshRegion.h"
#include "RealMeshSeenCache.h"
#include "RealMeshAirtime.h"
#include "RealMeshTxQueue.h"
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <set>

uint32_t fakeMillis = 1000;
FakeSerial Serial;

static int failures = 0;
static int checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static NodeAddress makeNode(const char* id, const char* sub, uint8_t uuidSeed) {
    NodeAddress a;
    a.nodeId = id;
    a.subdomain = sub;
    for (int i = 0; i < RM_UUID_LENGTH; i++) a.uuid.bytes[i] = (uint8_t)(uuidSeed + i * 17);
    return a;
}

static void testRoundTrip() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    NodeAddress b = makeNode("nikola", "zeleznik", 2);
    MessagePacket p = RealMeshPacket::createDataPacket(a, b, "Pomaze Bog!");
    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);

    MessagePacket q;
    CHECK(RealMeshPacket::deserialize(bytes, q));
    CHECK(q.header.messageId == p.header.messageId);
    CHECK(q.source.getFullAddress() == "dale@beograd");
    CHECK(q.destination.getFullAddress() == "nikola@zeleznik");
    CHECK(q.source.uuid == a.uuid);
    CHECK(String((char*)q.payload, q.header.payloadLength) == "Pomaze Bog!");
}

static void resealCrc(std::vector<uint8_t>& bytes) {
    size_t body = bytes.size() - 2;
    uint16_t crc = RealMeshPacket::crc16(bytes.data(), body);
    bytes[body] = crc & 0xFF;
    bytes[body + 1] = crc >> 8;
}

static void testRejectsOversizedPayloadLength() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    MessagePacket p = RealMeshPacket::createDataPacket(a, NodeAddress{}, "hi");
    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);

    // A corrupt or hostile packet claims a payload larger than our buffer,
    // with enough trailing bytes and a checksum that matches
    bytes[11] = 255;
    bytes.insert(bytes.end() - 2, 255, 0xAA);
    resealCrc(bytes);

    MessagePacket q;
    CHECK(!RealMeshPacket::deserialize(bytes, q));
}

static void testCompactWireFormat() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    NodeAddress b = makeNode("nikola", "zeleznik", 2);
    MessagePacket p = RealMeshPacket::createDataPacket(a, b, "hi");
    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);
    // 18 fixed + "dale"/"beograd" with UUID + "nikola"/"zeleznik" without + 2
    CHECK(bytes.size() == 18 + (1 + 4 + 1 + 7 + 8) + (1 + 6 + 1 + 8) + 2);
    CHECK(bytes[0] == RM_PROTOCOL_VERSION);
    CHECK(RealMeshPacket::serializedSize(p) == bytes.size());

    // Any flipped bit is caught, header or payload
    for (size_t i = 0; i < bytes.size(); i++) {
        std::vector<uint8_t> bad = bytes;
        bad[i] ^= 0x04;
        MessagePacket q;
        CHECK(!RealMeshPacket::deserialize(bad, q));
    }
    // Extra or missing bytes are rejected too
    std::vector<uint8_t> longer = bytes;
    longer.insert(longer.end() - 2, 'x');
    resealCrc(longer);
    MessagePacket q;
    CHECK(!RealMeshPacket::deserialize(longer, q));
    // Hop count and limit share one byte
    p.header.hopCount = 9;
    p.header.maxHops = 10;
    CHECK(RealMeshPacket::deserialize(RealMeshPacket::serialize(p), q));
    CHECK(q.header.hopCount == 9 && q.header.maxHops == 10);
}

static void testUniqueIdsAcrossPacketTypes() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    NodeAddress b = makeNode("nikola", "beograd", 2);
    // Same second, first packet of each type: used to produce identical IDs
    MessagePacket d = RealMeshPacket::createDataPacket(a, b, "x");
    MessagePacket k = RealMeshPacket::createAckPacket(a, b, 42);
    HeartbeatData hb = {};
    MessagePacket h = RealMeshPacket::createHeartbeatPacket(a, hb);
    CHECK(d.header.messageId != k.header.messageId);
    CHECK(d.header.messageId != h.header.messageId);
    CHECK(k.header.messageId != h.header.messageId);
}

static void testSeenCache() {
    RealMeshSeenCache<4> cache(1000);
    uint8_t u1[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t u2[8] = {1, 9, 9, 9, 9, 9, 9, 9}; // same first byte, different node
    CHECK(!cache.checkAndRemember(u1, 8, 100, 0));
    CHECK(cache.checkAndRemember(u1, 8, 100, 10));   // duplicate
    CHECK(!cache.checkAndRemember(u2, 8, 100, 20));  // other node, same id
    CHECK(!cache.checkAndRemember(u1, 8, 101, 30));  // same node, next id
    CHECK(!cache.checkAndRemember(u1, 8, 100, 2000)); // expired, seen again as new
    // Ring overwrite: after CAPACITY new entries the oldest is forgotten
    for (uint32_t id = 500; id < 504; id++) cache.checkAndRemember(u1, 8, id, 2100);
    CHECK(!cache.checkAndRemember(u2, 8, 100, 2100));
}

// ---------------------------------------------------------------------------
// Packet format
// ---------------------------------------------------------------------------

static void testChecksumComputedWhenSent() {
    // Relays change hopCount, nextHop and pathHistory after the packet was
    // created. The checksum must match what goes on air, or the next node
    // rejects every relayed packet.
    NodeAddress a = makeNode("dale", "beograd", 1);
    MessagePacket p = RealMeshPacket::createDataPacket(a, NodeAddress{}, "relay me");
    p.header.hopCount = 3;
    p.header.nextHop = 0x42;
    p.header.pathHistory[0] = 0x99;
    MessagePacket q;
    CHECK(RealMeshPacket::deserialize(RealMeshPacket::serialize(p), q));
    CHECK(q.header.hopCount == 3 && q.header.nextHop == 0x42 && q.header.pathHistory[0] == 0x99);
}

static void testSeededIdsDifferAfterReboot() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    RealMeshPacket::seedMessageIds(111);
    uint32_t first = RealMeshPacket::generateMessageId(a, 5, 1);
    RealMeshPacket::seedMessageIds(222);  // "reboot" with another random seed
    uint32_t second = RealMeshPacket::generateMessageId(a, 5, 1);
    CHECK(first != second);
    CHECK(first != 0 && second != 0);
}

static void testMessageLengthLimit() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    NodeAddress b = makeNode("nikola", "zeleznik", 2);
    size_t max = RealMeshPacket::maxPayloadFor(a, b);
    MessagePacket p = RealMeshPacket::createDataPacket(a, b, String(std::string(400, 'x')));
    CHECK(p.header.payloadLength == max);
    CHECK(RealMeshPacket::serialize(p).size() == RM_MAX_PACKET_SIZE);
    CHECK(RealMeshPacket::serializedSize(p) == RM_MAX_PACKET_SIZE);
}

// ---------------------------------------------------------------------------
// Airtime and duty cycle
// ---------------------------------------------------------------------------

static void testAirtime() {
    // Reference values from the Semtech LoRa calculator (SF12, 125 kHz, 4/5,
    // 8 symbol preamble, explicit header, CRC on, low data rate optimisation)
    CHECK(loraAirtimeMs(20, 12, 125.0, 5, 8) == 1319);
    CHECK(loraAirtimeMs(255, 12, 125.0, 5, 8) == 9020);
    // SF7: no low data rate optimisation
    CHECK(loraAirtimeMs(20, 7, 125.0, 5, 8) == 57);
}

static void testDutyCycleBudget() {
    RealMeshDutyCycle budget(10, 3600000);   // 360 s per hour
    CHECK(budget.budgetMs() == 360000);
    CHECK(budget.canTransmit(0, 9000));
    for (int i = 0; i < 40; i++) budget.record(i * 1000, 9000);  // 360 s used
    CHECK(budget.usedMs(60000) == 360000);
    CHECK(budget.loadPercent(60000) == 100);
    CHECK(!budget.canTransmit(60000, 1000));
    // An hour later the window has moved on
    CHECK(budget.canTransmit(3600000 + 60000, 9000));
    CHECK(budget.usedMs(3600000 + 60000) == 0);
}

// ---------------------------------------------------------------------------
// Transmit queue
// ---------------------------------------------------------------------------

// System traffic (ACKs and the like) is anything but MSG_DATA; the helper
// makes PRIORITY_CONTROL entries ACKs, the rest data
static TxEntry entryWith(uint8_t priority, uint32_t key, uint32_t queuedAt, bool relay = false) {
    TxEntry e = {};
    e.packet.header.priority = priority;
    e.packet.header.messageType = priority == PRIORITY_CONTROL ? MSG_ACK : MSG_DATA;
    e.key = key;
    e.queuedAt = queuedAt;
    e.notBefore = queuedAt;
    e.isRelay = relay;
    e.cancelOnDuplicate = relay;
    return e;
}

static void testTxQueuePriorities() {
    RealMeshTxQueue q;
    q.push(entryWith(PRIORITY_PUBLIC, 1, 0));
    q.push(entryWith(PRIORITY_CONTROL, 2, 1));
    q.push(entryWith(PRIORITY_DIRECT, 3, 2));
    q.push(entryWith(PRIORITY_EMERGENCY, 4, 3));
    uint32_t order[4];
    for (int i = 0; i < 4; i++) {
        int idx = q.nextReady(10);
        order[i] = q.at(idx).key;
        q.removeAt(idx);
    }
    CHECK(order[0] == 4 && order[1] == 3 && order[2] == 2 && order[3] == 1);
    CHECK(q.nextReady(10) == -1);

    // Waiting entries are skipped until their time comes
    TxEntry later = entryWith(PRIORITY_EMERGENCY, 9, 0);
    later.notBefore = 500;
    q.push(later);
    q.push(entryWith(PRIORITY_PUBLIC, 8, 0));
    CHECK(q.at(q.nextReady(100)).key == 8);
    CHECK(q.at(q.nextReady(600)).key == 9);
}

static void testTxQueueLimitsAndCancel() {
    RealMeshTxQueue q;
    for (uint32_t i = 0; i < RM_QUEUE_PUBLIC_SIZE + 2; i++) q.push(entryWith(PRIORITY_PUBLIC, 100 + i, i));
    CHECK(q.size() == RM_QUEUE_PUBLIC_SIZE);
    CHECK(!q.contains(100) && !q.contains(101));   // oldest dropped
    CHECK(q.contains(100 + RM_QUEUE_PUBLIC_SIZE + 1));

    q.push(entryWith(PRIORITY_PUBLIC, 777, 50, true));
    CHECK(q.cancelRelay(777));
    CHECK(!q.contains(777));
    CHECK(!q.cancelRelay(105));                     // our own message is never cancelled

    q.dropExpired(50 + RM_MESSAGE_MAX_AGE + 1, RM_MESSAGE_MAX_AGE);
    CHECK(q.empty());
}

// ---------------------------------------------------------------------------
// Simulated network: routers connected by a "who hears whom" table
// ---------------------------------------------------------------------------

struct Received { String from; String text; bool broadcast; };

struct SimNode {
    NodeAddress address;
    std::unique_ptr<RealMeshRouter> router;
    std::vector<Received> inbox;
    std::vector<std::pair<uint32_t, DeliveryState>> deliveries;   // final states only
    std::vector<uint32_t> relayed;                                 // "relayed" notices
    std::vector<MessagePacket> transmitted;
    RealMeshReassembler parts;   // what RealMeshNode does with long messages
    RealMeshKeys keys;
    RealMeshChannels channels;
    std::vector<int> inboxChannel;   // channel slot of each inbox entry (0 = none)
    std::vector<bool> inboxEncrypted;
    std::vector<uint32_t> inboxIds;
    std::vector<int> inboxAgeMin;    // -1 = live, else replayed this many minutes late
    std::vector<uint8_t> inboxPriority;
    std::vector<std::pair<String, RealMeshRouter::KeyEvent>> keyEvents;
    bool online = true;
};

struct Sim {
    std::vector<std::unique_ptr<SimNode>> nodes;
    std::set<std::pair<int, int>> links;
    std::vector<std::pair<int, std::vector<uint8_t>>> air;  // (transmitter, bytes)
    uint32_t rngState = 7;
    bool channelBusy = false;

    // Realistic air (off by default, so the older tests stay simple): a
    // packet takes its LoRa airtime to send, a node can't hear while it
    // sends, two packets overlapping at a receiver are both lost, a node
    // that hears someone sending finds the channel busy (like CAD), and a
    // link can lose a share of the packets.
    bool airtimeModel = false;
    uint8_t spreadingFactor = RM_SPREADING_FACTOR;
    std::map<std::pair<int, int>, uint32_t> lossPerMille;   // (tx, rx) -> 0..1000
    uint32_t lossRng = 12345;
    struct Transmission { int tx; std::vector<uint8_t> bytes; uint32_t start, end; bool done; };
    std::vector<Transmission> history;
    size_t collisions = 0, lost = 0;

    bool transmitting(int node, uint32_t from, uint32_t to) const {
        for (auto& t : history) {
            if (t.tx == node && t.start < to && from < t.end) return true;
        }
        return false;
    }
    bool hearsSomeone(int node, uint32_t now) const {
        for (auto& t : history) {
            if (t.tx != node && t.start <= now && now < t.end && hears(node, t.tx)) return true;
        }
        return false;
    }
    bool rollLoss(int tx, int rx) {
        auto it = lossPerMille.find({tx, rx});
        if (it == lossPerMille.end() || it->second == 0) return false;
        lossRng = lossRng * 1103515245u + 12345u;
        return ((lossRng >> 16) % 1000) < it->second;
    }

    int add(const char* id, const char* sub, uint8_t seed) {
        auto n = std::unique_ptr<SimNode>(new SimNode());
        n->address = makeNode(id, sub, seed);
        n->router.reset(new RealMeshRouter(n->address));
        int index = (int)nodes.size();
        SimNode* raw = n.get();
        n->router->setCallbacks(
            [this, index, raw](const MessagePacket& p) {
                if (channelBusy) return false;
                if (airtimeModel) {
                    uint32_t now = fakeMillis;
                    if (transmitting(index, now, now + 1) || hearsSomeone(index, now)) {
                        if (getenv("RM_DEBUG_AIR")) printf("    busy %u node %d type=%d\n", (unsigned)now, index, p.header.messageType);
                        return false;
                    }
                    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);
                    uint32_t airtime = loraAirtimeMs(bytes.size(), spreadingFactor);
                    history.push_back({index, bytes, now, now + airtime, false});
                    if (getenv("RM_DEBUG_AIR")) printf("    air %u-%u node %d type=%d hop=%d\n", (unsigned)now, (unsigned)(now + airtime), index, p.header.messageType, p.header.hopCount);
                    raw->transmitted.push_back(p);
                    return true;
                }
                raw->transmitted.push_back(p);
                air.push_back({index, RealMeshPacket::serialize(p)});
                return true;
            },
            [raw](const MessagePacket& p, int16_t, float) {
                String text((const char*)p.payload, p.header.payloadLength);
                if (p.header.routingFlags & ROUTE_SEGMENT) {
                    uint16_t group; uint8_t index, total;
                    if (!RealMeshSegment::readHeader(p.payload, p.header.payloadLength, group, index, total)) return;
                    RealMeshReassembler::Result whole;
                    String chunk((const char*)p.payload + RealMeshSegment::HEADER_SIZE,
                                 p.header.payloadLength - RealMeshSegment::HEADER_SIZE);
                    if (!raw->parts.add(p.source.getInternalAddress(), group, index, total, chunk,
                                        p.header.messageId, millis(), whole)) return;
                    text = whole.text;
                }
                raw->inbox.push_back({p.source.getFullAddress(), text, p.destination.nodeId.isEmpty()});
                raw->inboxChannel.push_back(p.channelSlot);
                raw->inboxEncrypted.push_back((p.header.routingFlags & ROUTE_ENCRYPTED) != 0);
                raw->inboxIds.push_back(p.header.messageId);
                raw->inboxPriority.push_back(p.header.priority);
                raw->inboxAgeMin.push_back((p.header.routingFlags & ROUTE_HISTORY)
                    ? (int)(p.header.pathHistory[0] | (p.header.pathHistory[1] << 8)) : -1);
            },
            nullptr);
        n->router->setDeliveryCallback([raw](uint32_t id, const NodeAddress&, DeliveryState s) {
            if (s == DELIVERY_RELAYED) raw->relayed.push_back(id);
            else raw->deliveries.push_back({id, s});
        });
        n->router->setRandomSource([this](uint32_t upper) {
            rngState = rngState * 1664525u + 1013904223u;
            return upper ? (rngState >> 8) % upper : 0;
        });
        // The simple air delivers instantly; fast LoRa timings (SF7) keep
        // relay slots and waits short there, as the older tests expect
        n->router->setSpreadingFactor(airtimeModel ? spreadingFactor : 7);
        n->keys.begin();
        n->router->setKeys(&n->keys);
        n->router->setChannels(&n->channels);
        n->router->setKeyCallback([raw](const NodeAddress& peer, RealMeshRouter::KeyEvent e) {
            raw->keyEvents.push_back({peer.getFullAddress(), e});
        });
        n->router->begin();
        nodes.push_back(std::move(n));
        return index;
    }

    void link(int a, int b) { links.insert({a, b}); links.insert({b, a}); }
    void lossy(int a, int b, uint32_t perMille) { lossPerMille[{a, b}] = perMille; lossPerMille[{b, a}] = perMille; }
    bool hears(int rx, int tx) const { return links.count({tx, rx}) > 0; }
    SimNode& operator[](int i) { return *nodes[i]; }

    void deliver(int rx, int tx, const std::vector<uint8_t>& bytes) {
        MessagePacket p;
        if (!RealMeshPacket::deserialize(bytes, p)) {
            printf("FAIL node %d could not decode a packet from node %d\n", rx, tx);
            failures++;
            return;
        }
        nodes[rx]->router->processIncomingPacket(p, -100, -5.0f);
    }

    // Packets whose airtime is over reach the nodes that could hear them
    void finishTransmissions(uint32_t now) {
        for (size_t i = 0; i < history.size(); i++) {
            Transmission& t = history[i];
            if (t.done || t.end > now) continue;
            t.done = true;
            for (size_t rx = 0; rx < nodes.size(); rx++) {
                int r = (int)rx;
                if (r == t.tx || !nodes[rx]->online || !hears(r, t.tx)) continue;
                if (transmitting(r, t.start, t.end)) { lost++; continue; }   // half duplex
                bool collided = false;
                for (auto& other : history) {
                    if (&other == &t || other.tx == r || !hears(r, other.tx)) continue;
                    if (other.start < t.end && t.start < other.end) { collided = true; break; }
                }
                if (collided) { collisions++; continue; }
                if (rollLoss(t.tx, r)) { lost++; continue; }
                deliver(r, t.tx, t.bytes);
            }
        }
        // Forget transmissions long over (nothing can overlap them any more)
        history.erase(std::remove_if(history.begin(), history.end(), [now](const Transmission& t) {
            return t.done && now - t.end > 60000;
        }), history.end());
    }

    // Advance time in 50 ms steps, running every node and the air between them
    void run(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 50) {
            fakeMillis += 50;
            for (size_t i = 0; i < nodes.size(); i++) {
                if (!nodes[i]->online) continue;
                // The radio's transmit() blocks: a node does nothing else
                // while its own packet is on air
                if (airtimeModel && transmitting((int)i, fakeMillis, fakeMillis + 1)) continue;
                nodes[i]->router->loop();
            }
            if (airtimeModel) {
                finishTransmissions(fakeMillis);
                continue;
            }
            auto onAir = air;
            air.clear();
            for (auto& tx : onAir) {
                for (size_t rx = 0; rx < nodes.size(); rx++) {
                    if ((int)rx == tx.first || !nodes[rx]->online || !hears((int)rx, tx.first)) continue;
                    if (rollLoss(tx.first, (int)rx)) { lost++; continue; }
                    deliver((int)rx, tx.first, tx.second);
                }
            }
        }
    }

    size_t countTx(int node, MessageType type) {
        size_t n = 0;
        for (auto& p : nodes[node]->transmitted) if (p.header.messageType == type) n++;
        return n;
    }
    size_t totalTx(MessageType type) {
        size_t n = 0;
        for (size_t i = 0; i < nodes.size(); i++) n += countTx((int)i, type);
        return n;
    }
};

static void testBroadcastAcrossChain() {
    // A - B - C: A and C can't hear each other
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "beograd", 3);
    sim.link(a, b); sim.link(b, c);

    CHECK(sim[a].router->sendPublicMessage("Zdravo svete") != 0);
    sim.run(10000);

    CHECK(sim[b].inbox.size() == 1);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "Zdravo svete" && sim[c].inbox[0].broadcast);
    CHECK(sim[a].inbox.empty());                      // own echo ignored
    CHECK(sim.countTx(b, MSG_DATA) == 1);             // relayed exactly once
    CHECK(sim.countTx(c, MSG_DATA) == 1);             // C relays too (could be more nodes behind it)
    CHECK(sim.countTx(a, MSG_ACK) + sim.countTx(b, MSG_ACK) + sim.countTx(c, MSG_ACK) == 0);  // no ACKs for broadcasts
}

static void testRedundantRelayCancelled() {
    // A reaches C through B, D or E, which all hear each other. Two of them
    // relay; the third has heard both by its turn and skips its own.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3), d = sim.add("deki", "beograd", 4);
    int e = sim.add("eva", "beograd", 5);
    for (int r : {b, d, e}) { sim.link(a, r); sim.link(r, c); }
    sim.link(b, d); sim.link(b, e); sim.link(d, e);

    sim[a].router->sendPublicMessage("jednom je dosta");
    sim.run(20000);

    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim.countTx(b, MSG_DATA) + sim.countTx(d, MSG_DATA) + sim.countTx(e, MSG_DATA) == 2);
    uint32_t cancelled = 0;
    for (int r : {b, d, e}) cancelled += sim[r].router->getNetworkStats().relaysCancelled;
    CHECK(cancelled == 1);
}

static void testOneRelayIsNotEnoughOnItsOwn() {
    // A diamond: A reaches C through B or D, and B and D hear each other.
    // Hearing one neighbour's copy is not enough to skip ours (that one
    // copy may not reach everyone we reach), so both relay.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3), d = sim.add("deki", "beograd", 4);
    sim.link(a, b); sim.link(a, d); sim.link(b, d); sim.link(b, c); sim.link(d, c);
    sim[a].router->sendPublicMessage("dve kopije");
    sim.run(20000);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim.countTx(b, MSG_DATA) == 1 && sim.countTx(d, MSG_DATA) == 1);
}

static void testDirectMessageDeliveredAndRouteLearned() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);

    // No routes yet: the first message floods, C answers with an ACK
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "prva");
    CHECK(id != 0);
    sim.run(15000);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "prva" && !sim[c].inbox[0].broadcast);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    CHECK(sim[b].inbox.empty());                      // B relays but doesn't read it

    // A learned: C is 2 hops away through B. A has only heard B relaying,
    // so it knows B by its short ID, which is all a directed packet needs.
    RoutingEntry* route = sim[a].router->findRoute(sim[c].address);
    CHECK(route != nullptr);
    CHECK(route && route->hopCount == 2 && route->nextHopId == RealMeshRouter::shortId(sim[b].address));

    // The second message goes straight along that path
    sim[a].transmitted.clear();
    uint32_t id2 = sim[a].router->sendDirectMessage(sim[c].address, "druga");
    sim.run(15000);
    CHECK(sim[a].transmitted.size() == 1);
    CHECK(!sim[a].transmitted.empty() && (sim[a].transmitted[0].header.routingFlags & ROUTE_DIRECT) &&
          sim[a].transmitted[0].header.nextHop == RealMeshRouter::shortId(sim[b].address));
    CHECK(sim[c].inbox.size() == 2);
    CHECK(sim[a].deliveries.size() == 2 && sim[a].deliveries[1].first == id2 &&
          sim[a].deliveries[1].second == DELIVERY_DELIVERED);
}

static void testOnlyChosenNeighbourRelaysDirectPackets() {
    // A has a route to C via B. D also hears A but is not on the path.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3), d = sim.add("deki", "beograd", 4);
    sim.link(a, b); sim.link(b, c); sim.link(a, d); sim.link(d, c);
    sim[a].router->addRoute(sim[c].address, sim[b].address, 2);
    sim[b].router->addRoute(sim[c].address, sim[c].address, 1);

    sim[a].router->sendDirectMessage(sim[c].address, "samo preko Bore");
    sim.run(15000);

    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim.countTx(b, MSG_DATA) == 1);
    CHECK(sim.countTx(d, MSG_DATA) == 0);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_DELIVERED);
}

static void testRetriesThenFailure() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim[b].online = false;   // B is switched off

    uint32_t id = sim[a].router->sendDirectMessage(sim[b].address, "ima li koga?");
    sim.run(10 * 60 * 1000);

    CHECK(sim.countTx(a, MSG_DATA) == 1 + RM_MAX_RETRY_ATTEMPTS);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_FAILED);
    CHECK(sim[a].router->getPendingDeliveryCount() == 0);
    // First A asked the way (nobody answered), then flooded the message.
    // Every retry has the same message ID but a new on-air sequence number.
    std::vector<MessagePacket> data;
    for (auto& p : sim[a].transmitted) if (p.header.messageType == MSG_DATA) data.push_back(p);
    CHECK(sim.countTx(a, MSG_ROUTE_REQUEST) == 1 && sim[a].transmitted[0].header.messageType == MSG_ROUTE_REQUEST);
    CHECK(data.size() >= 2 && data[0].header.messageId == data[1].header.messageId &&
          data[0].header.sequenceNumber != data[1].header.sequenceNumber);
    CHECK(data.size() >= 2 && !(data[0].header.routingFlags & ROUTE_RETRY) && (data[1].header.routingFlags & ROUTE_RETRY));
}

static void testLostAckRetriedAndShownOnce() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);

    sim[a].router->sendDirectMessage(sim[b].address, "stize li?");
    // B can hear A, but A can't hear B for a while: the first ACK is lost
    sim.links.erase({b, a});
    sim.run(32000);   // A first asks the way and waits for an answer it can't hear
    CHECK(sim[b].inbox.size() == 1);
    CHECK(sim[a].deliveries.empty());
    sim.links.insert({b, a});
    sim.run(60000);

    CHECK(sim[b].inbox.size() == 1);                  // the retry is not shown twice
    CHECK(sim.countTx(b, MSG_ACK) >= 2);              // ...but it is ACKed again
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_DELIVERED);
}

static void testHopLimit() {
    // Chain of 5 with an announce (max 2 hops): only the first 3 nodes hear it
    Sim sim;
    int n[5];
    const char* names[5] = {"n0", "n1", "n2", "n3", "n4"};
    for (int i = 0; i < 5; i++) n[i] = sim.add(names[i], "lanac", (uint8_t)(10 + i));
    for (int i = 0; i < 4; i++) sim.link(n[i], n[i + 1]);

    sim[n[0]].router->sendAnnounce();
    sim.run(20000);
    CHECK(sim[n[1]].router->findRoute(sim[n[0]].address) != nullptr);
    CHECK(sim[n[2]].router->findRoute(sim[n[0]].address) != nullptr);
    RoutingEntry* r2 = sim[n[2]].router->findRoute(sim[n[0]].address);
    CHECK(r2 && r2->hopCount == 2);
    CHECK(sim[n[3]].router->findRoute(sim[n[0]].address) == nullptr);
    CHECK(sim.countTx(n[2], MSG_HEARTBEAT) == 0);
}

static void testChannelBusyBackoff() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim.channelBusy = true;
    sim[a].router->sendPublicMessage("cekam red");
    sim.run(1500);
    CHECK(sim[b].inbox.empty());
    CHECK(sim[a].router->getTxQueueSize() == 1);   // still waiting, not lost
    sim.channelBusy = false;
    sim.run(5000);
    CHECK(sim[b].inbox.size() == 1);
}

static void testDutyCycleHoldsQueue() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim[a].router->setSpreadingFactor(12);   // slowest setting: long airtime per packet
    // Fill most of A's hourly budget with long public messages
    String longText(std::string(150, 'x'));
    int accepted = 0;
    for (int i = 0; i < 60; i++) {
        if (sim[a].router->sendPublicMessage(longText)) accepted++;
        sim.run(1000);
    }
    NetworkStats s = sim[a].router->getNetworkStats();
    CHECK(s.airtimeUsedMs <= RM_DUTY_CYCLE_WINDOW_MS * RM_DUTY_CYCLE_PERCENT / 100);
    CHECK(s.networkLoad >= 90);
    CHECK(sim[a].router->getTxQueueSize() > 0);    // the rest waits for budget
}

static void testRefusesBadMessages() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    size_t max = sim[a].router->maxMessageLength(sim[b].address);
    CHECK(sim[a].router->sendDirectMessage(sim[b].address, String(std::string(max + 1, 'x'))) == 0);
    CHECK(sim[a].router->sendDirectMessage(sim[b].address, String(std::string(max, 'x'))) != 0);
    CHECK(sim[a].router->sendDirectMessage(sim[a].address, "sebi") == 0);
    CHECK(sim[a].router->sendDirectMessage(sim[b].address, "") == 0);
}

static void testKnownNodesList() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);
    sim[b].router->setOwnStatus(NODE_STATIONARY);    // announces itself
    sim.run(5000);
    sim[c].router->sendPublicMessage("ja sam Ceca");
    sim.run(10000);

    std::vector<KnownNode> nodes = sim[a].router->getKnownNodes();
    CHECK(nodes.size() == 2);
    bool sawB = false, sawC = false;
    for (auto& n : nodes) {
        if (n.address.getFullAddress() == "bora@beograd") { sawB = true; CHECK(n.hops == 1 && n.status == NODE_STATIONARY); }
        if (n.address.getFullAddress() == "ceca@zemun") { sawC = true; CHECK(n.hops == 2); }
    }
    CHECK(sawB && sawC);
    CHECK(sim[a].router->isStationaryHub(sim[b].address));
}

static void testInbox() {
    RealMeshInbox box(0xBEEF, 3);
    CHECK(box.lastSeq() == 0);
    uint32_t seq; String json; size_t remaining; bool missed;
    CHECK(!box.next(0, seq, json, remaining, missed));
    for (int i = 0; i < 2; i++) {
        uint32_t s = box.reserveSeq();
        box.push(s, String("{\"n\":") + String(i) + "}");
    }
    CHECK(box.lastSeq() == 2);
    CHECK(box.next(0, seq, json, remaining, missed));
    CHECK(seq == 1 && remaining == 1 && !missed && json == "{\"n\":0}");
    CHECK(box.next(1, seq, json, remaining, missed));
    CHECK(seq == 2 && remaining == 0);
    CHECK(!box.next(2, seq, json, remaining, missed));
    // Two more push the oldest out (capacity 3)
    for (int i = 2; i < 4; i++) {
        uint32_t s = box.reserveSeq();
        box.push(s, String("{\"n\":") + String(i) + "}");
    }
    CHECK(box.size() == 3 && box.oldestSeq() == 2);
    CHECK(box.next(0, seq, json, remaining, missed));
    CHECK(seq == 2 && remaining == 2 && !missed);   // app that never asked: nothing "missed"
    CHECK(box.next(1, seq, json, remaining, missed));
    CHECK(seq == 2 && !missed);
    RealMeshInbox small(1, 2);
    for (int i = 0; i < 5; i++) small.push(small.reserveSeq(), "{}");
    CHECK(small.next(1, seq, json, remaining, missed));
    CHECK(seq == 4 && missed);                     // 2 and 3 were lost
}

static void testFrames() {
    std::vector<String> one = realMeshFrames("{\"a\":1}", 20);
    CHECK(one.size() == 1 && one[0] == "{\"a\":1}");
    std::string longJson = "{\"message\":\"";
    for (int i = 0; i < 300; i++) longJson += (char)('a' + i % 26);
    longJson += "\"}";
    std::vector<String> frames = realMeshFrames(String(longJson), 100);
    CHECK(frames.size() > 1);
    std::string joined;
    bool fits = true;
    for (size_t i = 0; i < frames.size(); i++) {
        std::string f = frames[i].c_str();
        if (f.size() > 100) fits = false;
        std::string expectHead = "~" + std::to_string(i + 1) + "/" + std::to_string(frames.size()) + "|";
        CHECK(f.compare(0, expectHead.size(), expectHead) == 0);
        joined += f.substr(expectHead.size());
    }
    CHECK(fits);
    CHECK(joined == longJson);
}

static void testEmergencyRepeatsShownOnce() {
    // A - B - C. The SOS goes out three times; everyone shows it once,
    // and B passes on every copy so a node that missed one gets the next.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "beograd", 3);
    sim.link(a, b); sim.link(b, c);

    CHECK(sim[a].router->sendEmergencyMessage("SOS test", 2) != 0);
    sim.run(5000);
    CHECK(sim[c].inbox.size() == 1);
    sim.run(2 * RM_SOS_REPEAT_INTERVAL_MS + 10000);
    CHECK(sim.countTx(a, MSG_DATA) == 3);
    CHECK(sim.countTx(b, MSG_DATA) == 3);
    CHECK(sim[b].inbox.size() == 1);
    CHECK(sim[c].inbox.size() == 1);
    sim.run(3 * RM_SOS_REPEAT_INTERVAL_MS);
    CHECK(sim.countTx(a, MSG_DATA) == 3);   // stops after the repeats
}

static void testTraceroute() {
    // A - B - C - D in a line: the trace shows B, C, D on the way there and
    // C, B, A on the way back, each with the signal it heard
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(c, d);

    struct Result { uint32_t id; bool ok; std::vector<TraceHop> fwd, back; };
    std::vector<Result> results;
    sim[a].router->setTraceCallback([&](uint32_t id, const NodeAddress&, bool ok,
                                        const std::vector<TraceHop>& f, const std::vector<TraceHop>& bk) {
        results.push_back({id, ok, f, bk});
    });

    uint32_t id = sim[a].router->sendTrace(sim[d].address);
    CHECK(id != 0);
    sim.run(60000);
    CHECK(results.size() == 1);
    if (results.size() == 1) {
        const Result& r = results[0];
        CHECK(r.id == id && r.ok);
        CHECK(r.fwd.size() == 3);
        CHECK(r.back.size() == 3);
        if (r.fwd.size() == 3 && r.back.size() == 3) {
            CHECK(r.fwd[0].id == RealMeshRouter::shortId(sim[b].address));
            CHECK(r.fwd[1].id == RealMeshRouter::shortId(sim[c].address));
            CHECK(r.fwd[2].id == RealMeshRouter::shortId(sim[d].address));
            CHECK(r.back[0].id == RealMeshRouter::shortId(sim[c].address));
            CHECK(r.back[2].id == RealMeshRouter::shortId(sim[a].address));
            CHECK(r.fwd[0].rssi == -100 && r.fwd[0].snr == -5.0f);
        }
    }
    CHECK(sim[a].router->getPendingTraceCount() == 0);
    CHECK(sim[d].inbox.empty());   // a trace is not a message
    // A can name the relays it saw
    CHECK(sim[a].router->addressForShortId(RealMeshRouter::shortId(sim[d].address)).getFullAddress() == "deki@zemun");

    // A node that can't be reached: the trace times out once
    int e = sim.add("eva", "novisad", 5);
    sim[e].online = false;
    uint32_t lost = sim[a].router->sendTrace(sim[e].address);
    CHECK(lost != 0);
    sim.run(120000);
    CHECK(results.size() == 2 && results[1].id == lost && !results[1].ok && results[1].fwd.empty());
    CHECK(sim[a].router->getPendingTraceCount() == 0);
}

static void testBattery() {
    CHECK(lipoPercentFromMv(4300) == 100);
    CHECK(lipoPercentFromMv(4200) == 100);
    CHECK(lipoPercentFromMv(3800) == 50);
    CHECK(lipoPercentFromMv(3775) == 45);
    CHECK(lipoPercentFromMv(3300) == 0);
    CHECK(lipoPercentFromMv(3000) == 0);
    uint8_t last = 100;
    bool falling = true;
    for (uint32_t mv = 4200; mv >= 3300; mv -= 10) {
        uint8_t p = lipoPercentFromMv(mv);
        if (p > last) falling = false;
        last = p;
    }
    CHECK(falling);

    // Warnings: low at 20%, critical at 8%, cleared only 5% above
    BatteryLevel level = BATTERY_OK;
    level = nextBatteryLevel(level, 21); CHECK(level == BATTERY_OK);
    level = nextBatteryLevel(level, 20); CHECK(level == BATTERY_LOW);
    level = nextBatteryLevel(level, 23); CHECK(level == BATTERY_LOW);
    level = nextBatteryLevel(level, 8);  CHECK(level == BATTERY_CRITICAL);
    level = nextBatteryLevel(level, 12); CHECK(level == BATTERY_CRITICAL);
    level = nextBatteryLevel(level, 14); CHECK(level == BATTERY_LOW);
    level = nextBatteryLevel(level, 26); CHECK(level == BATTERY_OK);

    BatteryFilter filter;
    CHECK(filter.add(4000) == 4000);
    CHECK(filter.add(3600) == 3900);
    for (int i = 0; i < 40; i++) filter.add(3600);
    CHECK(filter.value() >= 3600 && filter.value() <= 3602);
}

static void testRangeTest() {
    RealMeshRangeTest t;
    CHECK(!t.active());
    t.start("deki@zemun", 3, 1000, 5000);   // interval clamps to the 10 s minimum
    CHECK(t.active());
    CHECK(t.intervalMs() == RealMeshRangeTest::MIN_INTERVAL_MS);
    CHECK(t.due(5000));
    CHECK(t.probeStarted(11, 5000) == 1);
    CHECK(!t.due(5000));
    CHECK(!t.due(14999));
    CHECK(t.due(15000));
    t.probeStarted(0, 15000);               // could not be sent: lost
    CHECK(t.stats().sent == 1);
    CHECK(t.owns(11));
    CHECK(!t.owns(12));
    CHECK(t.probeFinished(11, true, -90, 5.0f));
    CHECK(!t.probeFinished(11, true, -90, 5.0f));   // only once
    t.probeStarted(12, 25000);
    CHECK(!t.due(40000));                   // all three started
    CHECK(!t.finished());
    t.probeFinished(12, true, -110, -3.0f);
    CHECK(t.finished());
    CHECK(t.stats().sent == 3);
    CHECK(t.stats().answered == 2);
    CHECK(t.stats().lossPercent() == 33);
    CHECK(t.stats().minRssi == -110);
    CHECK(t.stats().maxRssi == -90);
    CHECK(t.stats().avgRssi() == -100);
    CHECK(t.stats().avgSnr() > 0.9f && t.stats().avgSnr() < 1.1f);
    t.stop();
    CHECK(!t.active());
    t.start("a@b", 500, 9999999, 0);
    CHECK(t.count() == RealMeshRangeTest::MAX_COUNT);
    CHECK(t.intervalMs() == RealMeshRangeTest::MAX_INTERVAL_MS);
}

static void testBlePin() {
    CHECK(isValidBlePin(100000));
    CHECK(isValidBlePin(999999));
    CHECK(!isValidBlePin(99999));
    CHECK(!isValidBlePin(1000000));
    CHECK(!isValidBlePin(0));
    uint32_t samples[] = {0u, 1u, 899999u, 900000u, 0xFFFFFFFFu, 123456789u};
    for (uint32_t r : samples) {
        CHECK(isValidBlePin(blePinFromRandom(r)));
    }
}

// ---------------------------------------------------------------------------
// Long messages in parts
// ---------------------------------------------------------------------------

static void testSplitAndReassemble() {
    std::string text;
    for (int i = 0; i < 380; i++) text += (char)('a' + i % 26);
    std::vector<String> parts = RealMeshSegment::split(String(text), 180);
    CHECK(parts.size() == 3);
    size_t total = 0;
    for (auto& p : parts) { CHECK(p.length() <= 180); total += p.length(); }
    CHECK(total == text.size());
    CHECK(RealMeshSegment::split(String(std::string(100, 'x')), 180).empty());   // fits one packet
    CHECK(RealMeshSegment::split(String(std::string(2000, 'x')), 180).empty());  // too many parts

    uint8_t header[4] = {0, 0, 0, 'x'};
    RealMeshSegment::writeHeader(header, 0xBEEF, 2, 3);
    uint16_t group; uint8_t index, count;
    CHECK(RealMeshSegment::readHeader(header, 4, group, index, count));
    CHECK(group == 0xBEEF && index == 2 && count == 3);
    CHECK(!RealMeshSegment::readHeader(header, 3, group, index, count));  // no text

    // Parts arrive out of order, one twice; the text comes out once, whole
    RealMeshReassembler r;
    RealMeshReassembler::Result out;
    CHECK(!r.add("ana", 7, 2, 3, parts[2], 30, 0, out));
    CHECK(!r.add("ana", 7, 0, 3, parts[0], 10, 10, out));
    CHECK(!r.add("ana", 7, 0, 3, parts[0], 10, 20, out));
    CHECK(!r.add("bora", 7, 1, 3, parts[1], 99, 30, out));   // same group, other sender
    CHECK(r.add("ana", 7, 1, 3, parts[1], 20, 40, out));
    CHECK(out.text == String(text) && out.firstMessageId == 10);
    CHECK(r.pendingCount() == 1);
    // A message that never finishes is forgotten
    CHECK(!r.add("ceca", 1, 0, 2, "x", 5, 50, out));
    CHECK(!r.add("deki", 1, 0, 2, "y", 6, 50 + RM_SEGMENT_TIMEOUT_MS + 1, out));
    CHECK(r.pendingCount() == 1);
}

static void testLongDirectMessage() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);

    size_t single = sim[a].router->singlePacketLength(sim[c].address);
    CHECK(sim[a].router->maxMessageLength(sim[c].address) == RM_MAX_MESSAGE_LENGTH);
    std::string text;
    for (int i = 0; i < RM_MAX_MESSAGE_LENGTH; i++) text += (char)('A' + i % 23);
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, String(text));
    CHECK(id != 0);
    sim.run(60000);
    CHECK(sim.countTx(a, MSG_DATA) == (RM_MAX_MESSAGE_LENGTH + single - 4) / (single - 3));
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == String(text));
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    CHECK(sim[a].router->getPendingDeliveryCount() == 0);
    CHECK(sim[a].router->sendDirectMessage(sim[c].address, String(text + "!")) == 0);  // too long

    // Long text on "svet"
    CHECK(sim[a].router->sendPublicMessage(String(text.substr(0, 300))) != 0);
    sim.run(30000);
    CHECK(sim[c].inbox.size() == 2 && sim[c].inbox[1].text == String(text.substr(0, 300)) &&
          sim[c].inbox[1].broadcast);
    CHECK(sim[b].inbox.size() == 1);

    // Receiver gone: the long message fails once, not once per part
    sim[c].online = false;
    sim[a].deliveries.clear();
    sim[a].router->sendDirectMessage(sim[c].address, String(text));
    sim.run(10 * 60 * 1000);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_FAILED);
    CHECK(sim[a].router->getPendingDeliveryCount() == 0);
}

// ---------------------------------------------------------------------------
// Encrypted direct messages
// ---------------------------------------------------------------------------

static std::vector<uint8_t> fromHex(const char* hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        unsigned v;
        sscanf(hex + i, "%2x", &v);
        out.push_back((uint8_t)v);
    }
    return out;
}

static void testCryptoVectors() {
    // RFC 7748 section 6.1
    auto alicePriv = fromHex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    auto alicePub = fromHex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    auto bobPriv = fromHex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    auto bobPub = fromHex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    auto shared = fromHex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    uint8_t out[32];
    CHECK(RealMeshCrypto::publicKey(alicePriv.data(), out) && memcmp(out, alicePub.data(), 32) == 0);
    CHECK(RealMeshCrypto::publicKey(bobPriv.data(), out) && memcmp(out, bobPub.data(), 32) == 0);
    CHECK(RealMeshCrypto::sharedSecret(alicePriv.data(), bobPub.data(), out) && memcmp(out, shared.data(), 32) == 0);
    CHECK(RealMeshCrypto::sharedSecret(bobPriv.data(), alicePub.data(), out) && memcmp(out, shared.data(), 32) == 0);
    uint8_t zero[32] = {0};
    CHECK(!RealMeshCrypto::sharedSecret(alicePriv.data(), zero, out));   // bad peer key

    // SHA-256("abc")
    RealMeshCrypto::sha256((const uint8_t*)"abc", 3, out);
    CHECK(memcmp(out, fromHex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad").data(), 32) == 0);

    // AES-128-CCM, 13-byte nonce, 8-byte tag: RFC 3610 packet vector #2
    auto key = fromHex("C0C1C2C3C4C5C6C7C8C9CACBCCCDCECF");
    auto nonce = fromHex("00000004030201A0A1A2A3A4A5");
    auto aad = fromHex("0001020304050607");
    auto plain = fromHex("08090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
    auto expected = fromHex("72C91A36E135F8CF291CA894085C87E3CC15C439C9E43A3BA091D56E10400916");
    std::vector<uint8_t> sealed(plain.size() + 8);
    CHECK(RealMeshCrypto::seal(key.data(), nonce.data(), aad.data(), aad.size(), plain.data(), plain.size(), sealed.data()));
    CHECK(sealed == expected);
    std::vector<uint8_t> back(plain.size());
    CHECK(RealMeshCrypto::open(key.data(), nonce.data(), aad.data(), aad.size(), sealed.data(), plain.size(), back.data()));
    CHECK(back == plain);
    sealed[3] ^= 1;
    CHECK(!RealMeshCrypto::open(key.data(), nonce.data(), aad.data(), aad.size(), sealed.data(), plain.size(), back.data()));
}

static void testKeysSealOpen() {
    NodeAddress a = makeNode("ana", "beograd", 1), b = makeNode("bora", "beograd", 2);
    NodeAddress mallory = makeNode("bora", "beograd", 2);   // same name and UUID as Bora
    RealMeshKeys ka, kb, km;
    CHECK(ka.begin() && kb.begin() && km.begin());
    CHECK(ka.learn(b, kb.ownPublic()) == RealMeshKeys::KEY_NEW);
    CHECK(kb.learn(a, ka.ownPublic()) == RealMeshKeys::KEY_NEW);
    CHECK(ka.learn(b, kb.ownPublic()) == RealMeshKeys::KEY_SAME);
    CHECK(ka.learn(mallory, km.ownPublic()) == RealMeshKeys::KEY_CHANGED);   // pinned
    CHECK(ka.pairCode(b) == kb.pairCode(a) && ka.pairCode(b).length() == 14);
    CHECK(RealMeshKeys::fingerprint(ka.ownPublic()) != RealMeshKeys::fingerprint(kb.ownPublic()));

    MessagePacket p = RealMeshPacket::createDataPacket(a, b, "tajna poruka", PRIORITY_DIRECT, true);
    size_t n = ka.seal(p, p.payload, p.header.payloadLength, RM_MAX_PAYLOAD_SIZE);
    CHECK(n == 12 + RealMeshKeys::OVERHEAD);
    CHECK(memmem(p.payload, n, "tajna", 5) == nullptr);
    p.header.payloadLength = (uint8_t)n;

    // Goes over the air and is read on the other side
    MessagePacket q;
    CHECK(RealMeshPacket::deserialize(RealMeshPacket::serialize(p), q));
    MessagePacket r = q;
    int plain = kb.open(r, r.payload, r.header.payloadLength);
    CHECK(plain == 12 && memcmp(r.payload, "tajna poruka", 12) == 0);

    // Someone else's key can't read it; changed bytes or addresses are caught
    RealMeshKeys kc;
    kc.begin();
    kc.learn(a, ka.ownPublic());
    r = q;
    CHECK(kc.open(r, r.payload, r.header.payloadLength) < 0);
    r = q;
    r.payload[6] ^= 0x20;
    CHECK(kb.open(r, r.payload, r.header.payloadLength) < 0);
    r = q;
    r.destination.nodeId = "ceca";
    CHECK(kb.open(r, r.payload, r.header.payloadLength) < 0);
    r = q;
    r.header.messageId ^= 1;
    CHECK(kb.open(r, r.payload, r.header.payloadLength) < 0);

    // Keys survive a restart
    std::vector<uint8_t> saved = kb.savePeers();
    RealMeshKeys kb2;
    kb2.begin(kb.ownPrivate());
    kb2.loadPeers(saved.data(), saved.size());
    r = q;
    CHECK(kb2.open(r, r.payload, r.header.payloadLength) == 12);
    CHECK(kb2.forget(a) && !kb2.hasKey(a));
}

static bool airContains(SimNode& n, const char* text) {
    for (auto& p : n.transmitted) {
        if (memmem(p.payload, p.header.payloadLength, text, strlen(text))) return true;
    }
    return false;
}

static void testEncryptedDirectMessage() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);

    // A doesn't know C's key: it asks, C answers, then the message goes
    NodeAddress typed;                 // what the user typed: no UUID
    typed.nodeId = "ceca"; typed.subdomain = "zemun";
    uint32_t id = sim[a].router->sendDirectMessage(typed, "samo za Cecu", true);
    CHECK(id != 0 && sim[a].router->getWaitingForKeyCount() == 1);
    sim.run(30000);
    CHECK(sim[a].router->getWaitingForKeyCount() == 0);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "samo za Cecu");
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    CHECK(!airContains(sim[a], "Cecu") && !airContains(sim[b], "Cecu"));   // B relayed it unreadable
    CHECK(sim[a].keys.hasKey(sim[c].address) && sim[c].keys.hasKey(sim[a].address));
    CHECK(!sim[b].keys.hasKey(sim[a].address));
    CHECK(sim[a].keys.pairCode(sim[c].address) == sim[c].keys.pairCode(sim[a].address));

    // Second message: no key exchange, and a long one in parts
    size_t keyPackets = sim.countTx(a, MSG_KEY_REQUEST);
    std::string longText(350, 'z');
    uint32_t id2 = sim[a].router->sendDirectMessage(typed, String(longText), true);
    sim.run(60000);
    CHECK(sim.countTx(a, MSG_KEY_REQUEST) == keyPackets);
    CHECK(sim[c].inbox.size() == 2 && sim[c].inbox[1].text == String(longText));
    CHECK(sim[a].deliveries.size() == 2 && sim[a].deliveries[1].first == id2 &&
          sim[a].deliveries[1].second == DELIVERY_DELIVERED);

    // C answers encrypted too, without asking for a key
    sim[c].router->sendDirectMessage(sim[a].address, "vidim", true);
    sim.run(20000);
    CHECK(sim.countTx(c, MSG_KEY_REQUEST) == 0);
    CHECK(sim[a].inbox.size() == 1 && sim[a].inbox[0].text == "vidim");
}

static void testEncryptionNoAnswerAndChangedKey() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim[b].online = false;
    uint32_t id = sim[a].router->sendDirectMessage(sim[b].address, "ima li koga", true);
    sim.run(3 * RM_KEY_WAIT_MS);
    CHECK(sim.countTx(a, MSG_KEY_REQUEST) == RM_KEY_REQUESTS);
    CHECK(sim.countTx(a, MSG_DATA) == 0);                 // never sent unencrypted
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_FAILED);
    CHECK(!sim[a].keyEvents.empty() && sim[a].keyEvents.back().second == RealMeshRouter::KEY_NO_ANSWER);

    // B comes back with a new key (as after a factory reset): A refuses it
    // until the owner forgets the old one
    sim[b].online = true;
    RealMeshKeys old; old.begin();                         // pretend A knew an old key of B
    sim[a].keys.learn(sim[b].address, old.ownPublic());
    sim[a].deliveries.clear();
    sim[a].router->sendDirectMessage(sim[b].address, "zdravo", true);
    sim.run(20000);
    CHECK(sim[b].inbox.empty());                          // sealed for the old key: B can't read it
    CHECK(sim[a].deliveries.empty() || sim[a].deliveries[0].second == DELIVERY_FAILED);
    sim.run(10 * 60 * 1000);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_FAILED);
    // B asked for A's key; A answered, and on B's next request A learned
    // B's real key is different and refused it
    bool changed = false;
    for (auto& e : sim[a].keyEvents) if (e.second == RealMeshRouter::KEY_CHANGED) changed = true;
    CHECK(changed);

    sim[a].keys.forget(sim[b].address);
    sim[a].deliveries.clear();
    sim[a].router->sendDirectMessage(sim[b].address, "sada", true);
    sim.run(30000);
    CHECK(sim[b].inbox.size() == 1 && sim[b].inbox[0].text == "sada");
}

static void testRouteFoundOnDemand() {
    // A - B - C, plus D next to B but off the path. A asks the way with a
    // small packet; only the message itself goes along one path.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(b, d);

    NodeAddress typed = sim[c].address;
    memset(typed.uuid.bytes, 0, RM_UUID_LENGTH);   // the user typed only the name
    uint32_t id = sim[a].router->sendDirectMessage(typed, "putem na zahtev");
    CHECK(id != 0);
    CHECK(sim[a].router->getWaitingForRouteCount() == 1);
    sim.run(20000);

    CHECK(sim.countTx(a, MSG_ROUTE_REQUEST) == 1);
    CHECK(sim.countTx(c, MSG_ROUTE_REPLY) == 1);
    CHECK(sim[a].router->getWaitingForRouteCount() == 0);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "putem na zahtev");
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    CHECK(sim.countTx(d, MSG_DATA) == 0);          // D only saw the request
    size_t dataFromA = 0;
    for (auto& p : sim[a].transmitted) {
        if (p.header.messageType != MSG_DATA) continue;
        dataFromA++;
        CHECK(p.header.routingFlags & ROUTE_DIRECT);
    }
    CHECK(dataFromA == 1);
    RoutingEntry* route = sim[a].router->findRoute(sim[c].address);
    CHECK(route && route->hopCount == 2);
}

static void testBackboneAnswersForNode() {
    // A - K - C. K is a backbone node that heard C a moment ago, so it
    // answers for C and the request goes no farther.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    CHECK(sim[a].router->backboneNearby());
    CHECK(!sim[k].router->backboneNearby() || sim[k].router->isBackbone());
    sim[k].router->addRoute(sim[c].address, sim[c].address, 1);
    sim[a].transmitted.clear(); sim[k].transmitted.clear(); sim[c].transmitted.clear();

    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "kula zna put");
    sim.run(20000);

    CHECK(sim.countTx(k, MSG_ROUTE_REPLY) == 1);
    CHECK(sim.countTx(k, MSG_ROUTE_REQUEST) == 0);   // not passed on
    CHECK(sim.countTx(c, MSG_ROUTE_REPLY) == 0);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    RoutingEntry* route = sim[a].router->findRoute(sim[c].address);
    CHECK(route && route->hopCount == 2 && route->nextHopId == RealMeshRouter::shortId(sim[k].address));
    CHECK(sim[a].router->getBackboneNeighbours().size() == 1);
}

// ---------------------------------------------------------------------------
// Public channel history on backbone nodes
// ---------------------------------------------------------------------------

static size_t countText(SimNode& n, const String& text) {
    size_t k = 0;
    for (auto& m : n.inbox) if (m.text == text) k++;
    return k;
}

static void testHistoryReplayForReturningClient() {
    // C is away for 35 minutes and misses three public messages. When it
    // hears the backbone node K again, it asks, and K sends it the three it
    // missed (marked as late), and nothing it already had. B, who heard
    // everything live, gets nothing twice.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2);
    int b = sim.add("bora", "beograd", 3), c = sim.add("ceca", "beograd", 4);
    sim.link(a, k); sim.link(k, b); sim.link(k, c); sim.link(b, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    CHECK(sim[c].router->backboneNearby());
    sim.run(120000);                      // the start-up asks are over

    uint32_t asked = sim[c].router->getNetworkStats().historyRequests;
    sim[c].online = false;
    for (int i = 0; i < 3; i++) {
        sim[a].router->sendPublicMessage(String("dok te nije bilo ") + String(i));
        sim.run(5 * 60 * 1000);
    }
    sim.run(25 * 60 * 1000);
    CHECK(sim[c].inbox.empty());
    sim[c].online = true;
    sim[a].router->sendPublicMessage("evo me opet");
    sim.run(60000);

    CHECK(countText(sim[c], "evo me opet") == 1);
    for (int i = 0; i < 3; i++) CHECK(countText(sim[c], String("dok te nije bilo ") + String(i)) == 1);
    CHECK(sim[c].inbox.size() == 4);
    // The replayed ones say how late they are, in the order they were sent
    int late = 0, lastAge = 1 << 30;
    for (size_t i = 0; i < sim[c].inbox.size(); i++) {
        int age = sim[c].inboxAgeMin[i];
        if (age < 0) continue;
        late++;
        CHECK(age >= 25 && age <= 40);
        CHECK(age <= lastAge);
        lastAge = age;
    }
    CHECK(late == 3);
    CHECK(sim[c].router->getNetworkStats().historyRequests == asked + 1);
    CHECK(sim[c].router->getNetworkStats().historyReceived == 3);
    CHECK(sim[k].router->getNetworkStats().historyReplayed == 3);
    // B heard it all live: four messages, once each, nothing replayed to it
    CHECK(sim[b].inbox.size() == 4);
    CHECK(sim[b].router->getNetworkStats().historyReceived == 0);
    for (int age : sim[b].inboxAgeMin) CHECK(age == -1);
}

static void testHistoryByHandOnlyWhatWasMissed() {
    // C misses the first two of four messages, then asks by hand: it gets
    // just those two. Asking again right away is refused (no spam).
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(120000);
    sim[c].online = false;
    sim[a].router->sendPublicMessage("prva");
    sim.run(20000);
    sim[a].router->sendPublicMessage("druga");
    sim.run(20000);
    sim[c].online = true;
    sim[a].router->sendPublicMessage("treca");
    sim.run(20000);
    sim[a].router->sendPublicMessage("cetvrta");
    sim.run(20000);
    CHECK(sim[c].inbox.size() == 2);

    CHECK(sim[c].router->requestHistory(true));
    CHECK(!sim[c].router->requestHistory(true));   // too soon: no spam
    sim.run(30000);
    CHECK(sim[c].inbox.size() == 4);
    CHECK(countText(sim[c], "prva") == 1 && countText(sim[c], "druga") == 1);
    CHECK(sim[k].router->getNetworkStats().historyReplayed == 2);
    // A backbone node never asks
    CHECK(!sim[k].router->requestHistory(true));
}

static void testHistoryOldMessagesNotReplayed() {
    // Messages older than the history limit stay away
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(120000);
    sim[c].online = false;
    sim[a].router->sendPublicMessage("staro");
    sim.run(RM_HISTORY_MAX_AGE_MS + 60000);
    sim[a].router->sendPublicMessage("novo");
    sim.run(20000);
    sim[c].online = true;
    sim[a].router->sendPublicMessage("sad");
    sim.run(60000);
    CHECK(countText(sim[c], "staro") == 0);
    CHECK(countText(sim[c], "novo") == 1);
    CHECK(countText(sim[c], "sad") == 1);
}

static void testHistoryBroadcastAskAnsweredOnce() {
    // A node that has just started and knows no backbone node asks any in
    // range. Two backbone nodes hear it; one answers, the other hears that
    // and keeps quiet.
    for (int seed = 0; seed < 4; seed++) {
        Sim sim;
        sim.rngState = 3 + seed * 6007;
        int a = sim.add("ana", "beograd", 1), k1 = sim.add("kula", "beograd", 2);
        int k2 = sim.add("toranj", "beograd", 3), n = sim.add("nova", "beograd", 4);
        sim.link(a, k1); sim.link(a, k2); sim.link(k1, k2);
        sim[k1].router->setOwnStatus(NODE_STATIONARY);
        sim[k2].router->setOwnStatus(NODE_STATIONARY);
        sim.run(3000);
        sim[a].router->sendPublicMessage("jutro");
        sim.run(10000);
        sim[a].router->sendPublicMessage("podne");
        sim.run(10000);
        // N comes into range now, before its first question
        sim.link(n, k1); sim.link(n, k2);
        sim.run(150000);
        CHECK(sim[n].inbox.size() == 2);
        CHECK(sim[n].router->getNetworkStats().historyRequests == 1);
        uint32_t replayed = sim[k1].router->getNetworkStats().historyReplayed +
                            sim[k2].router->getNetworkStats().historyReplayed;
        size_t replayTx = 0;
        for (int kk : {k1, k2})
            for (auto& p : sim[kk].transmitted)
                if (p.header.routingFlags & ROUTE_HISTORY) replayTx++;
        CHECK(replayed >= 2);
        CHECK(replayTx <= 3);    // at most one extra, before the second heard the first
    }
}

static void testClientLeavesFloodsToBackbone() {
    // A reaches C through K (backbone) or D (client). D leaves the first
    // try to K. When K is switched off, the retries still go through D.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2);
    int d = sim.add("deki", "beograd", 3), c = sim.add("ceca", "zemun", 4);
    sim.link(a, k); sim.link(a, d); sim.link(k, d); sim.link(k, c); sim.link(d, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    CHECK(sim[d].router->backboneNearby());

    sim[a].router->sendDirectMessage(sim[c].address, "preko kule");
    sim.run(30000);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim.countTx(d, MSG_ROUTE_REQUEST) == 0);
    CHECK(sim[d].router->getNetworkStats().relaysLeftToBackbone >= 1);

    // Public messages: K goes first, D hears it and keeps quiet
    sim[a].router->sendPublicMessage("svima");
    sim.run(15000);
    CHECK(sim[c].inbox.size() == 2);
    CHECK(sim.countTx(k, MSG_DATA) >= 2 && sim.countTx(d, MSG_DATA) == 0);

    // K goes off. A's route through K fails; the retries reach C through D.
    sim[k].online = false;
    sim[a].transmitted.clear();
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "kula ne radi");
    sim.run(5 * 60 * 1000);
    CHECK(sim[c].inbox.size() == 3 && sim[c].inbox[2].text == "kula ne radi");
    bool delivered = false;
    for (auto& r : sim[a].deliveries) if (r.first == id && r.second == DELIVERY_DELIVERED) delivered = true;
    CHECK(delivered);
    CHECK(sim.countTx(d, MSG_DATA) >= 1);

    // An SOS is relayed by everyone at once
    sim[k].online = true;
    size_t before = sim.countTx(d, MSG_DATA);
    sim[a].router->sendEmergencyMessage("SOS test");
    sim.run(15000);
    CHECK(sim.countTx(d, MSG_DATA) > before || sim.countTx(k, MSG_DATA) > 0);
}


static void testRelayedStatusReportedOnce() {
    // A -> B -> C: A hears B pass its message on, which the app shows as
    // "relayed" before the ACK makes it "delivered".
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "preko");
    sim.run(15000);
    CHECK(sim[a].relayed.size() == 1 && sim[a].relayed[0] == id);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_DELIVERED);

    // A direct neighbour answers without any relay: no "relayed" notice
    sim[a].relayed.clear();
    uint32_t id2 = sim[a].router->sendDirectMessage(sim[b].address, "blizu");
    sim.run(15000);
    CHECK(sim[a].relayed.empty());
    CHECK(sim[a].deliveries.size() == 2 && sim[a].deliveries[1].first == id2 &&
          sim[a].deliveries[1].second == DELIVERY_DELIVERED);

    // C goes away: B still relays (once reported), then the message fails
    sim[c].online = false;
    sim[a].relayed.clear();
    uint32_t id3 = sim[a].router->sendDirectMessage(sim[c].address, "nema");
    sim.run(400000);
    CHECK(sim[a].relayed.size() == 1 && sim[a].relayed[0] == id3);
    CHECK(sim[a].deliveries.size() == 3 && sim[a].deliveries[2].first == id3 &&
          sim[a].deliveries[2].second == DELIVERY_FAILED);
}


static void testRegions() {
    CHECK(regionFromName("EU_868") == REGION_EU_868);
    CHECK(regionFromName("us_915") == REGION_US_915);
    CHECK(regionFromName("MARS") == -1);
    CHECK(regionInfo(REGION_EU_868).dutyPercent == 9 && regionInfo(REGION_EU_868).legalDutyLimit);
    CHECK(regionInfo(REGION_EU_868).frequencyMHz > 869.4f && regionInfo(REGION_EU_868).frequencyMHz < 869.65f);
    CHECK(regionInfo(200).frequencyMHz == regionInfo(REGION_EU_868).frequencyMHz);  // unknown: EU
    CHECK(clampTxPowerToRegion(30, REGION_EU_868) == 22);
    CHECK(clampTxPowerToRegion(10, REGION_EU_868) == 10);

    // The router's airtime budget follows the region
    RealMeshRouter router(makeNode("ana", "beograd", 1));
    CHECK(router.dutyCyclePercent() == RM_DUTY_CYCLE_PERCENT);
    router.setDutyCyclePercent(regionInfo(REGION_US_915).dutyPercent);
    CHECK(router.dutyCyclePercent() == 25);
    RealMeshDutyCycle duty(9, 3600000);
    duty.setPercent(25);
    CHECK(duty.budgetMs() == 900000);
}


static void testPrivateChannels() {
    // A and C share "porodica"; B relays without reading; D has another key
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2),
        c = sim.add("ceca", "zemun", 3), d = sim.add("dule", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(b, d);
    uint8_t key[16], other[16];
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)(i * 7 + 1); other[i] = (uint8_t)(i * 5 + 3); }
    CHECK(sim[a].channels.add("porodica", key));
    CHECK(sim[c].channels.add("porodica", key));
    CHECK(sim[d].channels.add("porodica", other));
    CHECK(!sim[a].channels.add("Porodica!", key));       // name rules

    uint32_t id = sim[a].router->sendChannelMessage("porodica", "vecera u 8");
    CHECK(id != 0);
    sim.run(20000);
    const MessagePacket* sent = nullptr;
    for (const auto& p : sim[a].transmitted) if (p.header.messageType == MSG_DATA) { sent = &p; break; }
    CHECK(sent && (sent->header.routingFlags & ROUTE_CHANNEL));
    // The radio never carries the text
    CHECK(sent && memmem(sent->payload, sent->header.payloadLength, "vecera", 6) == nullptr);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "vecera u 8" && sim[c].inboxChannel[0] == 1);
    CHECK(sim[b].inbox.empty());     // relayed, not read
    CHECK(sim[d].inbox.empty());     // same name, other key
    CHECK(sim.countTx(b, MSG_DATA) >= 1);

    // A long message in parts, still only for the channel
    String longText;
    for (int i = 0; i < 30; i++) longText += "deset slova";
    CHECK(sim[a].router->sendChannelMessage("porodica", longText) != 0);
    sim.run(60000);
    CHECK(sim[c].inbox.size() == 2 && sim[c].inbox[1].text == longText);
    CHECK(sim[d].inbox.empty());

    CHECK(sim[a].router->sendChannelMessage("nepoznat", "x") == 0);

    // Keys as text and storage
    String text = RealMeshChannels::keyToText(key);
    uint8_t back[16];
    CHECK(text.length() == 22 && RealMeshChannels::keyFromText(text, back) && memcmp(back, key, 16) == 0);
    CHECK(!RealMeshChannels::keyFromText("kratko", back));
    RealMeshChannels copy;
    std::vector<uint8_t> blob = sim[a].channels.save();
    copy.load(blob.data(), blob.size());
    CHECK(copy.count() == 1 && copy.at(0).name == "porodica" && memcmp(copy.at(0).key, key, 16) == 0);
    CHECK(copy.remove("porodica") && copy.count() == 0);
}

static void testStoreAndForward() {
    // A - K - C. K is a backbone node; C is switched off when A writes.
    // A gives up, K keeps the message, C comes back later and gets it,
    // and A finally hears that it was delivered.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    // Keys are exchanged while C is around (encrypted messages need them)
    sim[a].router->sendDirectMessage(sim[c].address, "zdravo", true);
    sim.run(30000);
    CHECK(sim[c].inbox.size() == 1 && sim[k].router->getHeldCount() == 0);   // the ACK went past K
    sim[c].inbox.clear();
    sim[a].deliveries.clear();
    sim[c].online = false;
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "javi se kad stignes", true);
    sim.run(400000);
    CHECK(sim[c].inbox.empty());
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].second == DELIVERY_FAILED);
    CHECK(sim[k].router->getHeldCount() >= 1);

    // C is back and says something: K sends the held message
    sim[c].online = true;
    sim[c].router->sendPublicMessage("evo me");
    sim.run(60000);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == "javi se kad stignes");
    CHECK(sim[k].router->getHeldCount() == 0);   // the ACK went past K
    CHECK(sim[a].deliveries.size() == 2 && sim[a].deliveries[1].first == id &&
          sim[a].deliveries[1].second == DELIVERY_DELIVERED);
    CHECK(sim[k].router->getNetworkStats().heldReleased == 1);

    // Client nodes keep nothing
    CHECK(sim[a].router->getHeldCount() == 0);
}

static void testRemoteAdmin() {
    using namespace RealMeshAdmin;
    // Texts: build and split
    String req = buildRequest(4711, "set tx 14");
    CHECK(isAdminText(req) && !isAdminText("zdravo") && !isAdminText(""));
    char kind = 0; uint16_t tag = 0; String body;
    CHECK(parse(req, kind, tag, body) && kind == REQUEST && tag == 4711 && body == "set tx 14");
    String rep = buildReply(4711, "{\"ok\":true}");
    CHECK(parse(rep, kind, tag, body) && kind == REPLY && tag == 4711 && body == "{\"ok\":true}");
    CHECK(!parse("zdravo", kind, tag, body));
    CHECK(!parse(String(PREFIX) + "A0 status", kind, tag, body));       // tag 0 is not used
    CHECK(!parse(String(PREFIX) + "A70000 status", kind, tag, body));   // too big
    CHECK(!parse(String(PREFIX) + "X12 status", kind, tag, body));
    CHECK(!parse(String(PREFIX) + "A12status", kind, tag, body));

    // Admin list
    RealMeshAdminList admins;
    CHECK(admins.add("Ana@Beograd") && admins.contains("ana@beograd") && admins.contains("ANA@beograd"));
    CHECK(!admins.add("bez-majmuna") && !admins.add("@beograd") && !admins.add("ana@") && !admins.add("a b@c"));
    CHECK(admins.add("ana@beograd") && admins.count() == 1);   // no duplicates
    for (int i = 0; i < 10; i++) admins.add("n" + String(i) + "@test");
    CHECK(admins.count() == RealMeshAdminList::MAX_ADMINS);
    RealMeshAdminList copy;
    copy.load(admins.save());
    CHECK(copy.count() == admins.count() && copy.contains("n6@test") && !copy.contains("n7@test"));
    CHECK(copy.remove("ana@beograd") && !copy.contains("ana@beograd") && !copy.remove("ana@beograd"));
    copy.load("");
    CHECK(copy.count() == 0);

    // Block list: own limit, hides chat but never an SOS
    RealMeshBlockList blocked;
    CHECK(blocked.limit() == RealMeshBlockList::MAX_BLOCKED && admins.limit() == RealMeshAdminList::MAX_ADMINS);
    CHECK(blocked.add("Dosadni@Zemun"));
    CHECK(blocked.hides("dosadni@zemun", false));
    CHECK(!blocked.hides("dosadni@zemun", true));
    CHECK(!blocked.hides("ana@beograd", false));
    for (int i = 0; i < 30; i++) blocked.add("b" + String(i) + "@test");
    CHECK(blocked.count() == RealMeshBlockList::MAX_BLOCKED);
    RealMeshBlockList again;
    again.load(blocked.save());
    CHECK(again.count() == RealMeshBlockList::MAX_BLOCKED && again.hides("dosadni@zemun", false));
    CHECK(again.remove("dosadni@zemun") && !again.hides("dosadni@zemun", false));

    // Answers are accepted only from the node asked, with its tag, in time
    RealMeshAdminRequests waiting;
    waiting.remember(10, "toranj@novisad", 1000);
    CHECK(!waiting.take(10, "neko@drugi", 2000));
    CHECK(!waiting.take(11, "toranj@novisad", 2000));
    CHECK(waiting.take(10, "Toranj@NoviSad", 2000));
    CHECK(!waiting.take(10, "toranj@novisad", 2000));     // only once
    waiting.remember(12, "toranj@novisad", 1000);
    CHECK(!waiting.take(12, "toranj@novisad", 1000 + RealMeshAdminRequests::TIMEOUT_MS + 1));

    // A command crosses the mesh encrypted and arrives byte for byte, marked
    // as encrypted (that is what makes the receiving node trust it)
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("toranj", "zemun", 3);
    sim.link(a, b); sim.link(b, c);
    sim[a].router->sendDirectMessage(sim[c].address, req, true);
    sim.run(40000);
    CHECK(sim[c].inbox.size() == 1 && sim[c].inbox[0].text == req && sim[c].inboxEncrypted[0]);
    CHECK(!airContains(sim[b], "set tx"));
}

static void testMqttTopics() {
    using namespace RealMeshMqttTopics;
    CHECK(nodeKey("Ana@Beograd") == "ana_beograd");
    CHECK(nodeKey("kuca-1@novi.sad") == "kuca-1_novi_sad");
    CHECK(topic("realmesh", "ana@beograd", "send") == "realmesh/ana_beograd/send");
    CHECK(isValidPrefix("realmesh"));
    CHECK(isValidPrefix("home-mesh_2"));
    CHECK(!isValidPrefix(""));
    CHECK(!isValidPrefix("a/b"));
    CHECK(!isValidPrefix("mesh#"));
    CHECK(!isValidPrefix("me sh"));
    CHECK(!isValidPrefix("+"));
    CHECK(!isValidPrefix("123456789012345678901234567890123"));
    CHECK(jsonEscape("a\"b\\c\nd") == "a\\\"b\\\\c\\nd");
    CHECK(jsonEscape(String("x\ty")) == "x y");
}

static void testTelemetry() {
    NodeTelemetry t;
    CHECK(t.empty());
    uint8_t buf[RM_TELEMETRY_MAX_BYTES];
    CHECK(RealMeshTelemetry::encode(t, buf, sizeof(buf)) == 0);

    t.setBattery(3912, 68);
    t.setTemperature(-4.26f);
    CHECK(t.setPosition(44.8125449, 20.4612299));
    CHECK(!NodeTelemetry().setPosition(0, 0));
    CHECK(!NodeTelemetry().setPosition(91, 10));
    size_t n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(n == 14);
    CHECK(RealMeshTelemetry::encode(t, buf, 10) == 0);   // doesn't fit: nothing

    NodeTelemetry back;
    CHECK(RealMeshTelemetry::decode(buf, n, back));
    CHECK(back.hasBattery() && back.millivolts == 3912 && back.batteryPercent == 68);
    CHECK(back.hasTemperature() && back.temperatureTenths == -43);
    CHECK(back.hasPosition() && back.latitudeE7 == 448125449 && back.longitudeE7 == 204612299);

    // Cut short: what came before the cut stays
    CHECK(RealMeshTelemetry::decode(buf, 6, back));
    CHECK(back.hasBattery() && back.hasTemperature() && !back.hasPosition());
    CHECK(!RealMeshTelemetry::decode(buf, 2, back));
    // Nonsense values are dropped
    uint8_t bad[] = {RM_TELEMETRY_BATTERY | RM_TELEMETRY_POSITION, 0x10, 0x0F, 150,
                     0xFF, 0xFF, 0xFF, 0x7F, 0, 0, 0, 0};
    CHECK(!RealMeshTelemetry::decode(bad, sizeof(bad), back));

    // Over the air: B and C hear A's announce with its battery and
    // position; D, three hops away, does not (announces go 2 hops)
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(c, d);
    sim[a].router->setTelemetrySource([]() {
        NodeTelemetry own;
        own.setBattery(4011, 82);
        own.setPosition(45.2671, 19.8335);
        return own;
    });
    sim[b].router->sendAnnounce();   // B says nothing about itself
    sim[a].router->sendAnnounce();
    sim.run(30000);
    NodeTelemetry heard;
    uint32_t heardMs = 0;
    CHECK(sim[b].router->getTelemetry(sim[a].address, heard, heardMs));
    CHECK(heard.hasBattery() && heard.batteryPercent == 82 && heard.hasPosition());
    CHECK(heard.latitudeE7 == 452671000 && heard.longitudeE7 == 198335000);
    CHECK(sim[c].router->getTelemetry(sim[a].address, heard, heardMs));
    CHECK(!sim[d].router->getTelemetry(sim[a].address, heard, heardMs));
    CHECK(!sim[a].router->getTelemetry(sim[b].address, heard, heardMs));
    CHECK(sim[c].router->getHeardTelemetry().size() == 1);
}

#include "test_stress.h"
#include "test_v07.h"
#include "test_v08.h"
#include "test_v09.h"
#include "test_v10.h"
#include "test_v11.h"
#include "test_v12.h"
#include "test_v13.h"
#include "test_v14.h"
#include "test_v15.h"
#include "test_v16.h"
#include "test_v100.h"

static void testNoiseFloor() {
    RealMeshNoiseFloor nf;
    CHECK(!nf.known() && nf.floor() == 0.0f);
    nf.add(5.0f); nf.add(-200.0f);           // impossible readings
    CHECK(nf.count() == 0);
    // A quiet channel around -120 dBm, with packets caught in a third of
    // the readings: the floor stays near the quiet level
    for (int i = 0; i < 40; i++) nf.add(i % 3 == 0 ? -80.0f : -120.0f - (float)(i % 4));
    CHECK(nf.known() && nf.count() == RealMeshNoiseFloor::SAMPLES);
    CHECK(nf.floor() <= -120.0f && nf.floor() >= -123.0f);
    // The neighbourhood gets noisy: the floor follows within 32 readings
    for (int i = 0; i < 32; i++) nf.add(-100.0f);
    CHECK(nf.floor() == -100.0f);
}

int main() {
    testNoiseFloor();
    // RM_V08_ONLY=1 and RM_V07_ONLY=1 run just that version's tests
    if (getenv("RM_V13_ONLY")) {
        runV13Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V100_ONLY")) {
        runV100Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V16_ONLY")) {
        runV16Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V15_ONLY")) {
        runV15Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V14_ONLY")) {
        runV14Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V12_ONLY")) {
        runV12Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V11_ONLY")) {
        runV11Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V10_ONLY")) {
        runV10Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V09_ONLY")) {
        runV09Tests();
        printf("\n%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V08_ONLY")) {
        runV08Tests();
        printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (getenv("RM_V07_ONLY")) {
        runV07Tests();
        printf("%d checks, %d failures\n", checks, failures);
        return failures == 0 ? 0 : 1;
    }
    // RM_STRESS_ONLY=1 runs just the mesh scenarios on realistic air
    if (getenv("RM_STRESS_ONLY")) {
        runStressTests();
        printf("%d checks, %d failures\n", checks, failures);
        return failures == 0 ? 0 : 1;
    }
    testRoundTrip();
    testRejectsOversizedPayloadLength();
    testCompactWireFormat();
    testUniqueIdsAcrossPacketTypes();
    testSeenCache();
    testChecksumComputedWhenSent();
    testSeededIdsDifferAfterReboot();
    testMessageLengthLimit();
    testAirtime();
    testDutyCycleBudget();
    testTxQueuePriorities();
    testTxQueueLimitsAndCancel();
    testBroadcastAcrossChain();
    testRedundantRelayCancelled();
    testOneRelayIsNotEnoughOnItsOwn();
    testDirectMessageDeliveredAndRouteLearned();
    testRelayedStatusReportedOnce();
    testRegions();
    testPrivateChannels();
    testOnlyChosenNeighbourRelaysDirectPackets();
    testRetriesThenFailure();
    testLostAckRetriedAndShownOnce();
    testHopLimit();
    testChannelBusyBackoff();
    testDutyCycleHoldsQueue();
    testRefusesBadMessages();
    testKnownNodesList();
    testEmergencyRepeatsShownOnce();
    testBattery();
    testTraceroute();
    testInbox();
    testFrames();
    testBlePin();
    testRangeTest();
    testSplitAndReassemble();
    testLongDirectMessage();
    testCryptoVectors();
    testKeysSealOpen();
    testEncryptedDirectMessage();
    testEncryptionNoAnswerAndChangedKey();
    testRouteFoundOnDemand();
    testBackboneAnswersForNode();
    testClientLeavesFloodsToBackbone();
    testHistoryReplayForReturningClient();
    testHistoryByHandOnlyWhatWasMissed();
    testHistoryOldMessagesNotReplayed();
    testHistoryBroadcastAskAnsweredOnce();
    testRemoteAdmin();
    testStoreAndForward();
    testMqttTopics();
    testTelemetry();
    runV07Tests();
    runV08Tests();
    runV09Tests();
    runV10Tests();
    runV11Tests();
    runV12Tests();
    runV13Tests();
    runV14Tests();
    runV15Tests();
    runV16Tests();
    runV100Tests();
    runStressTests();

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
