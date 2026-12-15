// Tests for 0.9.0: ROUTE_ANNOUNCE "back" and per-type priorities

// ---------------------------------------------------------------------------
// ROUTE_ANNOUNCE "back": the node that reported a broken way says when it
// works again
// ---------------------------------------------------------------------------

// S - A - B - C - D, no other way. Routes to D are learned through C.
struct BackNet {
    Sim sim;
    int s, a, b, c, d;
    std::vector<std::pair<String, uint8_t>> backs;   // S's route-back callbacks
    BackNet() {
        s = sim.add("sava", "x", 1); a = sim.add("ana", "x", 2); b = sim.add("bora", "x", 3);
        c = sim.add("ceca", "x", 4); d = sim.add("deki", "x", 5);
        sim.link(s, a); sim.link(a, b); sim.link(b, c); sim.link(c, d);
        for (int n : {s, a, b, c, d}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
        sim[s].router->setRouteBackCallback([this](const NodeAddress& to, uint8_t hops) {
            backs.push_back({ to.getFullAddress(), hops });
        });
        uint32_t first = sim[s].router->sendDirectMessage(sim[d].address, "prva");
        sim.run(20000);
        CHECK(state(first) == DELIVERY_DELIVERED);
    }
    int state(uint32_t id) {
        for (auto& x : sim[s].deliveries) if (x.first == id) return x.second;
        return -1;
    }
    // C goes away, S writes to D: B reports the break, the message fails
    uint32_t breakAndFail() {
        sim[c].online = false;
        sim.run(RM_ROUTE_LOST_SILENCE_MS + 5000);
        if (getenv("RM_DEBUG_V09")) Serial.quiet = false;
        uint32_t id = sim[s].router->sendDirectMessage(sim[d].address, "druga");
        sim.run(400000);
        Serial.quiet = true;
        CHECK(state(id) == DELIVERY_FAILED);
        if (state(id) != DELIVERY_FAILED) printf("  state %d\n", state(id));
        CHECK(sim[b].router->getNetworkStats().routesLostSent == 1);
        return id;
    }
};

static void testRouteBackAfterRelayReturns() {
    BackNet net;
    Sim& sim = net.sim;
    net.breakAndFail();
    CHECK(sim[net.b].router->getLostReportCount() == 1);
    CHECK(sim[net.s].router->findRoute(sim[net.d].address) == nullptr);

    // C is back and says something; B hears it, asks for the way to D and
    // tells S, once
    sim[net.c].online = true;
    sim[net.c].router->sendPublicMessage("evo me opet");
    sim.run(30000);
    CHECK(sim[net.b].router->getNetworkStats().routesBackSent == 1);
    CHECK(sim[net.s].router->getNetworkStats().routesBackHeard == 1);
    CHECK(sim[net.b].router->getLostReportCount() == 0);
    CHECK(net.backs.size() == 1);
    CHECK(!net.backs.empty() && net.backs[0].first == sim[net.d].address.getFullAddress());
    CHECK(!net.backs.empty() && net.backs[0].second == 2);   // B - C - D
    // S and A, which passed the notice on, know the way again
    RoutingEntry* route = sim[net.s].router->findRoute(sim[net.d].address);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[net.a].address));
    CHECK(route && route->hopCount == 4);
    route = sim[net.a].router->findRoute(sim[net.d].address);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[net.b].address));

    // The next message goes straight along the route, no flood needed
    sim[net.s].transmitted.clear();
    uint32_t id = sim[net.s].router->sendDirectMessage(sim[net.d].address, "treca");
    sim.run(20000);
    CHECK(net.state(id) == DELIVERY_DELIVERED);
    bool flooded = false;
    for (const MessagePacket& p : sim[net.s].transmitted) {
        if (p.header.messageType == MSG_DATA && (p.header.routingFlags & ROUTE_FLOOD)) flooded = true;
    }
    CHECK(!flooded);
    // Nothing more is announced later
    sim.run(120000);
    CHECK(sim[net.b].router->getNetworkStats().routesBackSent == 1);
}

static void testRouteBackFromDestinationTraffic() {
    // C is back but only D speaks (C just relays it): that is enough
    BackNet net;
    Sim& sim = net.sim;
    net.breakAndFail();
    sim[net.c].online = true;
    sim[net.d].router->sendPublicMessage("deki ponovo");
    sim.run(30000);
    CHECK(sim[net.s].router->getNetworkStats().routesBackHeard == 1);
    CHECK(sim[net.b].router->getNetworkStats().routesBackSent == 1);
    uint32_t id = sim[net.s].router->sendDirectMessage(sim[net.d].address, "opet");
    sim.run(20000);
    CHECK(net.state(id) == DELIVERY_DELIVERED);
}

static void testNoRouteBackWhenTheyTalkedAgain() {
    // The detour found D: an ACK from D to S passed B, so B says nothing
    // when C comes back
    Sim sim;
    int s = sim.add("sava", "x", 1), a = sim.add("ana", "x", 2), b = sim.add("bora", "x", 3);
    int c = sim.add("ceca", "x", 4), d = sim.add("deki", "x", 5), e = sim.add("eki", "x", 6);
    sim.link(s, a); sim.link(a, b); sim.link(b, c); sim.link(c, d);
    sim[e].online = false;
    for (int n : {s, a, b, c, d}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
    sim[s].router->sendDirectMessage(sim[d].address, "prva");
    sim.run(20000);
    sim.link(b, e); sim.link(e, d);
    sim[e].online = true;
    sim[e].router->sendPublicMessage("i ja");
    sim.run(10000);
    sim[c].online = false;
    sim.run(RM_ROUTE_LOST_SILENCE_MS + 5000);
    sim[s].router->sendDirectMessage(sim[d].address, "druga");
    sim.run(60000);
    CHECK(sim[b].router->getNetworkStats().routesLostSent == 1);
    CHECK(sim[b].router->getLostReportCount() == 0);
    sim[c].online = true;
    sim[c].router->sendPublicMessage("tu sam");
    sim.run(30000);
    CHECK(sim[b].router->getNetworkStats().routesBackSent == 0);
    CHECK(sim[s].router->getNetworkStats().routesBackHeard == 0);
}

static void testRouteBackWindowEnds() {
    BackNet net;
    Sim& sim = net.sim;
    net.breakAndFail();
    CHECK(sim[net.b].router->getLostReportCount() == 1);
    // Long after: B forgets whom it told, and C's return goes unannounced
    fakeMillis += RM_ROUTE_BACK_WINDOW_MS + 1000;
    sim.run(2000);
    CHECK(sim[net.b].router->getLostReportCount() == 0);
    sim[net.c].online = true;
    sim[net.c].router->sendPublicMessage("kasno");
    sim.run(30000);
    CHECK(sim[net.b].router->getNetworkStats().routesBackSent == 0);
}

static void testRouteBackIgnoresJunk() {
    Sim sim;
    int a = sim.add("ana", "x", 1), b = sim.add("bora", "x", 2), c = sim.add("ceca", "x", 3);
    sim.link(a, b); sim.link(b, c);
    for (int n : {a, b, c}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
    int heardBefore = sim[a].router->getNetworkStats().routesBackHeard;
    struct Case { std::vector<uint8_t> body; };
    std::vector<std::vector<uint8_t>> bodies = {
        {2},                                                  // too short
        {2, 0, 0,0,0,0,0,0,0,0, 'z','@','x'},                 // 0 hops
        {2, 2, 0,0,0,0,0,0,0,0, 'z','x'},                     // no @
        {2, 2, 0,0,0,0,0,0,0,0, 'a','n','a','@','x'},         // ourselves
    };
    uint32_t idn = 0x7200;
    for (const auto& body : bodies) {
        MessagePacket p = RealMeshPacket::createDataPacket(sim[b].address, sim[a].address, "", PRIORITY_CONTROL);
        p.header.messageType = MSG_ROUTE_ANNOUNCE;
        p.header.messageId = idn++;
        memcpy(p.payload, body.data(), body.size());
        p.header.payloadLength = (uint16_t)body.size();
        sim[a].router->processIncomingPacket(p, -60, 5.0f);
    }
    CHECK(sim[a].router->getNetworkStats().routesBackHeard == (uint32_t)heardBefore);
    NodeAddress z; z.nodeId = "z"; z.subdomain = "x";
    CHECK(sim[a].router->findRoute(z) == nullptr);
    // A good one teaches the way, through whoever passed it on
    MessagePacket p = RealMeshPacket::createDataPacket(sim[b].address, sim[a].address, "", PRIORITY_CONTROL);
    p.header.messageType = MSG_ROUTE_ANNOUNCE;
    p.header.messageId = 0x7300;
    uint8_t ok[] = {2, 3, 0,0,0,0,0,0,0,0, 'z','@','x'};
    memcpy(p.payload, ok, sizeof(ok));
    p.header.payloadLength = sizeof(ok);
    sim[a].router->processIncomingPacket(p, -60, 5.0f);
    RoutingEntry* route = sim[a].router->findRoute(z);
    CHECK(route && route->nextHopId == RealMeshRouter::shortId(sim[b].address) && route->hopCount == 4);
    CHECK(sim[a].router->getNetworkStats().routesBackHeard == (uint32_t)heardBefore + 1);
}

// ---------------------------------------------------------------------------
// Per-type priorities
// ---------------------------------------------------------------------------

static void testPrioritiesDefaultsAndText() {
    RealMeshPriorities p;
    CHECK(p.isDefault());
    CHECK(p.publicMsg == PRIORITY_PUBLIC && p.channel == PRIORITY_PUBLIC && p.direct == PRIORITY_DIRECT);
    CHECK(p.announce == PRIORITY_CONTROL && p.globalCap == RM_PRIORITY_GLOBAL_CAP);
    CHECK(p.serialize() == "64,64,128,32,128");
    CHECK(RealMeshPriorities::deserialize(p.serialize()) == p);
    RealMeshPriorities q;
    q.publicMsg = 90; q.channel = 70; q.direct = 150; q.announce = 180; q.globalCap = 100;
    CHECK(RealMeshPriorities::deserialize(q.serialize()) == q);
    CHECK(!q.isDefault());
    // Junk gives the defaults
    for (const char* bad : {"", "1,2,3,4", "1,2,3,4,5,6", "a,2,3,4,5", "1,,3,4,5", "1,2,3,4,5,", "1000,2,3,4,5",
                            " 1,2,3,4,5", "-1,2,3,4,5"}) {
        CHECK(RealMeshPriorities::deserialize(bad).isDefault());
    }
    // Out-of-range values are brought into range
    RealMeshPriorities r = RealMeshPriorities::deserialize("0,250,10,255,20");
    CHECK(r.publicMsg == RealMeshPriorities::TYPE_MIN);
    CHECK(r.channel == RealMeshPriorities::TYPE_MAX);
    CHECK(r.direct == RealMeshPriorities::DIRECT_MIN);
    CHECK(r.announce == RealMeshPriorities::TYPE_MAX);
    CHECK(r.globalCap == RealMeshPriorities::CAP_MIN);
    // Nothing set by type ever reaches "important" or SOS
    CHECK(RealMeshPriorities::TYPE_MAX < PRIORITY_IMPORTANT);
}

static uint8_t lastPriorityOf(Sim& sim, int n, uint8_t type) {
    uint8_t found = 0;
    for (const MessagePacket& p : sim[n].transmitted) if (p.header.messageType == type) found = p.header.priority;
    return found;
}

static void testRouterUsesPrioritiesByType() {
    Sim sim;
    int a = sim.add("ana", "x", 1), b = sim.add("bob", "x", 2);
    sim.link(a, b);
    sim[b].router->sendPublicMessage("tu sam");
    sim.run(5000);
    RealMeshPriorities p;
    p.publicMsg = 90; p.direct = 160; p.announce = 120; p.channel = 75;
    sim[a].router->setPriorities(p);
    CHECK(sim[a].router->getPriorities() == p);

    sim[a].router->sendPublicMessage("javno");
    sim.run(5000);
    CHECK(!sim[b].inboxPriority.empty() && sim[b].inboxPriority.back() == 90);
    sim[a].router->sendDirectMessage(sim[b].address, "licno");
    sim.run(5000);
    CHECK(sim[b].inboxPriority.back() == 160);
    // Asked per message still wins
    sim[a].router->sendDirectMessage(sim[b].address, "vazno", false, PRIORITY_IMPORTANT);
    sim.run(5000);
    CHECK(sim[b].inboxPriority.back() == PRIORITY_IMPORTANT);
    sim[a].transmitted.clear();
    sim[a].router->sendAnnounce();
    sim.run(5000);
    CHECK(lastPriorityOf(sim, a, MSG_HEARTBEAT) == 120);
    // A private channel
    uint8_t key[RealMeshChannels::KEY_SIZE] = {7};
    CHECK(sim[a].channels.add("kuca", key));
    CHECK(sim[b].channels.add("kuca", key));
    sim[a].router->sendChannelMessage("kuca", "za ukucane");
    sim.run(5000);
    CHECK(sim[b].inboxPriority.back() == 75);

    // Values out of range are clamped, not refused
    RealMeshPriorities wild;
    wild.publicMsg = 0; wild.direct = 20; wild.announce = 250; wild.globalCap = 10;
    sim[a].router->setPriorities(wild);
    CHECK(sim[a].router->getPriorities().publicMsg == RealMeshPriorities::TYPE_MIN);
    CHECK(sim[a].router->getPriorities().direct == RealMeshPriorities::DIRECT_MIN);
    CHECK(sim[a].router->getPriorities().announce == RealMeshPriorities::TYPE_MAX);
    CHECK(sim[a].router->getPriorities().globalCap == RealMeshPriorities::CAP_MIN);
}

static void testBackboneFlattensByType() {
    // A (beograd) - K (backbone, zemun) - B (zemun). A uses high local
    // priorities; K lowers them for zemun: public and announces to an
    // ordinary public priority, direct messages to K's own global cap.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "zemun", 2);
    int b = sim.add("bob", "zemun", 3), c = sim.add("ceca", "zemun", 4);
    sim.link(a, k); sim.link(k, b); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    RealMeshPriorities kp;
    kp.globalCap = 100;
    sim[k].router->setPriorities(kp);
    for (int n : {b, c}) sim[n].router->sendPublicMessage("zdravo");
    sim.run(20000);
    RealMeshPriorities ap;
    ap.publicMsg = 180; ap.direct = 170; ap.announce = 180;
    sim[a].router->setPriorities(ap);
    sim[c].router->setPriorities(ap);

    sim[a].router->sendPublicMessage("javno iz beograda");
    sim.run(20000);
    CHECK(!sim[b].inbox.empty() && sim[b].inbox.back().text == "javno iz beograda");
    CHECK(sim[b].inboxPriority.back() == PRIORITY_PUBLIC);
    sim[a].router->sendDirectMessage(sim[b].address, "licno iz beograda");
    sim.run(30000);
    CHECK(sim[b].inbox.back().text == "licno iz beograda");
    CHECK(sim[b].inboxPriority.back() == 100);
    sim[k].transmitted.clear();
    sim[a].router->sendAnnounce();
    sim.run(20000);
    uint8_t relayed = lastPriorityOf(sim, k, MSG_HEARTBEAT);
    CHECK(relayed == PRIORITY_PUBLIC);
    // Zemun's own C keeps its local priorities through K
    sim[c].router->sendPublicMessage("javno iz zemuna");
    sim.run(20000);
    CHECK(sim[b].inbox.back().text == "javno iz zemuna");
    CHECK(sim[b].inboxPriority.back() == 180);
    // A cap above PRIORITY_PUBLIC never raises public messages: they stay
    // at most an ordinary public priority out of their subdomain
    kp.globalCap = 254;
    sim[k].router->setPriorities(kp);
    sim[a].router->sendPublicMessage("opet javno");
    sim.run(20000);
    CHECK(sim[b].inboxPriority.back() == PRIORITY_PUBLIC);
    sim[a].router->sendDirectMessage(sim[b].address, "opet licno");
    sim.run(30000);
    CHECK(sim[b].inboxPriority.back() == 170);
}

static void runV09Tests() {
    testRouteBackAfterRelayReturns();
    testRouteBackFromDestinationTraffic();
    testNoRouteBackWhenTheyTalkedAgain();
    testRouteBackWindowEnds();
    testRouteBackIgnoresJunk();
    testPrioritiesDefaultsAndText();
    testRouterUsesPrioritiesByType();
    testBackboneFlattensByType();
}
