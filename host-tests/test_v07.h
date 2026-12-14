// 0.7.0: "who hears me?", name conflicts, static routes. Included by
// test_main.cpp after the simulator.
#pragma once

// ---------------------------------------------------------------------------
// Name registry (unit)
// ---------------------------------------------------------------------------

static void testNameRegistry() {
    const uint32_t hold = 72UL * 3600UL * 1000UL;
    RealMeshNameRegistry reg(4, hold);
    NodeAddress mika = makeNode("mika", "beograd", 10);
    NodeAddress mika2 = makeNode("mika", "beograd", 20);   // same name, another node
    NodeAddress zika = makeNode("zika", "beograd", 30);

    uint32_t t = 1000;
    CHECK(reg.check(mika, t) == RealMeshNameRegistry::NAME_OK);
    CHECK(reg.check(mika, t + 5000) == RealMeshNameRegistry::NAME_OK);   // its own holder
    CHECK(reg.size() == 1);

    // Another node, while the holder is active: taken, registry unchanged
    RealMeshNameRegistry::Entry holder;
    CHECK(reg.check(mika2, t + 3600000UL, &holder) == RealMeshNameRegistry::NAME_TAKEN);
    CHECK(holder.uuid == mika.uuid);
    CHECK(holder.lastHeard == t + 5000);
    CHECK(reg.holds("mika@beograd", mika.uuid));
    CHECK(!reg.holds("mika@beograd", mika2.uuid));

    // Holder still heard now and then: still taken just before 72 h of silence
    CHECK(reg.check(mika2, t + 5000 + hold - 1) == RealMeshNameRegistry::NAME_TAKEN);
    // Silent for 72 h: the name goes to whoever uses it next
    CHECK(reg.check(mika2, t + 5000 + hold) == RealMeshNameRegistry::NAME_TAKEN_OVER);
    CHECK(reg.holds("mika@beograd", mika2.uuid));
    CHECK(!reg.holds("mika@beograd", mika.uuid));
    CHECK(reg.size() == 1);
    // And now the old one is the newcomer
    CHECK(reg.check(mika, t + 5000 + hold + 1) == RealMeshNameRegistry::NAME_TAKEN);

    // A node that renames frees its old name at once
    RealMeshNameRegistry reg2(4, hold);
    CHECK(reg2.check(zika, 0) == RealMeshNameRegistry::NAME_OK);
    NodeAddress zikaRenamed = zika;
    zikaRenamed.nodeId = "zile";
    CHECK(reg2.check(zikaRenamed, 1000) == RealMeshNameRegistry::NAME_OK);
    CHECK(reg2.size() == 1);
    NodeAddress other = makeNode("zika", "beograd", 40);
    CHECK(reg2.check(other, 2000) == RealMeshNameRegistry::NAME_OK);   // "zika" is free again

    // Full: the name heard longest ago is forgotten
    RealMeshNameRegistry small(2, hold);
    NodeAddress n1 = makeNode("n1", "x", 50), n2 = makeNode("n2", "x", 60), n3 = makeNode("n3", "x", 70);
    small.check(n1, 100);
    small.check(n2, 200);
    small.check(n1, 300);   // n1 heard again: n2 is now the oldest
    small.check(n3, 400);
    CHECK(small.size() == 2);
    CHECK(small.holds("n1@x", n1.uuid) && small.holds("n3@x", n3.uuid) && !small.holds("n2@x", n2.uuid));

    // Packets without a UUID (or name) are not judged
    NodeAddress blank = makeNode("mika", "beograd", 0);
    memset(blank.uuid.bytes, 0, RM_UUID_LENGTH);
    CHECK(reg.check(blank, t) == RealMeshNameRegistry::NAME_OK);
}

// ---------------------------------------------------------------------------
// Static route table (unit)
// ---------------------------------------------------------------------------

static void testStaticRouteTable() {
    RealMeshStaticRoutes routes;
    CHECK(routes.set("*", "divcibare@valjevo"));
    CHECK(routes.set("@novisad", "fruska@novisad"));
    CHECK(routes.set("Ana@Zemun", " kula@zemun "));   // names are matched without case

    CHECK(routes.lookup(makeNode("pera", "kraljevo", 1)) == "divcibare@valjevo");
    CHECK(routes.lookup(makeNode("pera", "novisad", 1)) == "fruska@novisad");
    CHECK(routes.lookup(makeNode("ana", "zemun", 1)) == "kula@zemun");
    CHECK(routes.lookup(makeNode("ANA", "ZEMUN", 1)) == "kula@zemun");
    CHECK(routes.lookup(makeNode("bora", "zemun", 1)) == "divcibare@valjevo");

    // Replacing and removing
    CHECK(routes.set("*", "rtanj@zajecar"));
    CHECK(routes.size() == 3);
    CHECK(routes.lookup(makeNode("pera", "kraljevo", 1)) == "rtanj@zajecar");
    CHECK(routes.remove("*"));
    CHECK(!routes.remove("*"));
    CHECK(routes.lookup(makeNode("pera", "kraljevo", 1)) == "");

    // Bad input is refused
    CHECK(!routes.set("", "a@b"));
    CHECK(!routes.set("**", "a@b"));
    CHECK(!routes.set("@", "a@b"));
    CHECK(!routes.set("@a@b", "a@b"));
    CHECK(!routes.set("*", "kula"));
    CHECK(!routes.set("*", "@zemun"));
    CHECK(!routes.set("*", "a@b>c@d"));
    CHECK(!routes.set("*", "a@b;c"));
    CHECK(!routes.set("a b@c", "a@b"));

    // Stored and read back
    String saved = routes.serialize();
    RealMeshStaticRoutes copy;
    copy.deserialize(saved);
    CHECK(copy.serialize() == saved);
    CHECK(copy.lookup(makeNode("ana", "zemun", 1)) == "kula@zemun");
    copy.deserialize("*>a@b;garbage;@x>;>c@d;@y>e@f");
    CHECK(copy.size() == 2);
    CHECK(copy.lookup(makeNode("q", "y", 1)) == "e@f");

    // At most eight
    RealMeshStaticRoutes full;
    for (int i = 0; i < 8; i++) CHECK(full.set(String("@s") + String(i), "a@b"));
    CHECK(!full.set("@s9", "a@b"));
    CHECK(full.set("@s3", "c@d"));   // replacing still works
}

// ---------------------------------------------------------------------------
// "Who hears me?"
// ---------------------------------------------------------------------------

static void testProbeNeighbours() {
    // A hears B, C and D; E is two hops away behind B
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "beograd", 3), d = sim.add("deki", "beograd", 4);
    int e = sim.add("eva", "beograd", 5);
    sim.link(a, b); sim.link(a, c); sim.link(a, d); sim.link(b, e);
    sim[d].router->setOwnStatus(NODE_STATIONARY);

    int callbacks = 0;
    std::vector<ProbeResult> got;
    sim[a].router->setProbeCallback([&](const std::vector<ProbeResult>& r) { callbacks++; got = r; });

    CHECK(sim[a].router->probeNeighbours());
    CHECK(sim[a].router->probeRunning());
    CHECK(!sim[a].router->probeNeighbours());   // one at a time
    sim.run(sim[a].router->probeWindowMs() + 2000);

    CHECK(!sim[a].router->probeRunning());
    CHECK(callbacks == 1);
    CHECK(got.size() == 3);
    bool sawB = false, sawC = false, sawD = false, sawE = false, dBackbone = false;
    for (auto& r : got) {
        String n = r.address.getFullAddress();
        if (n == "bora@beograd") sawB = true;
        if (n == "ceca@beograd") sawC = true;
        if (n == "deki@beograd") { sawD = true; dBackbone = r.backbone; }
        if (n == "eva@beograd") sawE = true;
        CHECK(r.theirRssi == -100 && r.ourRssi == -100);   // what the simulator reports
        CHECK(r.theirSnr > -5.1f && r.theirSnr < -4.9f);
    }
    CHECK(sawB && sawC && sawD && !sawE && dBackbone);
    // The question is never passed on, and each neighbour answers once: the
    // second round lists all three, so nobody answers it and it ends there
    CHECK(sim.totalTx(MSG_PROBE) == 2 && sim.countTx(a, MSG_PROBE) == 2);
    CHECK(sim.countTx(b, MSG_PROBE_REPLY) == 1 && sim.countTx(c, MSG_PROBE_REPLY) == 1);
    CHECK(sim.countTx(e, MSG_PROBE_REPLY) == 0);
    CHECK(sim.countTx(b, MSG_DATA) == 0);
    CHECK(sim[e].transmitted.empty());

    // Not again within a minute; then yes
    CHECK(!sim[a].router->probeNeighbours());
    sim.run(RM_PROBE_MIN_GAP_MS);
    CHECK(sim[a].router->probeNeighbours());
    sim.run(sim[a].router->probeWindowMs() + 2000);
    CHECK(callbacks == 2 && got.size() == 3);

    // B asks too: A answers B, and B's answers don't confuse A
    CHECK(sim[b].router->probeNeighbours());
    sim.run(sim[b].router->probeWindowMs() + 2000);
    CHECK(sim[b].router->getProbeResults().size() == 2);   // A and E
    CHECK(callbacks == 2);
}

// known: the neighbours talked before the question, so the asker knows
// how many to expect
static void probeCrowd(int neighbours, bool known, size_t& total, size_t& worst) {
    total = 0;
    worst = 99;
    for (uint32_t seed = 1; seed <= 6; seed++) {
        Sim sim;
        sim.airtimeModel = true;
        sim.rngState = seed * 7919;
        int a = sim.add("ana", "beograd", 1);
        for (int i = 0; i < neighbours; i++) {
            char name[12];
            snprintf(name, sizeof(name), "n%d", i);
            int n = sim.add(name, "beograd", (uint8_t)(10 + i * 3));
            sim.link(a, n);
        }
        sim.run(1000);
        if (known) {
            for (int i = 1; i <= neighbours; i++) {
                sim[i].router->sendAnnounce();
                sim.run(8000);
            }
            sim.run(20000);
        }
        CHECK(sim[a].router->probeNeighbours());
        sim.run(sim[a].router->probeWindowMs() + 5000);
        size_t answered = sim[a].router->getProbeResults().size();
        if (getenv("RM_DEBUG_PROBE"))
            printf("   seed %u: %zu answered, %zu questions, %zu answers sent, %zu collisions, slot %u\n", seed, answered,
                   sim.countTx(a, MSG_PROBE), sim.totalTx(MSG_PROBE_REPLY), sim.collisions, (unsigned)sim[a].router->probeWindowMs());
        total += answered;
        worst = std::min(worst, answered);
        CHECK(!sim[a].router->probeRunning());
        CHECK(answered <= (size_t)neighbours);
    }
}

static void testProbeAnswersAvoidEachOther() {
    // Realistic air: neighbours that can't hear each other answer the same
    // question. Random slots and later rounds (which list who was heard)
    // should bring nearly every answer through.
    size_t total, worst;
    probeCrowd(6, false, total, worst);
    printf("  probe, 6 unknown neighbours: %zu of 36 answers heard over 6 runs (worst %zu)\n", total, worst);
    CHECK(total >= 34);
    CHECK(worst >= 5);
    probeCrowd(12, true, total, worst);
    printf("  probe, 12 known neighbours: %zu of 72 answers heard over 6 runs (worst %zu)\n", total, worst);
    CHECK(total >= 66);
    CHECK(worst >= 10);
    probeCrowd(12, false, total, worst);
    printf("  probe, 12 unknown neighbours: %zu of 72 answers heard over 6 runs (worst %zu)\n", total, worst);
    CHECK(total >= 54);
}

// ---------------------------------------------------------------------------
// Name conflicts
// ---------------------------------------------------------------------------

struct NameNotice { NodeUUID holder; uint32_t ageMin; String by; };

static void watchNames(Sim& sim, int n, std::vector<NameNotice>& out) {
    sim[n].router->setNameConflictCallback([&out](const NodeUUID& h, uint32_t age, const NodeAddress& by) {
        out.push_back({h, age, by.getFullAddress()});
    });
}

static void testNameConflictOwnName() {
    // A has been "ana@beograd" for a while. N comes up with the same name
    // two hops away. A keeps the name; N is told.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim.run(600000);   // A runs ten minutes before N starts
    int n = sim.add("ana", "beograd", 9);
    sim.link(b, n);
    std::vector<NameNotice> toA, toN;
    watchNames(sim, a, toA);
    watchNames(sim, n, toN);

    sim[n].router->sendPublicMessage("zdravo, ja sam ana");
    sim.run(20000);

    CHECK(toN.size() == 1);
    CHECK(!toN.empty() && toN[0].holder == sim[a].address.uuid && toN[0].ageMin == 0);
    CHECK(toA.empty());
    CHECK(sim[n].router->isNameTaken());
    CHECK(!sim[a].router->isNameTaken());
    CHECK(sim[a].router->getNetworkStats().nameConflicts == 1);
    CHECK(sim.totalTx(MSG_NAME_CONFLICT) >= 1);

    // N, told, stops claiming the name: A talking doesn't bring a notice
    sim[a].router->sendPublicMessage("ja sam prava ana");
    sim.run(20000);
    CHECK(toA.empty());
    CHECK(sim[n].router->getNetworkStats().nameConflicts == 0);

    // One notice per node per ten minutes, however much it talks
    sim[n].router->sendPublicMessage("jos jednom");
    sim.run(20000);
    CHECK(sim[a].router->getNetworkStats().nameConflicts == 1);
}

static void testNameConflictBothLongRunning() {
    // Two nodes used the same name far apart, then meet: exactly one keeps it
    Sim sim;
    int x = sim.add("mika", "beograd", 3), y = sim.add("mika", "beograd", 7);
    std::vector<NameNotice> toX, toY;
    watchNames(sim, x, toX);
    watchNames(sim, y, toY);
    sim.run(30 * 60000);   // half an hour each, out of reach
    sim.link(x, y);
    sim[x].router->sendPublicMessage("iks");
    sim.run(5000);
    sim[y].router->sendPublicMessage("ipsilon");
    sim.run(20000);
    CHECK(sim[x].router->isNameTaken() != sim[y].router->isNameTaken());
    CHECK(toX.size() + toY.size() == 1);
    // Same running time: the lower UUID keeps the name (x: first byte 3)
    CHECK(!sim[x].router->isNameTaken());
}

static void testNameConflictBackboneRemembers() {
    // K is a backbone node. H was "mika@zemun", heard by K, then went
    // quiet. An hour later N turns up as "mika@zemun": K tells N, and K's
    // route still leads to H.
    Sim sim;
    int k = sim.add("kula", "zemun", 2), h = sim.add("mika", "zemun", 5);
    int n = sim.add("mika", "zemun", 11), c = sim.add("ceca", "zemun", 13);
    sim.link(k, h); sim.link(k, n); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    std::vector<NameNotice> toH, toN;
    watchNames(sim, h, toH);
    watchNames(sim, n, toN);
    sim[n].online = false;

    sim[h].router->sendPublicMessage("mika ovde");
    sim.run(10000);
    CHECK(sim[k].router->getNameRegistrySize() >= 1);
    sim[h].online = false;
    sim.run(3600000);

    sim[n].online = true;
    sim[n].router->sendPublicMessage("i ja sam mika");
    sim.run(20000);
    CHECK(toN.size() == 1);
    CHECK(!toN.empty() && toN[0].holder == sim[h].address.uuid);
    CHECK(!toN.empty() && toN[0].ageMin >= 59 && toN[0].ageMin <= 62);
    CHECK(!toN.empty() && toN[0].by == "kula@zemun");
    CHECK(sim[n].router->isNameTaken());
    RoutingEntry* route = sim[k].router->findRoute(sim[h].address);
    CHECK(route && route->destination.uuid == sim[h].address.uuid);
    // Other nodes are not bothered
    CHECK(toH.empty());
    CHECK(sim[k].router->getNetworkStats().nameConflicts == 1);

    // H comes back with its own UUID: no notice, it simply has its name
    sim[h].online = true;
    sim[h].router->sendPublicMessage("vratio sam se");
    sim.run(20000);
    CHECK(toH.empty());
    CHECK(sim[k].router->getNetworkStats().nameConflicts == 1);

    // H silent for more than 72 hours: the name is free for a new node
    sim[h].online = false;
    sim[n].online = false;
    fakeMillis += 73UL * 3600UL * 1000UL;
    int m = sim.add("mika", "zemun", 17);
    sim.link(k, m);
    std::vector<NameNotice> toM;
    watchNames(sim, m, toM);
    sim[m].router->sendPublicMessage("novi mika");
    sim.run(20000);
    CHECK(toM.empty());
    CHECK(!sim[m].router->isNameTaken());
    CHECK(sim[k].router->getNetworkStats().nameConflicts == 1);
    route = sim[k].router->findRoute(sim[m].address);
    CHECK(route && route->destination.uuid == sim[m].address.uuid);
}

// ---------------------------------------------------------------------------
// Static routes in the mesh
// ---------------------------------------------------------------------------

static void testStaticRouteUsedFirst() {
    // A - B - C - D, and E hears A and D. A's static route: everything via B.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    int e = sim.add("eva", "beograd", 5);
    sim.link(a, b); sim.link(b, c); sim.link(c, d); sim.link(a, e); sim.link(e, d);
    RealMeshStaticRoutes routes;
    CHECK(routes.set("*", "bora@beograd"));
    sim[a].router->setStaticRoutes(&routes);

    // A has to have heard B once (it learns B's short ID that way)
    sim[b].router->sendPublicMessage("bora ovde");
    sim.run(15000);
    for (int i = 0; i < 5; i++) sim[i].transmitted.clear();
    sim[d].inbox.clear();

    uint32_t id = sim[a].router->sendDirectMessage(sim[d].address, "preko Bore");
    sim.run(30000);
    CHECK(sim[d].inbox.size() == 1);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    // No route request first, and the first copy goes to B only
    CHECK(sim.countTx(a, MSG_ROUTE_REQUEST) == 0);
    CHECK(!sim[a].transmitted.empty() && sim[a].transmitted[0].header.messageType == MSG_DATA &&
          (sim[a].transmitted[0].header.routingFlags & ROUTE_DIRECT) &&
          sim[a].transmitted[0].header.nextHop == RealMeshRouter::shortId(sim[b].address));
    CHECK(sim.countTx(e, MSG_DATA) == 0);   // E heard A but wasn't chosen
    CHECK(sim[a].router->getNetworkStats().staticRouted == 1);

    // Without the static route, the same message starts with a route request
    Sim plain;
    int pa = plain.add("ana", "beograd", 1), pb = plain.add("bora", "beograd", 2);
    int pc = plain.add("ceca", "zemun", 3), pd = plain.add("deki", "zemun", 4);
    plain.link(pa, pb); plain.link(pb, pc); plain.link(pc, pd);
    plain[pb].router->sendPublicMessage("bora ovde");
    plain.run(15000);
    plain[pa].router->sendDirectMessage(plain[pd].address, "bez staticke");
    plain.run(30000);
    CHECK(plain.countTx(pa, MSG_ROUTE_REQUEST) == 1);
}

static void testStaticRouteDeadFallsBackToFlood() {
    // A's static route points at B, but B has gone. The first try is lost;
    // the retry floods and finds the way through X.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int x = sim.add("iks", "beograd", 3), c = sim.add("ceca", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(a, x); sim.link(x, c);
    RealMeshStaticRoutes routes;
    routes.set("@zemun", "bora@beograd");
    sim[a].router->setStaticRoutes(&routes);
    sim[b].router->sendPublicMessage("bora ovde");
    sim.run(15000);
    sim[b].online = false;
    sim[c].inbox.clear();
    for (int i = 0; i < 4; i++) sim[i].transmitted.clear();

    uint32_t id = sim[a].router->sendDirectMessage(sim[c].address, "bora je otisao");
    sim.run(120000);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim[a].deliveries.size() == 1 && sim[a].deliveries[0].first == id &&
          sim[a].deliveries[0].second == DELIVERY_DELIVERED);
    // First copy: static, to B. A later copy: flooded.
    bool firstStatic = false, laterFlood = false;
    for (size_t i = 0; i < sim[a].transmitted.size(); i++) {
        const MessagePacket& p = sim[a].transmitted[i];
        if (p.header.messageType != MSG_DATA) continue;
        if (!firstStatic && (p.header.routingFlags & ROUTE_DIRECT) &&
            p.header.nextHop == RealMeshRouter::shortId(sim[b].address)) firstStatic = true;
        if ((p.header.routingFlags & ROUTE_FLOOD) && (p.header.routingFlags & ROUTE_RETRY)) laterFlood = true;
    }
    CHECK(firstStatic && laterFlood);
    CHECK(sim.countTx(x, MSG_DATA) >= 1);
}

static void testStaticRouteNeedsAHeardNeighbour() {
    // A static route through a node never heard can't be used (no short
    // ID): A asks the way as usual
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, b); sim.link(b, c);
    RealMeshStaticRoutes routes;
    routes.set("*", "rtanj@zajecar");
    sim[a].router->setStaticRoutes(&routes);
    sim[a].router->sendDirectMessage(sim[c].address, "pitam put");
    sim.run(30000);
    CHECK(sim.countTx(a, MSG_ROUTE_REQUEST) == 1);
    CHECK(sim[c].inbox.size() == 1);
    CHECK(sim[a].router->getNetworkStats().staticRouted == 0);
}

static void testStaticRouteNeverBouncesBack() {
    // B's static default points back at A. A hands B a message for D that
    // B doesn't know the way to: B must flood it, not return it to A.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(c, d);
    RealMeshStaticRoutes routesA, routesB;
    routesA.set("*", "bora@beograd");
    routesB.set("*", "ana@beograd");
    sim[a].router->setStaticRoutes(&routesA);
    sim[b].router->setStaticRoutes(&routesB);
    sim[a].router->sendPublicMessage("ana ovde");
    sim[b].router->sendPublicMessage("bora ovde");
    sim.run(15000);
    for (int i = 0; i < 4; i++) sim[i].transmitted.clear();

    sim[a].router->sendDirectMessage(sim[d].address, "ne vracaj");
    sim.run(30000);
    if (getenv("RM_DEBUG_BOUNCE")) {
        for (int i = 0; i < 4; i++) for (auto& p : sim[i].transmitted)
            printf("   node %d type %d flags %02x next %02x hop %d\n", i, p.header.messageType, p.header.routingFlags, p.header.nextHop, p.header.hopCount);
    }
    CHECK(countText(sim[d], "ne vracaj") == 1);
    bool bFlooded = false, bBounced = false;
    for (auto& p : sim[b].transmitted) {
        if (p.header.messageType != MSG_DATA) continue;
        if (p.header.routingFlags & ROUTE_FLOOD) bFlooded = true;
        if ((p.header.routingFlags & ROUTE_DIRECT) && p.header.nextHop == RealMeshRouter::shortId(sim[a].address))
            bBounced = true;
    }
    CHECK(bFlooded && !bBounced);
}

static void runV07Tests() {
    testNameRegistry();
    testStaticRouteTable();
    testProbeNeighbours();
    testProbeAnswersAvoidEachOther();
    testNameConflictOwnName();
    testNameConflictBothLongRunning();
    testNameConflictBackboneRemembers();
    testStaticRouteUsedFirst();
    testStaticRouteDeadFallsBackToFlood();
    testStaticRouteNeedsAHeardNeighbour();
    testStaticRouteNeverBouncesBack();
}
