// Tests for 0.8.0 features. Included from test_main.cpp, after test_v07.h.

// ---------------------------------------------------------------------------
// Name registry kept across restarts
// ---------------------------------------------------------------------------

static void testNameRegistrySaveRoundTrip() {
    const uint32_t hold = 72UL * 3600UL * 1000UL;
    RealMeshNameRegistry reg(8, hold);
    NodeAddress mika = makeNode("mika", "zemun", 10);
    NodeAddress zika = makeNode("zika", "zemun", 20);
    uint32_t t = 5000000;
    CHECK(reg.check(mika, t) == RealMeshNameRegistry::NAME_OK);
    CHECK(reg.check(zika, t + 30UL * 60000UL) == RealMeshNameRegistry::NAME_OK);
    CHECK(reg.changed());

    // Saved two hours after mika was heard: ages 120 and 90 minutes
    uint32_t saveAt = t + 120UL * 60000UL;
    String text = reg.serialize(saveAt);
    CHECK(text.indexOf("mika@zemun>") == 0);
    CHECK(text.indexOf(">120") > 0);
    CHECK(text.indexOf("zika@zemun>") > 0);
    CHECK(text.indexOf(">90") > 0);

    // A fresh registry after a restart (millis starts over)
    RealMeshNameRegistry after(8, hold);
    CHECK(after.deserialize(text, 1000) == 2);
    CHECK(after.holds("mika@zemun", mika.uuid));
    CHECK(after.holds("zika@zemun", zika.uuid));
    CHECK(!after.changed() && !after.touched());
    // Ages carried over: mika was heard 120 minutes before the restart.
    // Millis starts low after a restart, so "now - age" wraps around; the
    // registry works with differences, so that is fine.
    for (const auto& e : after.entries()) {
        uint32_t age = (1000 - e.lastHeard) / 60000UL;
        if (e.name == "mika@zemun") CHECK(age == 120);
        if (e.name == "zika@zemun") CHECK(age == 90);
    }
    // Still protected: another node with mika's name is told it's taken
    NodeAddress other = makeNode("mika", "zemun", 33);
    CHECK(after.check(other, 2000) == RealMeshNameRegistry::NAME_TAKEN);
    // And the holder still loses it after the rest of the 72 hours
    CHECK(after.check(other, 1000 + hold - 120UL * 60000UL - 1) == RealMeshNameRegistry::NAME_TAKEN);
    CHECK(after.check(other, 1000 + hold - 120UL * 60000UL) == RealMeshNameRegistry::NAME_TAKEN_OVER);

    // Empty registry saves as empty text and loads as nothing
    RealMeshNameRegistry empty(8, hold);
    CHECK(empty.serialize(10).length() == 0);
    CHECK(empty.deserialize("", 10) == 0);
}

static void testNameRegistryLoadSkipsBadEntries() {
    const uint32_t hold = 72UL * 3600UL * 1000UL;
    RealMeshNameRegistry src(8, hold);
    NodeAddress mika = makeNode("mika", "zemun", 10);
    CHECK(src.check(mika, 0) == RealMeshNameRegistry::NAME_OK);
    String good = src.serialize(60000);                 // "mika@zemun>hex>1"
    int a = good.indexOf('>');
    String hex = good.substring(a + 1, good.indexOf('>', a + 1));
    CHECK(hex.length() == RM_UUID_LENGTH * 2);
    String zeros;
    for (int i = 0; i < RM_UUID_LENGTH * 2; i++) zeros += "0";
    String upper;
    for (size_t i = 0; i < hex.length(); i++) upper += (char)(hex[i] >= 'a' && hex[i] <= 'f' ? hex[i] - 32 : hex[i]);

    String text;
    text += "nouser>" + hex + ">5;";                    // no @
    text += "@zemun>" + hex + ">5;";                    // nothing before @
    text += "pera@zemun>" + hex.substring(2) + ">5;";   // short UUID
    text += "pera@zemun>" + zeros + ">5;";              // zero UUID
    text += "pera@zemun>" + hex + ">x5;";               // age not a number
    text += "pera@zemun>" + hex + ">;";                 // no age
    text += "pera@zemun>" + hex + ">1234567;";          // age too long
    text += "pera@zemun>" + hex + ">4320;";             // 72 hours: expired
    text += "garbage;;>>;";
    text += "mika@zemun>" + upper + ">10;";             // good (upper-case hex)
    text += "mika@zemun>" + hex + ">3;";                // duplicate name
    text += "laza@zemun>" + hex + ">3";                 // duplicate UUID
    RealMeshNameRegistry reg(8, hold);
    CHECK(reg.deserialize(text, 100000) == 1);
    CHECK(reg.holds("mika@zemun", mika.uuid));
    CHECK(reg.entries().size() == 1 && (100000 - reg.entries()[0].lastHeard) == 10UL * 60000UL);

    // 4319 minutes is still inside the 72 hours
    RealMeshNameRegistry edge(8, hold);
    CHECK(edge.deserialize("mika@zemun>" + hex + ">4319", 0) == 1);

    // Loading replaces what was there, and keeps to the capacity
    RealMeshNameRegistry small(2, hold);
    NodeAddress zika = makeNode("zika", "zemun", 20);
    CHECK(small.check(zika, 0) == RealMeshNameRegistry::NAME_OK);
    String many;
    for (int i = 0; i < 5; i++) {
        NodeAddress n = makeNode("n", "zemun", (uint8_t)(50 + i));
        n.nodeId = String("n") + String(i);
        RealMeshNameRegistry one(1, hold);
        one.check(n, 0);
        if (many.length()) many += ";";
        many += one.serialize(0);
    }
    CHECK(small.deserialize(many, 0) == 2);
    CHECK(!small.holds("zika@zemun", zika.uuid));
}

static void testNameRegistryDirtyFlags() {
    const uint32_t hold = 72UL * 3600UL * 1000UL;
    RealMeshNameRegistry reg(2, hold);
    NodeAddress mika = makeNode("mika", "zemun", 10);
    NodeAddress mika2 = makeNode("mika", "zemun", 11);
    NodeAddress zika = makeNode("zika", "zemun", 20);
    NodeAddress laza = makeNode("laza", "zemun", 30);
    CHECK(!reg.changed() && !reg.touched());
    reg.check(mika, 0);                                  // added
    CHECK(reg.changed() && reg.touched());
    reg.markSaved();
    reg.check(mika, 1000);                               // holder heard again
    CHECK(!reg.changed() && reg.touched());
    reg.markSaved();
    reg.check(mika2, 2000);                              // refused newcomer
    CHECK(!reg.changed() && !reg.touched());
    reg.check(mika2, 1000 + hold);                       // taken over
    CHECK(reg.changed());
    reg.markSaved();
    NodeAddress renamed = mika2;
    renamed.nodeId = "mile";
    reg.check(renamed, 2000 + hold);                     // renamed: old name freed
    CHECK(reg.changed());
    reg.markSaved();
    reg.check(zika, 3000 + hold);
    reg.markSaved();
    reg.check(laza, 4000 + hold);                        // full: oldest forgotten
    CHECK(reg.changed());
    CHECK(reg.size() == 2);
}

static void testNameRegistrySaveTiming() {
    // Feed a backbone node a name through a public message from a neighbour
    Sim sim;
    int kk = sim.add("kula", "zemun", 2), m = sim.add("mika", "zemun", 5);
    sim.link(kk, m);
    sim[kk].router->setOwnStatus(NODE_STATIONARY);
    CHECK(!sim[kk].router->nameRegistryDue(fakeMillis + RM_NAME_REFRESH_SAVE_MS));  // nothing to save
    sim[kk].router->nameRegistrySaved(fakeMillis);
    sim[m].router->sendPublicMessage("zdravo");
    sim.run(5000);
    CHECK(sim[kk].router->getNameRegistrySize() == 1);
    uint32_t t0 = fakeMillis;
    // Changed: due a minute after the last save
    uint32_t lastSave = t0 - 5000;
    CHECK(!sim[kk].router->nameRegistryDue(lastSave + RM_NAME_SAVE_GAP_MS - 1));
    CHECK(sim[kk].router->nameRegistryDue(lastSave + RM_NAME_SAVE_GAP_MS));
    String saved = sim[kk].router->saveNameRegistry();
    CHECK(saved.indexOf("mika@zemun>") == 0);
    sim[kk].router->nameRegistrySaved(t0);
    CHECK(!sim[kk].router->nameRegistryDue(t0 + RM_NAME_REFRESH_SAVE_MS * 2));

    // Holder heard again only: waits an hour, to spare the flash
    sim[m].router->sendPublicMessage("opet ja");
    sim.run(5000);
    CHECK(!sim[kk].router->nameRegistryDue(t0 + RM_NAME_SAVE_GAP_MS * 5));
    CHECK(sim[kk].router->nameRegistryDue(t0 + RM_NAME_REFRESH_SAVE_MS));
}

static void testNameKeptAcrossBackboneRestart() {
    // K (backbone) learns that H holds "mika@zemun", saves, restarts.
    // After the restart N shows up as "mika@zemun" and is still told.
    Sim sim;
    int k = sim.add("kula", "zemun", 2), h = sim.add("mika", "zemun", 5);
    sim.link(k, h);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim[h].router->sendPublicMessage("mika ovde");
    sim.run(10000);
    CHECK(sim[k].router->getNameRegistrySize() == 1);
    String saved = sim[k].router->saveNameRegistry();
    sim[h].online = false;
    sim[k].online = false;
    sim.run(30UL * 60000UL);                             // half an hour off

    // The restarted K: same address, fresh router, registry loaded
    int k2 = sim.add("kula", "zemun", 2);
    sim[k2].router->setOwnStatus(NODE_STATIONARY);
    CHECK(sim[k2].router->getNameRegistrySize() == 0);
    CHECK(sim[k2].router->loadNameRegistry(saved) == 1);
    CHECK(!sim[k2].router->nameRegistryDue(fakeMillis + RM_NAME_SAVE_GAP_MS));

    int n = sim.add("mika", "zemun", 11);
    sim.link(k2, n);
    std::vector<NameNotice> toN;
    watchNames(sim, n, toN);
    sim[n].router->sendPublicMessage("i ja sam mika");
    sim.run(20000);
    CHECK(toN.size() == 1);
    CHECK(!toN.empty() && toN[0].holder == sim[h].address.uuid);
    CHECK(sim[n].router->isNameTaken());

    // Without the saved list the restarted node would not know
    int k3 = sim.add("kula", "zemun", 2);
    sim[k2].online = false;
    sim[k3].router->setOwnStatus(NODE_STATIONARY);
    int n2 = sim.add("mika", "zemun", 12);
    sim.link(k3, n2);
    std::vector<NameNotice> toN2;
    watchNames(sim, n2, toN2);
    sim[n2].router->sendPublicMessage("i ja");
    sim.run(20000);
    CHECK(toN2.empty());
}


// ---------------------------------------------------------------------------
// Priorities 0-255
// ---------------------------------------------------------------------------

static TxEntry dataEntry(uint8_t priority, uint32_t key, uint32_t queuedAt, bool relay = false) {
    TxEntry e = {};
    e.packet.header.messageType = MSG_DATA;
    e.packet.header.priority = priority;
    e.key = key;
    e.queuedAt = queuedAt;
    e.notBefore = queuedAt;
    e.isRelay = relay;
    return e;
}

static std::vector<uint32_t> drainOrder(RealMeshTxQueue& q, uint32_t now) {
    std::vector<uint32_t> order;
    int idx;
    while ((idx = q.nextReady(now)) >= 0) { order.push_back(q.at(idx).key); q.removeAt(idx); }
    return order;
}

static void testPriorityValues() {
    // Higher number goes first; SOS is the top and only SOS
    CHECK(PRIORITY_EMERGENCY == 255);
    CHECK(PRIORITY_CONTROL < PRIORITY_PUBLIC && PRIORITY_PUBLIC < PRIORITY_DIRECT);
    CHECK(PRIORITY_DIRECT < PRIORITY_IMPORTANT && PRIORITY_IMPORTANT <= PRIORITY_USER_MAX);
    CHECK(PRIORITY_USER_MAX < PRIORITY_EMERGENCY);
    CHECK(RM_PRIORITY_GLOBAL_CAP >= PRIORITY_DIRECT && RM_PRIORITY_GLOBAL_CAP < PRIORITY_IMPORTANT);
    CHECK(RM_PROTOCOL_VERSION == 4);
    // The number travels as it is
    NodeAddress a = makeNode("a", "x", 1), b = makeNode("b", "x", 2);
    for (int p : {0, 1, 64, 127, 128, 200, 254, 255}) {
        MessagePacket pk = RealMeshPacket::createDataPacket(a, b, "hi", (uint8_t)p);
        std::vector<uint8_t> bytes = RealMeshPacket::serialize(pk);
        MessagePacket back;
        CHECK(RealMeshPacket::deserialize(bytes, back));
        CHECK(back.header.priority == p);
    }
}

static void testQueueOrdersByPriorityInsideLanes() {
    RealMeshTxQueue q;
    q.push(dataEntry(PRIORITY_DIRECT, 1, 0));
    q.push(dataEntry(PRIORITY_DIRECT, 2, 1));
    q.push(dataEntry(PRIORITY_IMPORTANT, 3, 2));       // newer, but more important
    q.push(dataEntry(150, 4, 3));
    q.push(dataEntry(PRIORITY_PUBLIC, 5, 0));
    q.push(dataEntry(100, 6, 4));                      // below 128: a "public" lane message
    q.push(dataEntry(PRIORITY_DIRECT, 7, 0, true));    // relay
    q.push(dataEntry(PRIORITY_IMPORTANT, 8, 5, true)); // important relay: first of the relays
    TxEntry ack = dataEntry(PRIORITY_CONTROL, 9, 0);
    ack.packet.header.messageType = MSG_ACK;
    q.push(ack);
    q.push(dataEntry(PRIORITY_EMERGENCY, 10, 9, true)); // relayed SOS: before everything
    std::vector<uint32_t> order = drainOrder(q, 100);
    std::vector<uint32_t> want = {10, 3, 4, 1, 2, 9, 6, 5, 8, 7};
    CHECK(order == want);

    // Lanes still come first: an important relay never overtakes our own chat
    RealMeshTxQueue q2;
    q2.push(dataEntry(PRIORITY_USER_MAX, 1, 0, true));
    q2.push(dataEntry(PRIORITY_PUBLIC, 2, 5));
    CHECK(drainOrder(q2, 10) == std::vector<uint32_t>({2, 1}));

    // A waiting entry is skipped even if it matters more
    RealMeshTxQueue q3;
    TxEntry later = dataEntry(PRIORITY_IMPORTANT, 1, 0);
    later.notBefore = 500;
    q3.push(later);
    q3.push(dataEntry(PRIORITY_DIRECT, 2, 0));
    CHECK(q3.at(q3.nextReady(100)).key == 2);
    CHECK(q3.at(q3.nextReady(600)).key == 1);
}

static void testQueueDropsLowestPriorityFirst() {
    RealMeshTxQueue q;
    // Fill the direct lane: one important, the rest normal
    q.push(dataEntry(PRIORITY_IMPORTANT, 100, 0));
    for (uint32_t i = 1; i < RM_QUEUE_DIRECT_SIZE; i++) CHECK(q.push(dataEntry(PRIORITY_DIRECT, 100 + i, i)));
    CHECK(q.size() == RM_QUEUE_DIRECT_SIZE);
    // One more normal: the oldest normal goes, the important one stays
    CHECK(!q.push(dataEntry(PRIORITY_DIRECT, 200, 50)));
    CHECK(q.size() == RM_QUEUE_DIRECT_SIZE);
    CHECK(q.contains(100) && !q.contains(101) && q.contains(102) && q.contains(200));
    // A newcomer below everything waiting is the one dropped
    RealMeshTxQueue q2;
    for (uint32_t i = 0; i < RM_QUEUE_DIRECT_SIZE; i++) q2.push(dataEntry(PRIORITY_IMPORTANT, 300 + i, i));
    CHECK(!q2.push(dataEntry(PRIORITY_DIRECT, 400, 50)));
    CHECK(!q2.contains(400));
    CHECK(q2.contains(300));
    CHECK(q2.droppedCount() == 1);
    // An important newcomer pushes out a normal one even if it is the newest
    RealMeshTxQueue q3;
    for (uint32_t i = 0; i < RM_QUEUE_DIRECT_SIZE; i++) q3.push(dataEntry(i == 3 ? 130 : PRIORITY_DIRECT, 500 + i, i));
    CHECK(!q3.push(dataEntry(PRIORITY_IMPORTANT, 600, 99)));
    CHECK(q3.contains(600) && !q3.contains(500) && q3.contains(503));
    // Emergency lane: still drops its oldest only when full
    RealMeshTxQueue q4;
    for (uint32_t i = 0; i < RM_QUEUE_EMERGENCY_SIZE + 1; i++) q4.push(dataEntry(PRIORITY_EMERGENCY, 700 + i, i));
    CHECK(q4.size() == RM_QUEUE_EMERGENCY_SIZE && !q4.contains(700) && q4.contains(701));
}

static void testSendDirectKeepsPriorityInRange() {
    Sim sim;
    int a = sim.add("ana", "x", 1), b = sim.add("bob", "x", 2);
    sim.link(a, b);
    sim[b].router->sendPublicMessage("tu sam");   // a learns the way to b
    sim.run(5000);
    struct Case { int asked; int sent; } cases[] = {
        {PRIORITY_DIRECT, PRIORITY_DIRECT}, {PRIORITY_IMPORTANT, PRIORITY_IMPORTANT},
        {255, PRIORITY_USER_MAX}, {10, PRIORITY_PUBLIC}, {1, PRIORITY_PUBLIC}, {180, 180},
        {0, PRIORITY_DIRECT}};   // 0: the node's default for direct messages (0.9.0)
    for (const Case& c : cases) {
        sim[a].transmitted.clear();
        size_t before = sim[b].inbox.size();
        CHECK(sim[a].router->sendDirectMessage(sim[b].address, "p", false, (uint8_t)c.asked) != 0);
        sim.run(5000);
        bool seen = false;
        for (const auto& p : sim[a].transmitted) {
            if (p.header.messageType == MSG_DATA) { seen = true; CHECK(p.header.priority == c.sent); }
        }
        CHECK(seen);
        CHECK(sim[b].inbox.size() == before + 1);
        CHECK(!sim[b].inboxPriority.empty() && sim[b].inboxPriority.back() == c.sent);
    }
    // Default stays a plain direct message
    sim[a].transmitted.clear();
    sim[a].router->sendDirectMessage(sim[b].address, "obicna");
    sim.run(5000);
    CHECK(sim[b].inboxPriority.back() == PRIORITY_DIRECT);
}

static void testImportantMessageGoesFirst() {
    // A has a backlog of normal messages for B when an important one is
    // written: the important one is on air first
    Sim sim;
    int a = sim.add("ana", "x", 1), b = sim.add("bob", "x", 2);
    sim.link(a, b);
    sim[b].router->sendPublicMessage("tu sam");
    sim.run(5000);
    sim[a].transmitted.clear();
    // All four wait in the queue together (nothing is sent until the loop runs)
    for (int i = 0; i < 3; i++) sim[a].router->sendDirectMessage(sim[b].address, String("obicna ") + String(i));
    uint32_t important = sim[a].router->sendDirectMessage(sim[b].address, "HITNO PROCITAJ", false, PRIORITY_IMPORTANT);
    sim.run(20000);
    std::vector<uint32_t> dataOrder;
    for (const auto& p : sim[a].transmitted) {
        if (p.header.messageType == MSG_DATA) dataOrder.push_back(p.header.messageId);
    }
    CHECK(!dataOrder.empty() && dataOrder[0] == important);
    CHECK(sim[b].inbox.size() == 4);
    CHECK(!sim[b].inbox.empty() && sim[b].inbox[0].text == "HITNO PROCITAJ");
}

static void testBackboneCapsOtherSubdomainsPriority() {
    // A (beograd) - K (backbone, zemun) - B (zemun). A's important message to
    // B leaves K at the global cap. K's own neighbour C (zemun) keeps 200
    // when it goes through K. SOS is never lowered.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "zemun", 2);
    int b = sim.add("bob", "zemun", 3), c = sim.add("ceca", "zemun", 4);
    sim.link(a, k); sim.link(k, b); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    for (int n : {a, b, c}) sim[n].router->sendPublicMessage("zdravo");
    sim.run(20000);

    CHECK(sim[a].router->sendDirectMessage(sim[b].address, "vazno iz beograda", false, PRIORITY_IMPORTANT) != 0);
    sim.run(30000);
    CHECK(!sim[b].inbox.empty() && sim[b].inbox.back().text == "vazno iz beograda");
    CHECK(!sim[b].inboxPriority.empty() && sim[b].inboxPriority.back() == RM_PRIORITY_GLOBAL_CAP);
    CHECK(sim[k].router->getNetworkStats().prioritiesCapped >= 1);
    uint32_t capped = sim[k].router->getNetworkStats().prioritiesCapped;
    // B got it, and A still hears its ACK
    bool delivered = false;
    for (const auto& d : sim[a].deliveries) if (d.second == DELIVERY_DELIVERED) delivered = true;
    CHECK(delivered);

    CHECK(sim[c].router->sendDirectMessage(sim[b].address, "vazno iz zemuna", false, PRIORITY_IMPORTANT) != 0);
    sim.run(30000);
    CHECK(!sim[b].inbox.empty() && sim[b].inbox.back().text == "vazno iz zemuna");
    CHECK(!sim[b].inboxPriority.empty() && sim[b].inboxPriority.back() == PRIORITY_IMPORTANT);
    CHECK(sim[k].router->getNetworkStats().prioritiesCapped == capped);

    // A normal message is below the cap: untouched
    sim[a].router->sendDirectMessage(sim[b].address, "obicna");
    sim.run(30000);
    CHECK(sim[b].inboxPriority.back() == PRIORITY_DIRECT);
    CHECK(sim[k].router->getNetworkStats().prioritiesCapped == capped);

    // SOS from another subdomain keeps 255
    sim[a].router->sendEmergencyMessage("SOS");
    sim.run(30000);
    CHECK(!sim[b].inbox.empty() && sim[b].inbox.back().text.indexOf("SOS") >= 0);
    CHECK(sim[b].inboxPriority.back() == PRIORITY_EMERGENCY);
}

// ---------------------------------------------------------------------------
// ROUTE_ANNOUNCE: a relay that vanished is reported back to the sender
// ---------------------------------------------------------------------------

// S - A - B - C - D, and later B - E - D. Routes to D are learned through C.
struct DetourNet {
    Sim sim;
    int s, a, b, c, d, e;
    DetourNet() {
        s = sim.add("sava", "x", 1); a = sim.add("ana", "x", 2); b = sim.add("bora", "x", 3);
        c = sim.add("ceca", "x", 4); d = sim.add("deki", "x", 5); e = sim.add("eki", "x", 6);
        sim.link(s, a); sim.link(a, b); sim.link(b, c); sim.link(c, d);
        sim[e].online = false;
        for (int n : {s, a, b, c, d}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
        uint32_t first = sim[s].router->sendDirectMessage(sim[d].address, "prva");
        sim.run(20000);
        CHECK(delivered(s, first));
        // The detour appears; E hears D and B
        sim.link(b, e); sim.link(e, d);
        sim[e].online = true;
        sim[e].router->sendPublicMessage("i ja sam tu");
        sim.run(10000);
    }
    bool delivered(int from, uint32_t id) {
        for (auto& x : sim[from].deliveries) if (x.first == id && x.second == DELIVERY_DELIVERED) return true;
        return false;
    }
    // Runs in small steps; how long until the message was confirmed (0: never)
    uint32_t timeToDeliver(uint32_t id, uint32_t limit) {
        uint32_t start = fakeMillis;
        for (uint32_t t = 0; t < limit; t += 250) {
            sim.run(250);
            if (delivered(s, id)) return fakeMillis - start;
        }
        return 0;
    }
};

static void testRouteLostReportedAndDetourFast() {
    DetourNet net;
    Sim& sim = net.sim;
    RoutingEntry* route = sim[net.b].router->findRoute(sim[net.d].address);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[net.c].address));
    route = sim[net.a].router->findRoute(sim[net.d].address);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[net.b].address));
    // C goes away for good, and is quiet long enough to count as gone
    sim[net.c].online = false;
    sim.run(RM_ROUTE_LOST_SILENCE_MS + 5000);

    uint32_t id = sim[net.s].router->sendDirectMessage(sim[net.d].address, "druga");
    uint32_t took = net.timeToDeliver(id, 120000);
    CHECK(took > 0);
    // B told S at once; S retried by flood without waiting for its ACK timeout
    CHECK(sim[net.b].router->getNetworkStats().routesLostSent == 1);
    CHECK(sim[net.s].router->getNetworkStats().routesLostHeard == 1);
    // Without the notice B kept steering every retry, flood or not, to the
    // gone C along its old route, and the message never arrived
    CHECK(took > 0 && took < 30000);
    printf("  detour: delivered after %u ms\n", (unsigned)took);
    // A, on the way back, dropped its route through B as well (it went the
    // broken way); it learns the new one from the retry's ACK
    CHECK(sim[net.a].router->getNetworkStats().routesLostHeard == 1);
    route = sim[net.b].router->findRoute(sim[net.d].address);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[net.e].address));
    // Only one copy arrived, and the next message goes the new way directly
    size_t copies = 0;
    for (uint32_t got : sim[net.d].inboxIds) if (got == id) copies++;
    CHECK(copies == 1);
    uint32_t next = sim[net.s].router->sendDirectMessage(sim[net.d].address, "treca");
    CHECK(net.timeToDeliver(next, 60000) > 0);
    CHECK(sim[net.b].router->getNetworkStats().routesLostSent == 1);
}

static void testRouteLostOnlyForAVanishedRelay() {
    // 1) A relay heard a moment ago is only lossy: no notice
    {
        DetourNet net;
        Sim& sim = net.sim;
        sim.lossy(net.b, net.c, 1000);          // C hears nothing from B for now...
        sim.lossPerMille[{net.c, net.b}] = 0;   // ...but B still hears C
        sim[net.c].router->sendPublicMessage("jos sam tu");
        sim.run(3000);
        uint32_t id = sim[net.s].router->sendDirectMessage(sim[net.d].address, "x");
        sim.run(60000);
        (void)id;
        CHECK(sim[net.b].router->getNetworkStats().routesLostSent == 0);
        CHECK(sim[net.b].router->getNetworkStats().hopResends >= RM_HOP_RESENDS);
    }
    // 2) The destination itself gone: nothing to tell, the sender's retries decide
    {
        DetourNet net;
        Sim& sim = net.sim;
        sim[net.d].online = false;
        sim.run(RM_ROUTE_LOST_SILENCE_MS + 5000);
        uint32_t id = sim[net.s].router->sendDirectMessage(sim[net.d].address, "x");
        sim.run(200000);
        uint32_t sent = 0;
        for (int n : {net.s, net.a, net.b, net.c, net.e}) sent += sim[n].router->getNetworkStats().routesLostSent;
        CHECK(sent == 0);
        bool failed = false;
        for (auto& x : sim[net.s].deliveries) if (x.first == id && x.second == DELIVERY_FAILED) failed = true;
        CHECK(failed);
    }
    // 3) Many messages to the same place: one notice per RM_ROUTE_LOST_GAP_MS
    {
        DetourNet net;
        Sim& sim = net.sim;
        sim[net.c].online = false;
        sim.run(RM_ROUTE_LOST_SILENCE_MS + 5000);
        // Two messages close together: B reports the break once. (The
        // first notice also dropped S's route, so the second goes by flood.)
        sim[net.s].router->sendDirectMessage(sim[net.d].address, "1");
        sim.run(500);
        sim[net.a].router->sendDirectMessage(sim[net.d].address, "2");
        sim.run(20000);
        CHECK(sim[net.b].router->getNetworkStats().routesLostSent == 1);
    }
}

static void testRouteAnnounceIgnoresJunk() {
    // Bad payloads change nothing and don't crash
    Sim sim;
    int a = sim.add("ana", "x", 1), b = sim.add("bora", "x", 2), c = sim.add("ceca", "x", 3);
    sim.link(a, b); sim.link(b, c);
    for (int n : {a, b, c}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
    RoutingEntry* before = sim[a].router->findRoute(sim[c].address);
    CHECK(before != nullptr);
    const uint8_t payloads[][14] = {
        {0},                                             // too short
        {3, 3, 0,0,0,0,0,0,0,0, 'c','@','x', 0},         // unknown kind
        {1, 3, 0,0,0,0,0,0,0,0, '@','x', 0, 0},          // no name
        {1, 3, 0,0,0,0,0,0,0,0, 'c','e','c','a'},        // no @
    };
    const size_t lengths[] = {1, 13, 12, 14};
    for (size_t i = 0; i < 4; i++) {
        MessagePacket p = RealMeshPacket::createDataPacket(sim[b].address, sim[a].address, "", PRIORITY_CONTROL);
        p.header.messageType = MSG_ROUTE_ANNOUNCE;
        p.header.messageId = 0x7000 + (uint32_t)i;
        memcpy(p.payload, payloads[i], lengths[i]);
        p.header.payloadLength = (uint16_t)lengths[i];
        sim[a].router->processIncomingPacket(p, -60, 5.0f);
    }
    CHECK(sim[a].router->findRoute(sim[c].address) != nullptr);
    CHECK(sim[a].router->getNetworkStats().routesLostHeard == 0);
    // A notice about C from someone that isn't on our way to C changes nothing
    MessagePacket p = RealMeshPacket::createDataPacket(sim[c].address, sim[b].address, "", PRIORITY_CONTROL);
    p.header.messageType = MSG_ROUTE_ANNOUNCE;
    p.header.messageId = 0x7100;
    uint8_t body[] = {1, 9, 0,0,0,0,0,0,0,0, 'c','e','c','a','@','x'};
    memcpy(p.payload, body, sizeof(body));
    p.header.payloadLength = sizeof(body);
    p.header.hopCount = 1;
    p.header.pathHistory[0] = 0x99;                        // relayed by a node we don't route through
    sim[a].router->processIncomingPacket(p, -60, 5.0f);   // overheard, meant for B
    CHECK(sim[a].router->findRoute(sim[c].address) != nullptr);
}

static void runV08Tests() {
    testNameRegistrySaveRoundTrip();
    testNameRegistryLoadSkipsBadEntries();
    testNameRegistryDirtyFlags();
    testNameRegistrySaveTiming();
    testNameKeptAcrossBackboneRestart();
    testPriorityValues();
    testQueueOrdersByPriorityInsideLanes();
    testQueueDropsLowestPriorityFirst();
    testSendDirectKeepsPriorityInRange();
    testImportantMessageGoesFirst();
    testBackboneCapsOtherSubdomainsPriority();
    testRouteLostReportedAndDetourFast();
    testRouteLostOnlyForAVanishedRelay();
    testRouteAnnounceIgnoresJunk();
}
