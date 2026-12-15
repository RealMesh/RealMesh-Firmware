// Mesh scenarios on realistic air: airtime, collisions, half duplex,
// channel-busy and lossy links. Included by test_main.cpp.
#pragma once

// Every message delivered at most once, every message finished with
// exactly one final state, and "delivered" only when it really arrived
static void checkDeliveryInvariants(Sim& sim, int from, int to, const std::vector<uint32_t>& ids) {
    for (uint32_t id : ids) {
        size_t finals = 0;
        DeliveryState last = DELIVERY_FAILED;
        for (auto& d : sim[from].deliveries) {
            if (d.first == id) { finals++; last = d.second; }
        }
        // A late ACK after "failed" may add one "delivered" (store and forward)
        CHECK(finals >= 1 && finals <= 2);
        size_t copies = 0;
        for (uint32_t got : sim[to].inboxIds) if (got == id) copies++;
        CHECK(copies <= 1);
        if (last == DELIVERY_DELIVERED) CHECK(copies == 1);
    }
}

static void testLossyChainRetries() {
    // A - B - C - D, every link loses 30% of packets. Retries must get most
    // messages through, and nothing may arrive twice.
    Sim sim;
    sim.airtimeModel = true;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(c, d);
    sim.lossy(a, b, 300); sim.lossy(b, c, 300); sim.lossy(c, d, 300);
    if (getenv("RM_LOSS_SEED")) { sim.lossRng = (uint32_t)atoi(getenv("RM_LOSS_SEED")); sim.rngState = sim.lossRng * 7 + 1; }

    std::vector<uint32_t> ids;
    for (int i = 0; i < 6; i++) {
        uint32_t id = sim[a].router->sendDirectMessage(sim[d].address, String("poruka ") + String(i));
        CHECK(id != 0);
        ids.push_back(id);
        sim.run(90000);
    }
    sim.run(360000);   // the last message's four tries take up to ~4.5 minutes
    if (getenv("RM_DEBUG_CHAIN")) {
        for (uint32_t id : ids) {
            printf("   %08x:", id);
            for (auto& x : sim[a].deliveries) if (x.first == id) printf(" %d", (int)x.second);
            size_t copies = 0;
            for (uint32_t got : sim[d].inboxIds) if (got == id) copies++;
            printf("  copies=%zu\n", copies);
        }
    }
    checkDeliveryInvariants(sim, a, d, ids);
    size_t delivered = 0;
    for (auto& x : sim[a].deliveries) if (x.second == DELIVERY_DELIVERED) delivered++;
    CHECK(delivered >= 4);   // end to end alone managed ~1 of 6; hop-by-hop resends fix lost hops
    uint32_t resends = 0;
    for (int n : {a, b, c, d}) resends += sim[n].router->getNetworkStats().hopResends;
    printf("  lossy chain: %zu of 6 delivered, %u hop resends\n", delivered, resends);
    if (getenv("RM_DEBUG_CHAIN")) for (int n : {a, b, c, d}) printf("   node %d lostSent=%u lostHeard=%u\n", n, sim[n].router->getNetworkStats().routesLostSent, sim[n].router->getNetworkStats().routesLostHeard);
    CHECK(resends > 0);
    CHECK(sim.lost > 0);
    CHECK(sim[a].router->getNetworkStats().messagesSent > 0);
}

static void testHopResendsOnlyWhenNeeded() {
    // Clean links: every hop hears the next one pass the packet on, so
    // nobody sends anything twice, and every message arrives once
    Sim sim;
    sim.airtimeModel = true;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    int c = sim.add("ceca", "zemun", 3), d = sim.add("deki", "zemun", 4);
    sim.link(a, b); sim.link(b, c); sim.link(c, d);
    // Let the start-up history asks go by first: in a chain they can hit a
    // hidden terminal like any other packet, and this test is about data
    sim.run(RM_HISTORY_BOOT_ASK_MS + RM_HISTORY_BOOT_JITTER_MS + 15000);
    std::vector<uint32_t> ids;
    for (int i = 0; i < 5; i++) {
        ids.push_back(sim[a].router->sendDirectMessage(sim[d].address, String("cisto ") + String(i)));
        sim.run(60000);
    }
    sim.run(60000);
    checkDeliveryInvariants(sim, a, d, ids);
    size_t delivered = 0;
    for (auto& x : sim[a].deliveries) if (x.second == DELIVERY_DELIVERED) delivered++;
    CHECK(delivered == 5);
    uint32_t resends = 0;
    for (int n : {a, b, c, d}) resends += sim[n].router->getNetworkStats().hopResends;
    CHECK(resends == 0);
    // The second message onwards went along the learned route, not a flood
    CHECK(sim.countTx(c, MSG_DATA) <= 6);
}

static void testGridBroadcastOnRealAir() {
    // 4 x 4 grid, each node hears its neighbours left, right, up and down.
    // One broadcast must reach (nearly) everyone, with fewer relays than a
    // naive flood, despite hidden-terminal collisions. Several seeds.
    size_t totalReached = 0, totalTx = 0, worst = 15;
    const int SEEDS = 6;
    for (int seed = 0; seed < SEEDS; seed++) {
        Sim sim;
        sim.airtimeModel = true;
        sim.rngState = 7 + seed * 7919;
        int id[4][4];
        char name[8];
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                snprintf(name, sizeof(name), "n%d%d", r, c);
                id[r][c] = sim.add(name, "mreza", (uint8_t)(10 + r * 4 + c));
            }
        }
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                if (c + 1 < 4) sim.link(id[r][c], id[r][c + 1]);
                if (r + 1 < 4) sim.link(id[r][c], id[r + 1][c]);
            }
        }
        sim.run((uint32_t)(seed * 3700));   // a different moment each time
        CHECK(sim[id[0][0]].router->sendPublicMessage("svima u mrezi") != 0);
        sim.run(120000);
        size_t reached = 0;
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                SimNode& n = sim[id[r][c]];
                if (r == 0 && c == 0) { CHECK(n.inbox.empty()); continue; }
                CHECK(n.inbox.size() <= 1);
                if (n.inbox.size() == 1) reached++;
            }
        }
        if (getenv("RM_DEBUG_GRID")) {
            for (int r = 0; r < 4; r++) {
                for (int c = 0; c < 4; c++) {
                    SimNode& n = sim[id[r][c]];
                    printf("   [%d%d] got=%zu tx=%zu cancel=%u", r, c, n.inbox.size(), sim.countTx(id[r][c], MSG_DATA),
                           (unsigned)n.router->getNetworkStats().relaysCancelled);
                }
                printf("\n");
            }
        }
        size_t tx = sim.totalTx(MSG_DATA);
        CHECK(tx <= 16);                     // every node at most once
        totalReached += reached;
        totalTx += tx;
        worst = std::min(worst, reached);
    }
    printf("  grid: %zu of %d reached over %d runs (worst %zu), %.1f data packets per broadcast\n",
           totalReached, 15 * SEEDS, SEEDS, worst, (double)totalTx / SEEDS);
    CHECK(totalReached * 100 >= 15 * SEEDS * 95);   // 95% on average
    CHECK(worst >= 12);
}

static void testDutyCycleHoldsUnderFlood() {
    // A sends far more than the hourly airtime budget allows. The router
    // must keep its airtime inside the budget and say so.
    Sim sim;
    sim.airtimeModel = true;
    int a = sim.add("ana", "beograd", 1), b = sim.add("bora", "beograd", 2);
    sim.link(a, b);
    sim[a].router->setDutyCyclePercent(1);   // 36 s an hour
    String text;
    for (int i = 0; i < 150; i++) text += "x";
    for (int i = 0; i < 60; i++) sim[a].router->sendPublicMessage(text + String(i));
    sim.run(30 * 60 * 1000);
    uint32_t airtime = 0;
    for (auto& p : sim[a].transmitted) {
        airtime += loraAirtimeMs(RealMeshPacket::serializedSize(p), sim.spreadingFactor);
    }
    printf("  duty: %zu packets, %u ms on air (budget 36000 ms)\n", sim[a].transmitted.size(), airtime);
    CHECK(airtime <= 36000);
    CHECK(sim[a].transmitted.size() < 60);
    CHECK(sim[a].router->getNetworkStats().networkLoad >= 90);
    // What did go out arrived in order of sending
    for (size_t i = 1; i < sim[b].inbox.size(); i++) {
        CHECK(sim[b].inbox[i - 1].text != sim[b].inbox[i].text);
    }
}

static void testRandomMeshInvariants() {
    // Random connected topology of 12 nodes with 10% loss on every link,
    // random direct and public messages. Whatever happens, nothing arrives
    // twice and every direct message ends with a final state.
    for (uint32_t seed = 1; seed <= 3; seed++) {
        Sim sim;
        sim.airtimeModel = true;
        sim.rngState = seed * 7919;
        sim.lossRng = seed * 104729;
        const int N = 12;
        char name[8];
        for (int i = 0; i < N; i++) {
            snprintf(name, sizeof(name), "r%d", i);
            sim.add(name, i < 6 ? "istok" : "zapad", (uint8_t)(40 + i));
        }
        uint32_t topo = seed * 2654435761u;
        auto next = [&topo](uint32_t m) { topo = topo * 1664525u + 1013904223u; return (topo >> 8) % m; };
        for (int i = 1; i < N; i++) sim.link(i, (int)next(i));          // a random tree: connected
        for (int k = 0; k < N / 2; k++) {                               // plus a few shortcuts
            int x = (int)next(N), y = (int)next(N);
            if (x != y) sim.link(x, y);
        }
        for (auto& l : sim.links) sim.lossPerMille[l] = 100;
        sim[0].router->setOwnStatus(NODE_STATIONARY);                   // one backbone node
        std::vector<std::pair<int, std::pair<int, uint32_t>>> sent;     // from, (to, id)
        for (int m = 0; m < 10; m++) {
            int from = (int)next(N), to = (int)next(N);
            if (from == to) to = (to + 1) % N;
            if (m % 3 == 0) {
                sim[from].router->sendPublicMessage(String("javno ") + String(m));
            } else {
                uint32_t id = sim[from].router->sendDirectMessage(sim[to].address, String("licno ") + String(m));
                if (id) sent.push_back({from, {to, id}});
            }
            sim.run(20000);
        }
        sim.run(10 * 60 * 1000);
        size_t delivered = 0;
        for (auto& s : sent) {
            checkDeliveryInvariants(sim, s.first, s.second.first, {s.second.second});
            for (auto& d : sim[s.first].deliveries) {
                if (d.first == s.second.second && d.second == DELIVERY_DELIVERED) { delivered++; break; }
            }
        }
        for (int i = 0; i < N; i++) {
            std::set<uint32_t> seen;
            for (uint32_t id : sim[i].inboxIds) {
                CHECK(seen.insert(id).second);   // no duplicates at any node
            }
            CHECK(sim[i].router->getHeldCount() <= RM_HOLD_MAX_MESSAGES);
        }
        printf("  random mesh %u: %zu of %zu direct delivered, %zu collisions, %zu lost\n",
               seed, delivered, sent.size(), sim.collisions, sim.lost);
        CHECK(delivered * 2 >= sent.size());
    }
}

static void testPacketFuzz() {
    // Random and mangled bytes must never crash the decoder or the router
    // (run under AddressSanitizer and UBSan)
    Sim sim;
    int a = sim.add("ana", "beograd", 1);
    MessagePacket good = RealMeshPacket::createDataPacket(makeNode("bora", "beograd", 2),
                                                          sim[a].address, "fuzz", PRIORITY_DIRECT);
    std::vector<uint8_t> base = RealMeshPacket::serialize(good);
    uint32_t r = 99;
    auto rnd = [&r]() { r = r * 1664525u + 1013904223u; return r >> 8; };
    size_t decoded = 0;
    for (int i = 0; i < 20000; i++) {
        std::vector<uint8_t> bytes;
        if (i % 2 == 0) {
            bytes = base;
            int flips = 1 + rnd() % 4;
            for (int f = 0; f < flips; f++) bytes[rnd() % bytes.size()] ^= (uint8_t)(1 + rnd() % 255);
            if (rnd() % 4 == 0) bytes.resize(rnd() % (bytes.size() + 1));
        } else {
            bytes.resize(rnd() % 260);
            for (auto& x : bytes) x = (uint8_t)rnd();
        }
        MessagePacket p;
        if (RealMeshPacket::deserialize(bytes, p)) {
            decoded++;
            CHECK(p.header.payloadLength <= RM_MAX_PAYLOAD_SIZE);
            sim[a].router->processIncomingPacket(p, -100, -5.0f);
        }
    }
    printf("  fuzz: %zu of 20000 passed the decoder\n", decoded);
    CHECK(decoded < 2000);   // the CRC throws nearly all of it away

    // Second round: mangled packets with a correct CRC, so the decoder's and
    // router's own checks are what stands between them and a crash. Packets
    // of every type, to every kind of address.
    uint16_t baseCrc = RealMeshPacket::crc16(base.data(), base.size() - 2);
    bool crcLittleEndian = base[base.size() - 2] == (uint8_t)(baseCrc & 0xFF);
    std::vector<std::vector<uint8_t>> seeds;
    NodeAddress other = makeNode("ceca", "zemun", 3);
    seeds.push_back(base);
    seeds.push_back(RealMeshPacket::serialize(RealMeshPacket::createDataPacket(other, NodeAddress{}, "javno", PRIORITY_PUBLIC)));
    seeds.push_back(RealMeshPacket::serialize(RealMeshPacket::createAckPacket(other, sim[a].address, 1234)));
    HeartbeatData hb = {};
    seeds.push_back(RealMeshPacket::serialize(RealMeshPacket::createHeartbeatPacket(other, hb)));
    size_t accepted = 0;
    for (int i = 0; i < 20000; i++) {
        std::vector<uint8_t> bytes = seeds[rnd() % seeds.size()];
        bytes.resize(bytes.size() - 2);
        int flips = 1 + rnd() % 6;
        for (int f = 0; f < flips; f++) bytes[rnd() % bytes.size()] = (uint8_t)rnd();
        if (rnd() % 3 == 0) {
            size_t extra = rnd() % 40;
            for (size_t k = 0; k < extra; k++) bytes.push_back((uint8_t)rnd());
        }
        if (rnd() % 5 == 0 && bytes.size() > 1) bytes.resize(1 + rnd() % bytes.size());
        uint16_t crc = RealMeshPacket::crc16(bytes.data(), bytes.size());
        if (crcLittleEndian) { bytes.push_back(crc & 0xFF); bytes.push_back(crc >> 8); }
        else { bytes.push_back(crc >> 8); bytes.push_back(crc & 0xFF); }
        MessagePacket p;
        if (RealMeshPacket::deserialize(bytes, p)) {
            accepted++;
            CHECK(p.header.payloadLength <= RM_MAX_PAYLOAD_SIZE);
            sim[a].router->processIncomingPacket(p, -100, -5.0f);
            if (i % 50 == 0) sim.run(100);
        }
    }
    sim.run(60000);
    printf("  fuzz with valid CRC: %zu of 20000 decoded, router survived\n", accepted);
    CHECK(accepted > 1000);
}

static void testDenseFloodSuppressed() {
    // 10 nodes that all hear each other (a hill top, a city block). One
    // broadcast reaches all of them with a few relays, not ten.
    size_t worstTx = 0;
    for (int seed = 0; seed < 4; seed++) {
        Sim sim;
        sim.airtimeModel = true;
        sim.rngState = 11 + seed * 104729;
        int id[10];
        char name[8];
        for (int i = 0; i < 10; i++) {
            snprintf(name, sizeof(name), "g%d", i);
            id[i] = sim.add(name, "brdo", (uint8_t)(40 + i));
        }
        for (int i = 0; i < 10; i++)
            for (int j = i + 1; j < 10; j++) sim.link(id[i], id[j]);
        sim.run((uint32_t)(seed * 5100));
        CHECK(sim[id[0]].router->sendPublicMessage("svi na brdu") != 0);
        sim.run(60000);
        size_t tx = 0;
        for (int i = 1; i < 10; i++) {
            CHECK(sim[id[i]].inbox.size() == 1);
            tx += sim.countTx(id[i], MSG_DATA);
        }
        if (tx > worstTx) worstTx = tx;
    }
    printf("  dense mesh: at most %zu relays per broadcast among 9 listeners\n", worstTx);
    CHECK(worstTx <= 4);
}

static void runStressTests() {
    if (getenv("RM_ONLY_HOPCLEAN")) { testHopResendsOnlyWhenNeeded(); return; }
    testLossyChainRetries();
    testHopResendsOnlyWhenNeeded();
    testGridBroadcastOnRealAir();
    testDenseFloodSuppressed();
    testDutyCycleHoldsUnderFlood();
    testRandomMeshInvariants();
    testPacketFuzz();
}
