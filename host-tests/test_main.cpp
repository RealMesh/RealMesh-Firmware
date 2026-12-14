// Host-side tests for RealMesh protocol logic (packet format, duplicate
// detection, flood routing). Runs on a PC with no radio:  ./run.sh
#include "Arduino.h"
#include "RealMeshPacket.h"
#include "RealMeshRouter.h"
#include "RealMeshSeenCache.h"
#include <vector>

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

static void testRejectsOversizedPayloadLength() {
    NodeAddress a = makeNode("dale", "beograd", 1);
    MessagePacket p = RealMeshPacket::createDataPacket(a, NodeAddress{}, "hi");
    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);

    // A corrupt or hostile packet claims a payload larger than our buffer,
    // with a checksum that matches the forged header
    MessageHeader forged = p.header;
    forged.payloadLength = 255;
    forged.checksum = 0;
    forged.checksum = RealMeshPacket::calculateChecksum(forged);
    memcpy(bytes.data(), &forged, sizeof(forged));
    bytes.resize(bytes.size() + 255, 0xAA); // enough trailing bytes to "satisfy" the length

    MessagePacket q;
    CHECK(!RealMeshPacket::deserialize(bytes, q));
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

struct RouterHarness {
    NodeAddress self;
    RealMeshRouter router;
    std::vector<MessagePacket> sent;
    std::vector<MessagePacket> delivered;

    explicit RouterHarness(const NodeAddress& me) : self(me), router(me) {
        router.setCallbacks(
            [this](const MessagePacket& p) { sent.push_back(p); return true; },
            [this](const MessagePacket& p) { delivered.push_back(p); },
            [](const String&) {});
        router.begin();
    }
};

static MessagePacket asFlood(MessagePacket p) {
    p.header.routingFlags = ROUTE_FLOOD;
    p.header.checksum = 0;
    p.header.checksum = RealMeshPacket::calculateChecksum(p.header);
    return p;
}

static void testBroadcastIsDeliveredAndRelayedOnce() {
    NodeAddress me = makeNode("relay", "beograd", 10);
    NodeAddress origin = makeNode("dale", "beograd", 20);
    RouterHarness h(me);

    MessagePacket bc = asFlood(RealMeshPacket::createDataPacket(origin, NodeAddress{}, "svima", PRIORITY_PUBLIC));
    h.router.processIncomingPacket(bc, -80, 5.0f);

    CHECK(h.delivered.size() == 1);
    // Exactly one transmission: the relay, and no ACK for a broadcast
    CHECK(h.sent.size() == 1);
    if (!h.sent.empty()) {
        CHECK(h.sent[0].header.messageType == MSG_DATA);
        CHECK(h.sent[0].header.hopCount == 1);
        CHECK(h.sent[0].source.getFullAddress() == "dale@beograd");
    }

    // The same broadcast relayed to us by another neighbour is ignored
    MessagePacket copy = bc;
    copy.header.hopCount = 1;
    copy.header.checksum = 0;
    copy.header.checksum = RealMeshPacket::calculateChecksum(copy.header);
    h.router.processIncomingPacket(copy, -90, 2.0f);
    CHECK(h.delivered.size() == 1);
    CHECK(h.sent.size() == 1);
}

static void testOwnEchoIgnored() {
    NodeAddress me = makeNode("dale", "beograd", 20);
    RouterHarness h(me);
    MessagePacket mine = asFlood(RealMeshPacket::createDataPacket(me, NodeAddress{}, "echo", PRIORITY_PUBLIC));
    mine.header.hopCount = 1;
    h.router.processIncomingPacket(mine, -70, 8.0f);
    CHECK(h.delivered.empty());
    CHECK(h.sent.empty());
}

static void testDirectMessageAcked() {
    NodeAddress me = makeNode("nikola", "beograd", 30);
    NodeAddress origin = makeNode("dale", "beograd", 20);
    RouterHarness h(me);
    MessagePacket dm = RealMeshPacket::createDataPacket(origin, me, "samo tebi");
    h.router.processIncomingPacket(dm, -60, 9.0f);
    CHECK(h.delivered.size() == 1);
    CHECK(h.sent.size() == 1);
    if (!h.sent.empty()) {
        CHECK(h.sent[0].header.messageType == MSG_ACK);
        uint32_t acked = 0;
        memcpy(&acked, h.sent[0].payload, sizeof(acked));
        CHECK(acked == dm.header.messageId);
        CHECK(h.sent[0].destination.getFullAddress() == "dale@beograd");
    }
}

static void testFloodForOthersRelayedOnceRespectingHopLimit() {
    NodeAddress me = makeNode("relay", "beograd", 10);
    NodeAddress origin = makeNode("dale", "beograd", 20);
    NodeAddress target = makeNode("far", "beograd", 40);
    RouterHarness h(me);

    MessagePacket dm = asFlood(RealMeshPacket::createDataPacket(origin, target, "daleko"));
    h.router.processIncomingPacket(dm, -80, 5.0f);
    CHECK(h.delivered.empty());
    CHECK(h.sent.size() == 1);

    MessagePacket tooFar = asFlood(RealMeshPacket::createDataPacket(origin, target, "predaleko"));
    tooFar.header.hopCount = tooFar.header.maxHops;
    tooFar.header.checksum = 0;
    tooFar.header.checksum = RealMeshPacket::calculateChecksum(tooFar.header);
    h.router.processIncomingPacket(tooFar, -80, 5.0f);
    CHECK(h.sent.size() == 1);
}

int main() {
    testRoundTrip();
    testRejectsOversizedPayloadLength();
    testUniqueIdsAcrossPacketTypes();
    testSeenCache();
    testBroadcastIsDeliveredAndRelayedOnce();
    testOwnEchoIgnored();
    testDirectMessageAcked();
    testFloodForOthersRelayedOnceRespectingHopLimit();
    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
