// Tests for 0.10.0: backbone filtering (blocked senders, filtered types)

static MessagePacket filterPacket(const char* fromId, const char* fromSub, const char* toId, const char* toSub,
                                  MessageType type, uint8_t flags = ROUTE_FLOOD, uint8_t priority = PRIORITY_PUBLIC) {
    MessagePacket p = {};
    p.header.messageType = type;
    p.header.routingFlags = flags;
    p.header.priority = priority;
    p.source.nodeId = fromId;
    p.source.subdomain = fromSub;
    p.destination.nodeId = toId;
    p.destination.subdomain = toSub;
    return p;
}

static void testFilterRulesAndText() {
    RealMeshBackboneFilter f;
    CHECK(f.isDefault());
    CHECK(f.serialize() == "0000|");
    CHECK(f.block("Ana@Beograd"));
    CHECK(!f.block("ana@beograd"));           // already there
    CHECK(f.block(" @spam "));
    CHECK(!f.block("ana"));                   // no subdomain
    CHECK(!f.block("ana@"));
    CHECK(!f.block("a@b@c"));
    CHECK(!f.block("ana beograd@x"));
    CHECK(!f.block("*"));
    CHECK(!f.block("ana@beograd,x"));
    CHECK(f.senders().size() == 2);
    f.dropPublic = true; f.dropAnnounces = true;
    CHECK(!f.isDefault());
    CHECK(f.serialize() == "1001|ana@beograd,@spam");
    RealMeshBackboneFilter back = RealMeshBackboneFilter::deserialize(f.serialize());
    CHECK(back.serialize() == f.serialize());
    CHECK(back.dropPublic && !back.dropChannels && !back.dropTraces && back.dropAnnounces);
    CHECK(back.unblock("ANA@beograd"));
    CHECK(!back.unblock("ana@beograd"));
    CHECK(back.senders().size() == 1);
    // Garbage gives no filter at all
    for (const char* junk : {"", "1", "10010", "1002|x@y", "abcd|", "1111x@y", "11111|"}) {
        CHECK(RealMeshBackboneFilter::deserialize(junk).isDefault());
    }
    // Bad entries in a good text are skipped
    RealMeshBackboneFilter mixed = RealMeshBackboneFilter::deserialize("0100|ok@x,bad,@sub,,a b@c");
    CHECK(mixed.dropChannels && mixed.senders().size() == 2);
    // At most 16 senders
    RealMeshBackboneFilter full;
    for (int i = 0; i < 20; i++) full.block(String("n") + String(i) + "@x");
    CHECK(full.senders().size() == RealMeshBackboneFilter::MAX_SENDERS);
}

static void testFilterCommandWords() {
    RealMeshBackboneFilter f;
    CHECK(f.command("block Ana@Beograd"));
    CHECK(f.command("  block @spam "));
    CHECK(!f.command("block @spam"));         // already there
    CHECK(!f.command("block nobody"));
    CHECK(f.command("public on"));
    CHECK(f.command("Traces ON"));
    CHECK(!f.command("public maybe"));
    CHECK(!f.command("everything on"));
    CHECK(!f.command("block"));
    CHECK(!f.command(""));
    CHECK(f.serialize() == "1010|ana@beograd,@spam");
    CHECK(f.command("unblock ana@beograd"));
    CHECK(!f.command("unblock ana@beograd"));
    CHECK(f.command("public off"));
    CHECK(f.serialize() == "0010|@spam");
    CHECK(f.command("channels on") && f.command("announces on"));
    CHECK(f.serialize() == "0111|@spam");
    CHECK(f.command("clear"));
    CHECK(f.isDefault());
}

static void testFilterVerdicts() {
    typedef RealMeshBackboneFilter F;
    F f;
    // No filter: everything passes
    CHECK(f.judge(filterPacket("ana", "beograd", "", "", MSG_DATA), "zemun") == F::PASS);

    f.block("lola@zemun");     // one of our own
    f.block("@spam");          // a whole subdomain
    // Our blocked node may still talk to its own subdomain
    CHECK(f.judge(filterPacket("lola", "zemun", "bora", "zemun", MSG_DATA, ROUTE_DIRECT, PRIORITY_DIRECT), "zemun") == F::PASS);
    CHECK(f.judge(filterPacket("lola", "zemun", "bora", "zemun", MSG_ACK, ROUTE_DIRECT), "zemun") == F::PASS);
    // ... but not to everyone, nor out of the subdomain
    CHECK(f.judge(filterPacket("lola", "zemun", "", "", MSG_DATA), "zemun") == F::BLOCKED_SENDER);
    CHECK(f.judge(filterPacket("lola", "zemun", "", "", MSG_HEARTBEAT), "zemun") == F::BLOCKED_SENDER);
    CHECK(f.judge(filterPacket("lola", "zemun", "ana", "beograd", MSG_DATA, ROUTE_DIRECT, PRIORITY_DIRECT), "zemun") == F::BLOCKED_SENDER);
    CHECK(f.judge(filterPacket("Lola", "Zemun", "ana", "beograd", MSG_ROUTE_REQUEST), "zemun") == F::BLOCKED_SENDER);
    // A whole blocked subdomain, whatever it sends
    CHECK(f.judge(filterPacket("x", "spam", "bora", "zemun", MSG_DATA, ROUTE_DIRECT, PRIORITY_DIRECT), "zemun") == F::BLOCKED_SENDER);
    CHECK(f.judge(filterPacket("x", "spam", "y", "spam", MSG_DATA, ROUTE_DIRECT), "zemun") == F::BLOCKED_SENDER);
    // SOS always goes through
    CHECK(f.judge(filterPacket("lola", "zemun", "", "", MSG_DATA, ROUTE_FLOOD, PRIORITY_EMERGENCY), "zemun") == F::PASS);
    CHECK(f.judge(filterPacket("x", "spam", "", "", MSG_DATA, ROUTE_FLOOD, PRIORITY_EMERGENCY), "zemun") == F::PASS);
    // Others pass
    CHECK(f.judge(filterPacket("ana", "beograd", "", "", MSG_DATA), "zemun") == F::PASS);

    F t;
    t.dropPublic = t.dropChannels = t.dropTraces = t.dropAnnounces = true;
    // Our own subdomain is never filtered by type
    CHECK(t.judge(filterPacket("bora", "zemun", "", "", MSG_DATA), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("bora", "zemun", "", "", MSG_DATA, ROUTE_FLOOD | ROUTE_CHANNEL), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("bora", "zemun", "", "", MSG_HEARTBEAT), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("bora", "zemun", "ceca", "zemun", MSG_TRACE), "zemun") == F::PASS);
    // Other subdomains' public, channels, announces and traces stay here
    CHECK(t.judge(filterPacket("ana", "beograd", "", "", MSG_DATA), "zemun") == F::FILTERED_TYPE);
    CHECK(t.judge(filterPacket("ana", "beograd", "", "", MSG_DATA, ROUTE_FLOOD | ROUTE_CHANNEL), "zemun") == F::FILTERED_TYPE);
    CHECK(t.judge(filterPacket("ana", "beograd", "", "", MSG_HEARTBEAT), "zemun") == F::FILTERED_TYPE);
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_TRACE), "zemun") == F::FILTERED_TYPE);
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_TRACE_REPLY), "zemun") == F::FILTERED_TYPE);
    // A trace from us to another subdomain crosses too
    CHECK(t.judge(filterPacket("bora", "zemun", "ana", "beograd", MSG_TRACE), "zemun") == F::FILTERED_TYPE);
    // A broadcast to one other subdomain crosses
    CHECK(t.judge(filterPacket("bora", "zemun", "", "beograd", MSG_DATA), "zemun") == F::FILTERED_TYPE);
    // Direct messages, ACKs and routing always pass the type filter
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_DATA, ROUTE_DIRECT, PRIORITY_DIRECT), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_ACK, ROUTE_DIRECT), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_ROUTE_REQUEST), "zemun") == F::PASS);
    CHECK(t.judge(filterPacket("ana", "beograd", "bora", "zemun", MSG_KEY_REQUEST), "zemun") == F::PASS);
    // Only the chosen types
    F only;
    only.dropAnnounces = true;
    CHECK(only.judge(filterPacket("ana", "beograd", "", "", MSG_DATA), "zemun") == F::PASS);
    CHECK(only.judge(filterPacket("ana", "beograd", "", "", MSG_HEARTBEAT), "zemun") == F::FILTERED_TYPE);
}

// A (beograd) - K (backbone, zemun) - B (zemun) - C (zemun); A2 (beograd)
// also next to K. Only K joins beograd to zemun.
struct BridgeNet {
    Sim sim;
    int a, a2, k, b, c;
    BridgeNet() {
        a = sim.add("ana", "beograd", 1); a2 = sim.add("aca", "beograd", 6);
        k = sim.add("kula", "zemun", 2); b = sim.add("bora", "zemun", 3); c = sim.add("ceca", "zemun", 4);
        sim.link(a, k); sim.link(a2, k); sim.link(a, a2); sim.link(k, b); sim.link(b, c);
        sim[k].router->setOwnStatus(NODE_STATIONARY);
        for (int n : {a, a2, k, b, c}) { sim[n].router->sendPublicMessage("hi"); sim.run(5000); }
        sim.run(20000);
    }
    void filter(const RealMeshBackboneFilter& f) { sim[k].router->setBackboneFilter(f); }
    int count(int n, const char* text) {
        int x = 0;
        for (auto& m : sim[n].inbox) if (m.text == text) x++;
        return x;
    }
    int state(int n, uint32_t id) {
        for (auto& x : sim[n].deliveries) if (x.first == id) return x.second;
        return -1;
    }
};

static void testBackboneBlocksSender() {
    BridgeNet net;
    Sim& sim = net.sim;
    RealMeshBackboneFilter f;
    CHECK(f.block("ana@beograd"));
    net.filter(f);

    sim[net.a].router->sendPublicMessage("od ane");
    sim.run(30000);
    CHECK(net.count(net.a2, "od ane") == 1);    // her neighbour still hears her
    CHECK(net.count(net.b, "od ane") == 0);
    CHECK(net.count(net.c, "od ane") == 0);
    CHECK(sim[net.k].router->getNetworkStats().filteredSenders >= 1);

    uint32_t id = sim[net.a].router->sendDirectMessage(sim[net.b].address, "licno od ane");
    sim.run(400000);
    CHECK(net.count(net.b, "licno od ane") == 0);
    CHECK(net.state(net.a, id) == DELIVERY_FAILED);

    // Aca is not blocked
    uint32_t aca = sim[net.a2].router->sendDirectMessage(sim[net.b].address, "od ace");
    sim.run(60000);
    CHECK(net.count(net.b, "od ace") == 1);
    CHECK(net.state(net.a2, aca) == DELIVERY_DELIVERED);
    // Zemun's own public messages still reach Ana through K
    sim[net.c].router->sendPublicMessage("iz zemuna");
    sim.run(30000);
    CHECK(net.count(net.a, "iz zemuna") == 1);

    // An SOS from Ana always gets through
    sim[net.a].router->sendEmergencyMessage("SOS ana", 1);
    sim.run(60000);
    CHECK(net.count(net.b, "SOS ana") >= 1);

    // The whole of beograd
    CHECK(f.block("@beograd"));
    net.filter(f);
    sim[net.a2].router->sendPublicMessage("od ace javno");
    sim.run(30000);
    CHECK(net.count(net.b, "od ace javno") == 0);
    // Unblocked again: back to normal
    net.filter(RealMeshBackboneFilter());
    sim[net.a].router->sendPublicMessage("opet ana");
    sim.run(30000);
    CHECK(net.count(net.c, "opet ana") == 1);
}

static void testBackboneBlocksOwnNodeOutward() {
    // A blocked zemun node can still write to zemun, but nothing it sends
    // goes out to beograd or to everyone through K
    BridgeNet net;
    Sim& sim = net.sim;
    // B and C only hear each other and K; make C reach B directly
    RealMeshBackboneFilter f;
    CHECK(f.block("bora@zemun"));
    net.filter(f);
    uint32_t local = sim[net.b].router->sendDirectMessage(sim[net.c].address, "komsiji");
    sim.run(60000);
    CHECK(net.count(net.c, "komsiji") == 1);
    CHECK(net.state(net.b, local) == DELIVERY_DELIVERED);
    uint32_t out = sim[net.b].router->sendDirectMessage(sim[net.a].address, "u beograd");
    sim.run(400000);
    CHECK(net.count(net.a, "u beograd") == 0);
    CHECK(net.state(net.b, out) == DELIVERY_FAILED);
    sim[net.b].router->sendPublicMessage("svima");
    sim.run(30000);
    CHECK(net.count(net.c, "svima") == 1);      // C hears B itself
    CHECK(net.count(net.a, "svima") == 0);
}

static void testBackboneFiltersTypes() {
    BridgeNet net;
    Sim& sim = net.sim;
    RealMeshBackboneFilter f;
    f.dropPublic = true;
    net.filter(f);
    sim[net.a].router->sendPublicMessage("beograd javno");
    sim.run(30000);
    CHECK(net.count(net.b, "beograd javno") == 0);
    CHECK(sim[net.k].router->getNetworkStats().filteredTypes >= 1);
    // Zemun's own public messages still go out to beograd
    sim[net.b].router->sendPublicMessage("zemun javno");
    sim.run(30000);
    CHECK(net.count(net.a, "zemun javno") == 1);
    // Direct messages across are untouched
    uint32_t id = sim[net.a].router->sendDirectMessage(sim[net.c].address, "licno");
    sim.run(60000);
    CHECK(net.count(net.c, "licno") == 1);
    CHECK(net.state(net.a, id) == DELIVERY_DELIVERED);

    // Announces from beograd
    f.dropAnnounces = true;
    net.filter(f);
    size_t before = 0, after = 0;
    for (auto& p : sim[net.k].transmitted)
        if (p.header.messageType == MSG_HEARTBEAT && p.source.subdomain == "beograd") before++;
    sim[net.a].router->sendAnnounce();
    sim.run(30000);
    for (auto& p : sim[net.k].transmitted)
        if (p.header.messageType == MSG_HEARTBEAT && p.source.subdomain == "beograd") after++;
    CHECK(after == before);
    // ... but our own announces still go everywhere
    size_t ownBefore = sim.countTx(net.k, MSG_HEARTBEAT);
    sim[net.b].router->sendAnnounce();
    sim.run(30000);
    CHECK(sim.countTx(net.k, MSG_HEARTBEAT) == ownBefore + 1);

    // Traces across subdomains, both ways
    f.dropTraces = true;
    net.filter(f);
    int results = 0, ok = 0;
    sim[net.a].router->setTraceCallback([&](uint32_t, const NodeAddress&, bool good,
                                            const std::vector<TraceHop>&, const std::vector<TraceHop>&) {
        results++;
        if (good) ok++;
    });
    sim[net.a].router->sendTrace(sim[net.c].address);
    sim.run(120000);
    CHECK(ok == 0);
    int zr = 0, zok = 0;
    sim[net.b].router->setTraceCallback([&](uint32_t, const NodeAddress&, bool good,
                                            const std::vector<TraceHop>&, const std::vector<TraceHop>&) {
        zr++;
        if (good) zok++;
    });
    sim[net.b].router->sendTrace(sim[net.a].address);
    sim.run(120000);
    CHECK(zok == 0);
    // Within zemun traces still work
    sim[net.b].router->sendTrace(sim[net.c].address);
    sim.run(120000);
    CHECK(zok == 1);
}

static void testBackboneFiltersChannels() {
    BridgeNet net;
    Sim& sim = net.sim;
    uint8_t key[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(i * 3 + 7);
    CHECK(sim[net.a].channels.add("drustvo", key));
    CHECK(sim[net.c].channels.add("drustvo", key));
    sim[net.a].router->sendChannelMessage("drustvo", "kanal 1");
    sim.run(30000);
    CHECK(net.count(net.c, "kanal 1") == 1);
    RealMeshBackboneFilter f;
    f.dropChannels = true;
    net.filter(f);
    sim[net.a].router->sendChannelMessage("drustvo", "kanal 2");
    sim.run(30000);
    CHECK(net.count(net.c, "kanal 2") == 0);
    // Svet is not touched by the channel filter
    sim[net.a].router->sendPublicMessage("svet ide");
    sim.run(30000);
    CHECK(net.count(net.c, "svet ide") == 1);
}

static void testClientNeverFilters() {
    // The same filter on a client node does nothing
    BridgeNet net;
    Sim& sim = net.sim;
    sim[net.k].router->setOwnStatus(NODE_MOBILE);
    RealMeshBackboneFilter f;
    f.dropPublic = true;
    f.block("ana@beograd");
    net.filter(f);
    sim.run(5000);
    sim[net.a].router->sendPublicMessage("klijent ne filtrira");
    sim.run(30000);
    CHECK(net.count(net.c, "klijent ne filtrira") == 1);
    CHECK(sim[net.k].router->getNetworkStats().filteredSenders == 0);
    CHECK(sim[net.k].router->getNetworkStats().filteredTypes == 0);
}

static void testFilteredNotReplayedInHistory() {
    // What K didn't carry it doesn't replay to a returning client either
    BridgeNet net;
    Sim& sim = net.sim;
    sim.run(120000);
    RealMeshBackboneFilter f;
    f.dropPublic = true;
    net.filter(f);
    sim[net.b].online = false;
    sim[net.a].router->sendPublicMessage("filtrirano");
    sim.run(60000);
    sim[net.c].router->sendPublicMessage("domace");   // C is past B: K never hears it while B is away
    sim.run(60000);
    sim[net.k].router->sendPublicMessage("od kule");
    sim.run(60000);
    sim[net.b].online = true;
    sim.run(5000);
    CHECK(sim[net.b].router->requestHistory(true));
    sim.run(120000);
    CHECK(net.count(net.b, "od kule") == 1);
    CHECK(net.count(net.b, "filtrirano") == 0);
}

static void runV10Tests() {
    testFilterRulesAndText();
    testFilterCommandWords();
    testFilterVerdicts();
    testBackboneBlocksSender();
    testBackboneBlocksOwnNodeOutward();
    testBackboneFiltersTypes();
    testBackboneFiltersChannels();
    testClientNeverFilters();
    testFilteredNotReplayedInHistory();
}
