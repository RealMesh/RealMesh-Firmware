// 0.16.0: packet log
#pragma once
#include "RealMeshPacketLog.h"

static PacketLogEntry logEntry(char dir, uint8_t type, uint32_t id, uint8_t reason = 0) {
    PacketLogEntry e;
    e.dir = dir;
    e.type = type;
    e.messageId = id;
    e.reason = reason;
    e.from = "ana@test";
    e.to = "mika@test";
    return e;
}

static void testPacketLogRing() {
    RealMeshPacketLog log;
    CHECK(log.size() == 0 && log.lastSeq() == 0);
    CHECK(log.lostSince(0) == 0);
    CHECK(log.since(0, 10).empty() && log.last(5).empty());
    for (uint32_t i = 1; i <= 10; i++) CHECK(log.add(logEntry('R', MSG_DATA, i), i * 100) == i);
    CHECK(log.size() == 10 && log.lastSeq() == 10 && log.oldestSeq() == 1);
    std::vector<PacketLogEntry> s = log.since(4, 3);
    CHECK(s.size() == 3 && s[0].seq == 5 && s[2].seq == 7 && s[0].messageId == 5 && s[0].ms == 500);
    CHECK(log.since(10, 5).empty());
    CHECK(log.since(0, 100).size() == 10);
    std::vector<PacketLogEntry> l = log.last(3);
    CHECK(l.size() == 3 && l[0].seq == 8 && l[2].seq == 10);
    CHECK(log.last(50).size() == 10);
    CHECK(log.lostSince(0) == 0 && log.lostSince(9) == 0 && log.lostSince(10) == 0 && log.lostSince(99) == 0);

    // Past the capacity the oldest go, in order
    for (uint32_t i = 11; i <= RealMeshPacketLog::CAPACITY + 15; i++) log.add(logEntry('T', MSG_ACK, i), i);
    CHECK(log.size() == RealMeshPacketLog::CAPACITY);
    CHECK(log.lastSeq() == RealMeshPacketLog::CAPACITY + 15);
    CHECK(log.oldestSeq() == 16);
    CHECK(log.at(0).seq == 16 && log.at(RealMeshPacketLog::CAPACITY - 1).seq == log.lastSeq());
    bool ordered = true;
    for (size_t i = 1; i < log.size(); i++) ordered = ordered && log.at(i).seq == log.at(i - 1).seq + 1;
    CHECK(ordered);
    CHECK(log.lostSince(0) == 15);
    CHECK(log.lostSince(15) == 0);
    CHECK(log.lostSince(3) == 12);
    s = log.since(0, 2);
    CHECK(s.size() == 2 && s[0].seq == 16 && s[1].seq == 17);
    l = log.last(2);
    CHECK(l.size() == 2 && l[1].seq == log.lastSeq());
    // Wraps around again and again without losing order
    for (uint32_t i = 0; i < 1000; i++) log.add(logEntry('R', MSG_DATA, i), i);
    CHECK(log.size() == RealMeshPacketLog::CAPACITY && log.at(0).seq == log.lastSeq() - RealMeshPacketLog::CAPACITY + 1);

    // Clearing empties the ring but seq keeps going, and the reader sees the gap
    uint32_t before = log.lastSeq();
    log.clear();
    CHECK(log.size() == 0 && log.lastSeq() == before);
    CHECK(log.lostSince(before - 5) == 5);
    CHECK(log.add(logEntry('R', MSG_DATA, 1), 1) == before + 1);
    CHECK(log.lostSince(before - 5) == 5);
    CHECK(log.since(before - 5, 10).size() == 1);
}

static void testPacketLogCounters() {
    RealMeshPacketLog log;
    log.add(logEntry('R', MSG_DATA, 1, RealMeshPacketLog::DUPLICATE), 1);   // a reason on R is dropped
    log.add(logEntry('T', MSG_DATA, 2), 2);
    log.add(logEntry('D', MSG_DATA, 3, RealMeshPacketLog::DUPLICATE), 3);
    log.add(logEntry('D', MSG_ACK, 4, RealMeshPacketLog::OWN_ECHO), 4);
    log.add(logEntry('D', MSG_ACK, 5, RealMeshPacketLog::DUPLICATE), 5);
    log.add(logEntry('X', MSG_ACK, 6, 200), 6);   // unknown direction and reason: a drop without reason
    CHECK(log.received() == 1 && log.sent() == 1 && log.dropped() == 4);
    CHECK(log.dropped(RealMeshPacketLog::DUPLICATE) == 2);
    CHECK(log.dropped(RealMeshPacketLog::OWN_ECHO) == 1);
    CHECK(log.dropped(RealMeshPacketLog::NONE) == 1);
    CHECK(log.dropped(RealMeshPacketLog::REASON_COUNT) == 0);
    CHECK(log.at(0).reason == 0);
    CHECK(log.at(5).dir == 'D' && log.at(5).reason == 0);

    // Switched off: still counted, not kept
    log.enabled = false;
    CHECK(log.add(logEntry('D', MSG_DATA, 7, RealMeshPacketLog::QUEUE_FULL), 7) == 0);
    CHECK(log.add(logEntry('R', MSG_DATA, 8), 8) == 0);
    CHECK(log.size() == 6 && log.lastSeq() == 6);
    CHECK(log.dropped(RealMeshPacketLog::QUEUE_FULL) == 1 && log.received() == 2);
    log.enabled = true;
    CHECK(log.add(logEntry('R', MSG_DATA, 9), 9) == 7);
}

static void testPacketLogText() {
    CHECK(RealMeshPacketLog::typeName(MSG_DATA) == "DATA");
    CHECK(RealMeshPacketLog::typeName(MSG_ACK) == "ACK");
    CHECK(RealMeshPacketLog::typeName(MSG_PROBE_REPLY) == "PREP");
    CHECK(RealMeshPacketLog::typeName(MSG_ROUTE_ANNOUNCE) == "ROUTE");
    CHECK(RealMeshPacketLog::typeName(0) == "T00");
    CHECK(RealMeshPacketLog::typeName(0x11) == "T11");
    CHECK(RealMeshPacketLog::typeName(0xFF) == "TFF");
    for (uint8_t t = MSG_DATA; t <= MSG_ROUTE_ANNOUNCE; t++) CHECK(RealMeshPacketLog::typeName(t)[0] != 'T' || t == MSG_TRACE || t == MSG_TRACE_REPLY);
    CHECK(String(RealMeshPacketLog::reasonName(RealMeshPacketLog::DUPLICATE)) == "duplicate");
    CHECK(String(RealMeshPacketLog::reasonName(RealMeshPacketLog::SEND_FAILED)) == "send failed");
    CHECK(String(RealMeshPacketLog::reasonName(99)) == "");

    PacketLogEntry e = logEntry('R', MSG_DATA, 0x1a2b3c4d);
    e.seq = 12;
    e.ms = 1000;
    e.part = 2;
    e.hops = 1;
    e.maxHops = 5;
    e.length = 40;
    e.priority = 64;
    e.rssi = -87;
    e.snr = 7.5f;
    String line = RealMeshPacketLog::line(e, 4250);
    CHECK(line.indexOf(" 12 ") >= 0);
    CHECK(line.indexOf("3.2s") >= 0);
    CHECK(line.indexOf(" R DATA ") >= 0);
    CHECK(line.indexOf("ana@test > mika@test") >= 0);
    CHECK(line.indexOf("1a2b3c4d#2") >= 0);
    CHECK(line.indexOf("hop 1/5 40B p64") >= 0);
    CHECK(line.indexOf("-87dBm 7.5dB") >= 0);
    CHECK(line.indexOf("(") < 0);
    // Sent: no signal; dropped: the reason; broadcast: '*'
    e.dir = 'T';
    CHECK(RealMeshPacketLog::line(e, 1000).indexOf("dBm") < 0);
    e.dir = 'D';
    e.reason = RealMeshPacketLog::DUPLICATE;
    e.to = "";
    String d = RealMeshPacketLog::line(e, 1000);
    CHECK(d.indexOf("(duplicate)") > 0 && d.indexOf("> *") > 0 && d.indexOf("dBm") > 0);
    e.rssi = 0;
    CHECK(RealMeshPacketLog::line(e, 1000).indexOf("dBm") < 0);
    // Long addresses never overflow the line
    e.from = String("x") + String(std::string(150, 'a').c_str()) + "@s";
    CHECK(RealMeshPacketLog::line(e, 1000).length() < 200);
}

static const PacketLogEntry* findLogged(const RealMeshPacketLog& log, char dir, uint8_t type, uint32_t id = 0,
                                        uint8_t reason = 0xFF) {
    for (size_t i = 0; i < log.size(); i++) {
        const PacketLogEntry& e = log.at(i);
        if (e.dir == dir && e.type == type && (id == 0 || e.messageId == id) && (reason == 0xFF || e.reason == reason))
            return &e;
    }
    return nullptr;
}

static void testPacketLogInRouter() {
    Sim sim;
    int a = sim.add("ana", "test", 61), b = sim.add("bora", "test", 62), c = sim.add("ceca", "test", 63);
    sim.link(a, b);
    sim.link(b, c);
    std::vector<PacketLogEntry> seenByA;
    sim[a].router->setOnPacketLogged([&](const PacketLogEntry& e) { seenByA.push_back(e); });
    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "preko Bore");
    CHECK(id != 0);
    sim.run(60000);
    const RealMeshPacketLog& la = sim[a].router->getPacketLog();
    const RealMeshPacketLog& lb = sim[b].router->getPacketLog();
    const RealMeshPacketLog& lc = sim[c].router->getPacketLog();
    const PacketLogEntry* sent = findLogged(la, 'T', MSG_DATA, id);
    CHECK(sent && sent->from == "ana@test" && sent->to == "ceca@test" && sent->hops == 0 && sent->rssi == 0);
    const PacketLogEntry* relayedIn = findLogged(lb, 'R', MSG_DATA, id);
    CHECK(relayedIn && relayedIn->rssi == -100 && relayedIn->snr == -5.0f);
    const PacketLogEntry* relayedOut = findLogged(lb, 'T', MSG_DATA, id);
    CHECK(relayedOut && relayedOut->hops == 1);
    const PacketLogEntry* got = findLogged(lc, 'R', MSG_DATA, id);
    CHECK(got && got->hops == 1 && got->length > 0);
    CHECK(findLogged(lc, 'T', MSG_ACK) != nullptr);
    CHECK(findLogged(la, 'R', MSG_ACK) != nullptr);
    // Ana hears Bora relay her own data: an own echo
    CHECK(findLogged(la, 'D', MSG_DATA, id, RealMeshPacketLog::OWN_ECHO) != nullptr);
    CHECK(la.dropped(RealMeshPacketLog::OWN_ECHO) >= 1);
    // The callback saw exactly what the ring holds, in order, with seq and time
    CHECK(seenByA.size() == la.size());
    bool same = seenByA.size() == la.size();
    for (size_t i = 0; same && i < la.size(); i++) same = seenByA[i].seq == la.at(i).seq && seenByA[i].ms != 0;
    CHECK(same);
    // Counters and the log agree
    CHECK(la.sent() >= 1 && la.received() >= 1 && lc.received() >= 1);
}

static void testPacketLogDuplicates() {
    // A triangle: every node hears a broadcast twice
    Sim sim;
    int a = sim.add("ana", "test", 71), b = sim.add("bora", "test", 72), c = sim.add("ceca", "test", 73);
    sim.link(a, b);
    sim.link(b, c);
    sim.link(a, c);
    uint32_t id = sim[a].router->sendPublicMessage("svima");
    CHECK(id != 0);
    sim.run(60000);
    const RealMeshPacketLog& lb = sim[b].router->getPacketLog();
    const RealMeshPacketLog& lc = sim[c].router->getPacketLog();
    const PacketLogEntry* first = findLogged(lb, 'R', MSG_DATA, id);
    CHECK(first != nullptr && first->to == "");
    size_t dupes = lb.dropped(RealMeshPacketLog::DUPLICATE) + lc.dropped(RealMeshPacketLog::DUPLICATE);
    size_t relays = 0;
    for (int n : {b, c}) {
        if (findLogged(sim[n].router->getPacketLog(), 'T', MSG_DATA, id)) relays++;
    }
    // Whoever relayed, the other one heard a second copy
    CHECK(relays == 0 || dupes >= 1);
    // A node with the log switched off still counts, keeps nothing new
    Sim quiet;
    int x = quiet.add("xa", "test", 81), y = quiet.add("ya", "test", 82);
    quiet.link(x, y);
    quiet[y].router->getPacketLog().enabled = false;
    quiet[x].router->sendDirectMessage(quiet[y].address, "tiho");
    quiet.run(30000);
    CHECK(quiet[y].router->getPacketLog().size() == 0);
    CHECK(quiet[y].router->getPacketLog().received() >= 1 && quiet[y].router->getPacketLog().sent() >= 1);
    CHECK(quiet[x].router->getPacketLog().size() >= 2);
}

static void testPacketLogSendFailed() {
    Sim sim;
    int a = sim.add("ana", "test", 91), b = sim.add("bora", "test", 92);
    sim.link(a, b);
    sim.channelBusy = true;   // the radio never gets the channel
    uint32_t id = sim[a].router->sendDirectMessage(sim[b].address, "zauzeto");
    CHECK(id != 0);
    sim.run(120000);
    const RealMeshPacketLog& la = sim[a].router->getPacketLog();
    CHECK(findLogged(la, 'D', MSG_DATA, 0, RealMeshPacketLog::SEND_FAILED) != nullptr ||
          findLogged(la, 'D', MSG_ROUTE_REQUEST, 0, RealMeshPacketLog::SEND_FAILED) != nullptr);
    CHECK(la.dropped(RealMeshPacketLog::SEND_FAILED) >= 1);
    CHECK(findLogged(la, 'T', MSG_DATA) == nullptr);
    sim.channelBusy = false;
}

static void runV16Tests() {
    printf("\n== 0.16.0: packet log ==\n");
    testPacketLogRing();
    testPacketLogCounters();
    testPacketLogText();
    testPacketLogInRouter();
    testPacketLogDuplicates();
    testPacketLogSendFailed();
}
