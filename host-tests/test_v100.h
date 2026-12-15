// 1.0.0: protocol 4 frozen. The wire bytes in PROTOCOL.md appendix A are
// pinned here, so any change to the layout, CRC or crypto fails the build's
// tests. Forward compatibility: unknown broadcast types travel on, NACK is
// ignored, a UUID never gets short ID 0.
#pragma once
#include "RealMeshKeys.h"
#include "RealMeshChannels.h"

static NodeAddress vectorAna() {
    NodeAddress a;
    a.nodeId = "ana";
    a.subdomain = "bgd";
    const uint8_t u[8] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18};
    memcpy(a.uuid.bytes, u, 8);
    return a;
}

static MessagePacket vectorPacket() {
    NodeAddress b;
    b.nodeId = "marko";
    b.subdomain = "bgd";
    MessagePacket p = {};
    p.header.protocolVersion = 4;
    p.header.messageId = 0x12345678;
    p.header.sequenceNumber = 0x0102;
    p.header.messageType = MSG_DATA;
    p.header.priority = 128;
    p.header.routingFlags = 0x04;
    p.header.hopCount = 0;
    p.header.maxHops = 10;
    p.header.nextHop = 0;
    p.header.pathHistory[0] = 0xA1;
    p.source = vectorAna();
    p.destination = b;
    memcpy(p.payload, "Zdravo", 6);
    p.header.payloadLength = 6;
    return p;
}

static void testWireVectors() {
    CHECK(RealMeshPacket::crc16((const uint8_t*)"123456789", 9) == 0x29B1);
    // A.2 unicast DATA
    const uint8_t unicast[50] = {
        0x04, 0x78, 0x56, 0x34, 0x12, 0x02, 0x01, 0x01, 0x80, 0x04, 0x0A, 0x06, 0x00, 0xA1, 0x00, 0x00,
        0x03, 0x61, 0x6E, 0x61, 0x03, 0x62, 0x67, 0x64, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18,
        0x05, 0x6D, 0x61, 0x72, 0x6B, 0x6F, 0x03, 0x62, 0x67, 0x64, 0x5A, 0x64, 0x72, 0x61, 0x76, 0x6F,
        0x73, 0x1C};
    MessagePacket p = vectorPacket();
    std::vector<uint8_t> bytes = RealMeshPacket::serialize(p);
    CHECK(bytes.size() == sizeof(unicast) && memcmp(bytes.data(), unicast, sizeof(unicast)) == 0);
    MessagePacket back;
    CHECK(RealMeshPacket::deserialize(std::vector<uint8_t>(unicast, unicast + sizeof(unicast)), back));
    CHECK(back.header.messageId == 0x12345678 && back.header.sequenceNumber == 0x0102);
    CHECK(back.header.priority == 128 && back.header.maxHops == 10 && back.header.pathHistory[0] == 0xA1);
    CHECK(back.source.getFullAddress() == "ana@bgd" && back.destination.getFullAddress() == "marko@bgd");
    CHECK(back.header.payloadLength == 6 && memcmp(back.payload, "Zdravo", 6) == 0);
    // One flipped bit anywhere is refused
    size_t refused = 0;
    for (size_t i = 0; i < sizeof(unicast); i++) {
        std::vector<uint8_t> bad(unicast, unicast + sizeof(unicast));
        bad[i] ^= 0x10;
        MessagePacket x;
        if (!RealMeshPacket::deserialize(bad, x)) refused++;
    }
    CHECK(refused == sizeof(unicast));
    // Another protocol version is refused even with a good CRC
    std::vector<uint8_t> v3(unicast, unicast + sizeof(unicast) - 2);
    v3[0] = 3;
    uint16_t crc = RealMeshPacket::crc16(v3.data(), v3.size());
    v3.push_back(crc & 0xFF);
    v3.push_back(crc >> 8);
    MessagePacket y;
    Sim one;
    int n = one.add("vera", "test", 120);
    if (RealMeshPacket::deserialize(v3, y)) {
        CHECK(!one[n].router->processIncomingPacket(y, -80, 5.0f));
        CHECK(findLogged(one[n].router->getPacketLog(), 'D', MSG_DATA, 0x12345678, RealMeshPacketLog::INVALID) != nullptr);
    }
    // A.3 public broadcast
    const uint8_t pub[38] = {
        0x04, 0x78, 0x56, 0x34, 0x12, 0x02, 0x01, 0x01, 0x40, 0x04, 0x0A, 0x02, 0x00, 0xA1, 0x00, 0x00,
        0x03, 0x61, 0x6E, 0x61, 0x03, 0x62, 0x67, 0x64, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18,
        0x00, 0x00, 0x48, 0x69, 0xC7, 0xE3};
    MessagePacket q = vectorPacket();
    q.destination = NodeAddress{};
    q.header.priority = 64;
    memcpy(q.payload, "Hi", 2);
    q.header.payloadLength = 2;
    bytes = RealMeshPacket::serialize(q);
    CHECK(bytes.size() == sizeof(pub) && memcmp(bytes.data(), pub, sizeof(pub)) == 0);
}

static void testFrozenCryptoVectors() {
    // A.4: B opens what A sealed, with keys made from fixed private keys
    uint8_t privA[32], privB[32];
    for (int i = 0; i < 32; i++) {
        privA[i] = (uint8_t)(0x10 + i);
        privB[i] = (uint8_t)(0x80 + i);
    }
    RealMeshKeys A, B;
    CHECK(A.begin(privA) && B.begin(privB));
    const uint8_t pubA[32] = {0xD8, 0x9E, 0x3B, 0xAD, 0x79, 0x43, 0x7D, 0xBE, 0xD9, 0xF8, 0x43, 0x41, 0x83, 0x04, 0xF4, 0x60,
                              0xFF, 0x05, 0xC7, 0xFE, 0x81, 0xFE, 0x4A, 0x95, 0x77, 0xA8, 0x04, 0xCB, 0x93, 0x67, 0xFF, 0x66};
    const uint8_t pubB[32] = {0x49, 0x3E, 0x82, 0xFC, 0x74, 0x46, 0x4A, 0x59, 0x26, 0x88, 0x17, 0x62, 0x3D, 0x20, 0x53, 0xC5,
                              0xEB, 0x8E, 0x2C, 0xC4, 0xA9, 0x88, 0xB4, 0xFE, 0xE1, 0x79, 0xEC, 0x6B, 0x01, 0x0D, 0x53, 0x1D};
    CHECK(memcmp(A.ownPublic(), pubA, 32) == 0 && memcmp(B.ownPublic(), pubB, 32) == 0);
    NodeAddress a = vectorAna();
    NodeAddress b;
    b.nodeId = "marko";
    b.subdomain = "bgd";
    const uint8_t ub[8] = {0x5B, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    memcpy(b.uuid.bytes, ub, 8);
    A.learn(b, B.ownPublic());
    B.learn(a, A.ownPublic());
    CHECK(RealMeshKeys::fingerprint(A.ownPublic()) == "1AEB 44C4 F0F5");
    CHECK(A.pairCode(b) == "5645 CFBC BAE7" && B.pairCode(a) == "5645 CFBC BAE7");
    MessagePacket m = {};
    m.header.protocolVersion = 4;
    m.header.messageId = 0x12345678;
    m.header.messageType = MSG_DATA;
    m.source = a;
    m.destination = b;
    const uint8_t sealed[18] = {0xAB, 0x0F, 0x68, 0x2E, 0x2F, 0x4E, 0xC9, 0x56, 0x64,
                                0x66, 0xBC, 0x67, 0x06, 0x01, 0xCA, 0x69, 0x4B, 0x6E};
    uint8_t buf[sizeof(sealed)];
    memcpy(buf, sealed, sizeof(sealed));
    CHECK(B.open(m, buf, sizeof(buf)) == 6 && memcmp(buf, "Zdravo", 6) == 0);
    // The tag covers the header fields: another message ID doesn't open
    memcpy(buf, sealed, sizeof(sealed));
    MessagePacket other = m;
    other.header.messageId = 0x12345679;
    CHECK(B.open(other, buf, sizeof(buf)) < 0);
    // A.5 channel
    RealMeshChannels C;
    uint8_t key[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)i;
    CHECK(C.add("planinari", key));
    CHECK(RealMeshChannels::keyToText(key) == "AAECAwQFBgcICQoLDA0ODw" && C.at(0).tag == 0x4E);
    MessagePacket c = {};
    c.header.protocolVersion = 4;
    c.header.messageId = 0x0A0B0C0D;
    c.header.messageType = MSG_DATA;
    c.source = a;
    const uint8_t chan[14] = {0x4E, 0xED, 0xD4, 0xE5, 0x06, 0x80, 0xED, 0x72, 0x65, 0x17, 0x4A, 0xBF, 0x1B, 0x1C};
    uint8_t cbuf[sizeof(chan)];
    memcpy(cbuf, chan, sizeof(chan));
    int idx = -1;
    CHECK(C.open(c, cbuf, sizeof(cbuf), idx) == 2 && idx == 0 && memcmp(cbuf, "Hi", 2) == 0);
}

static MessagePacket unknownType(const NodeAddress& from, const NodeAddress& to, uint8_t type, uint32_t id) {
    MessagePacket p = {};
    p.header.protocolVersion = RM_PROTOCOL_VERSION;
    p.header.messageId = id;
    p.header.messageType = type;
    p.header.priority = 64;
    p.header.routingFlags = ROUTE_FLOOD;
    p.header.maxHops = 7;
    p.header.pathHistory[0] = from.uuid.bytes[0];
    p.source = from;
    p.destination = to;
    p.payload[0] = 0x42;
    p.header.payloadLength = 1;
    return p;
}

static size_t timesSent(const SimNode& n, uint32_t id) {
    size_t count = 0;
    for (const MessagePacket& p : n.transmitted) count += p.header.messageId == id;
    return count;
}

static void testForwardCompatibility() {
    Sim sim;
    int a = sim.add("ana", "test", 101), b = sim.add("bora", "test", 102), c = sim.add("ceca", "test", 103);
    sim.link(a, b);
    sim.link(b, c);
    sim.run(5000);
    // A later version's broadcast type (0x30): Bora doesn't know it but passes it on, once
    NodeAddress far = makeNode("nova", "test", 104);
    sim[b].router->processIncomingPacket(unknownType(far, NodeAddress{}, 0x30, 0x5550001), -90, 3.0f);
    sim.run(30000);
    CHECK(timesSent(sim[b], 0x5550001) == 1);
    // The same packet again is a duplicate: not sent a second time
    sim[b].router->processIncomingPacket(unknownType(far, NodeAddress{}, 0x30, 0x5550001), -90, 3.0f);
    sim.run(30000);
    CHECK(timesSent(sim[b], 0x5550001) == 1);
    // Addressed to Bora alone: dropped, not relayed
    sim[b].router->processIncomingPacket(unknownType(far, sim[b].address, 0x31, 0x5550002), -90, 3.0f);
    sim.run(30000);
    CHECK(timesSent(sim[b], 0x5550002) == 0);
    // Out of hops: not relayed even though it is a broadcast
    MessagePacket spent = unknownType(far, NodeAddress{}, 0x32, 0x5550003);
    spent.header.hopCount = 6;
    sim[b].router->processIncomingPacket(spent, -90, 3.0f);
    sim.run(30000);
    CHECK(timesSent(sim[b], 0x5550003) == 0);

    // NACK is ignored: it doesn't mark a waiting message delivered
    Sim lone;
    int x = lone.add("xa", "test", 111);
    NodeAddress ghost = makeNode("ghost", "test", 112);
    // Ghost is heard first (a public message, one hop), so Ana knows the way
    MessagePacket hello = unknownType(ghost, NodeAddress{}, MSG_DATA, 0x5550010);
    memcpy(hello.payload, "zdravo", 6);
    hello.header.payloadLength = 6;
    lone[x].router->processIncomingPacket(hello, -80, 5.0f);
    lone.run(1000);
    uint32_t id = lone[x].router->sendDirectMessage(ghost, "ima li koga", false);
    CHECK(id != 0);
    lone.run(3000);
    CHECK(timesSent(lone[x], id) >= 1);
    MessagePacket nack = RealMeshPacket::createAckPacket(ghost, lone[x].address, id);
    nack.header.messageType = MSG_NACK;
    lone[x].router->processIncomingPacket(nack, -80, 5.0f);
    lone.run(1000);
    bool delivered = false;
    for (auto& d : lone[x].deliveries) delivered |= d.first == id && d.second == DELIVERY_DELIVERED;
    CHECK(!delivered);
    // The same payload as a real ACK does count
    MessagePacket ack = RealMeshPacket::createAckPacket(ghost, lone[x].address, id);
    lone[x].router->processIncomingPacket(ack, -80, 5.0f);
    lone.run(1000);
    for (auto& d : lone[x].deliveries) delivered |= d.first == id && d.second == DELIVERY_DELIVERED;
    CHECK(delivered);
}

static void runV100Tests() {
    printf("\n== 1.0.0: frozen wire format, forward compatibility ==\n");
    testWireVectors();
    testFrozenCryptoVectors();
    testForwardCompatibility();
}
