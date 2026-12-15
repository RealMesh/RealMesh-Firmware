// Tests for 0.13.0: real time on the nodes (RealMeshClock.h), shared in announces

static const uint32_t T2026 = 1797336000UL;   // 2026-12-15 12:00:00 UTC, a Tuesday
static const uint32_t HOUR_MS = 3600000UL;
static const uint32_t DAY_MS = 86400000UL;

static void testClockStartsUnknown() {
    RealMeshClock c;
    CHECK(!c.valid());
    CHECK(c.now(5000) == 0);
    CHECK(c.ageSeconds(5000) == 0);
    CHECK(c.stratum(5000) == RealMeshClock::MAX_STRATUM + 1);
    CHECK(c.hhmm(5000) == "--:--");
    CHECK(c.text(5000) == "--");
    uint32_t utc = 1;
    uint8_t s = 9;
    CHECK(!c.forAnnounce(5000, utc, s));
    CHECK(String(RealMeshClock::sourceName(c.source())) == "none");
}

static void testClockSetAndRun() {
    RealMeshClock c;
    // Implausible times and sources are refused
    CHECK(!c.set(1700000000UL, 1000));                         // 2023
    CHECK(!c.set(RealMeshClock::MAX_UNIX, 1000));
    CHECK(!c.set(T2026, 1000, RealMeshClock::MESH));           // mesh times go through heard()
    CHECK(!c.set(T2026, 1000, RealMeshClock::NONE));
    CHECK(c.refused == 4 && !c.valid());
    CHECK(c.set(T2026, 1000));
    CHECK(c.valid() && c.source() == RealMeshClock::PHONE && c.fromPhone == 1);
    CHECK(c.now(1000) == T2026);
    CHECK(c.now(1999) == T2026);
    CHECK(c.now(2000) == T2026 + 1);
    CHECK(c.now(1000 + 90 * 60000UL) == T2026 + 5400);
    CHECK(c.ageSeconds(1000 + 90 * 60000UL) == 5400);
    CHECK(c.text(1000) == "2026-12-15 12:00");
    CHECK(c.hhmm(1000 + 125 * 60000UL) == "14:05");
    // Local time for display
    CHECK(c.setTimeZone(60));
    CHECK(c.hhmm(1000) == "13:00");
    CHECK(c.setTimeZone(-300));
    CHECK(c.text(1000) == "2026-12-15 07:00");
    CHECK(!c.setTimeZone(841) && !c.setTimeZone(-900));
    CHECK(c.tzMinutes == -300);
    CHECK(c.setTimeZone(120));
    CHECK(c.text(1000 + 11 * HOUR_MS) == "2026-12-16 01:00");   // past midnight local
    // From the CLI it counts as stratum 1 too, but not as a phone
    RealMeshClock m;
    CHECK(m.set(T2026, 0, RealMeshClock::MANUAL));
    CHECK(m.fromPhone == 0 && m.stratum(0) == 1);
    CHECK(String(RealMeshClock::sourceName(m.source())) == "cli");
}

static void testClockStratumAges() {
    RealMeshClock c;
    c.set(T2026, 0);
    CHECK(c.stratum(0) == 1);
    CHECK(c.stratum(DAY_MS - 1000) == 1);
    CHECK(c.stratum(DAY_MS) == 2);
    CHECK(c.stratum(3 * DAY_MS + 5) == 4);
    uint32_t utc = 0;
    uint8_t s = 0;
    CHECK(c.forAnnounce(3 * DAY_MS, utc, s) && s == 4 && utc == T2026 + 3 * 86400);
    // Two weeks old: too stale to pass on
    for (uint32_t d = 0; d < 14; d++) c.tick(d * DAY_MS);
    CHECK(c.stratum(14 * DAY_MS) == RealMeshClock::MAX_STRATUM);
    CHECK(!c.forAnnounce(14 * DAY_MS, utc, s));
}

static void testClockAcrossMillisWrap() {
    RealMeshClock c;
    uint32_t start = 0xFFFF0000UL;   // a minute before millis() wraps
    c.set(T2026, start);
    uint32_t ms = start;
    bool right = true;
    // 120 days, ticking every hour as the node's loop does every 10 minutes
    for (uint32_t h = 1; h <= 120 * 24; h++) {
        ms += HOUR_MS;
        c.tick(ms);
        if (c.now(ms) != T2026 + h * 3600) right = false;
    }
    CHECK(right);
    CHECK(c.ageSeconds(ms) == 120UL * 86400UL);
    CHECK(c.stratum(ms) == RealMeshClock::MAX_STRATUM);
    // Without ticks it would have gone wrong after 49 days
    RealMeshClock lazy;
    lazy.set(T2026, start);
    CHECK(lazy.now(start + 50 * DAY_MS) != T2026 + 50UL * 86400UL);
}

static void testClockCivil() {
    RealMeshClock::Civil c = RealMeshClock::civil(0);
    CHECK(c.year == 1970 && c.month == 1 && c.day == 1 && c.hour == 0 && c.weekday == 3);
    c = RealMeshClock::civil(T2026);
    CHECK(c.year == 2026 && c.month == 12 && c.day == 15 && c.hour == 12 && c.minute == 0 && c.weekday == 1);
    c = RealMeshClock::civil(1835481540LL);   // 2028-02-29 23:59 (leap day)
    CHECK(c.year == 2028 && c.month == 2 && c.day == 29 && c.hour == 23 && c.minute == 59);
    c = RealMeshClock::civil(4102444799LL);   // last second of 2099
    CHECK(c.year == 2099 && c.month == 12 && c.day == 31 && c.second == 59 && c.weekday == 3);
    c = RealMeshClock::civil(-1);
    CHECK(c.year == 1969 && c.month == 12 && c.day == 31 && c.hour == 23 && c.weekday == 2);
    // Every day from 2026 to 2100 against plain counting
    static const int monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int y = 2026, m = 1, d = 1, wd = 3;   // 2026-01-01 was a Thursday
    bool same = true;
    for (int64_t day = RealMeshClock::MIN_UNIX / 86400; day < (int64_t)(RealMeshClock::MAX_UNIX / 86400); day++) {
        RealMeshClock::Civil x = RealMeshClock::civil(day * 86400 + 43210);
        if (x.year != y || x.month != m || x.day != d || x.weekday != wd || x.hour != 12 || x.minute != 0 ||
            x.second != 10) {
            if (same) printf("  civil differs at %d-%d-%d\n", y, m, d);
            same = false;
        }
        bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        int len = monthDays[m - 1] + (m == 2 && leap ? 1 : 0);
        wd = (wd + 1) % 7;
        if (++d > len) {
            d = 1;
            if (++m > 12) { m = 1; y++; }
        }
    }
    CHECK(same);
    CHECK(y == 2100 && m == 1 && d == 1);
}

static void testClockHeardFromMesh() {
    RealMeshClock c;
    // Nothing known: the first good time is taken, one step further away
    CHECK(c.heard(T2026, 1, 1000, 1) == RealMeshClock::TAKEN);
    CHECK(c.valid() && c.source() == RealMeshClock::MESH && c.stratum(1000) == 2 && c.fromMesh == 1);
    CHECK(c.now(1000) == T2026 + 1);   // the allowance for the way here
    // The same or a worse stratum changes nothing
    CHECK(c.heard(T2026 + 30, 1, 2000) == RealMeshClock::NOT_BETTER);
    CHECK(c.heard(T2026 + 30, 3, 2000) == RealMeshClock::NOT_BETTER);
    CHECK(c.now(2000) == T2026 + 2);
    // Bad times are refused whatever we know
    uint32_t refusedBefore = c.refused;
    CHECK(c.heard(1600000000UL, 1, 2000) == RealMeshClock::BAD_TIME);
    CHECK(c.heard(T2026, 0, 2000) == RealMeshClock::BAD_TIME);
    CHECK(c.heard(T2026, RealMeshClock::MAX_STRATUM, 2000) == RealMeshClock::BAD_TIME);
    CHECK(c.refused == refusedBefore + 3);
    // A day later ours is stratum 3: a stratum 1 node (we become 2) is better
    uint32_t later = 1000 + DAY_MS;
    CHECK(c.stratum(later) == 3);
    CHECK(c.heard(T2026 + 86400 + 20, 1, later, 0) == RealMeshClock::TAKEN);
    CHECK(c.now(later) == T2026 + 86400 + 20 && c.stratum(later) == 2);
    // Better but two hours off while ours is fresh: refused
    RealMeshClock d;
    d.heard(T2026, 3, 0, 0);   // stratum 4
    CHECK(d.heard(T2026 + 7200, 1, 1000, 0) == RealMeshClock::TOO_FAR);
    CHECK(d.now(1000) == T2026 + 1);
    CHECK(d.heard(T2026 + 3000, 1, 1000, 0) == RealMeshClock::TAKEN);   // within an hour
    // A phone always wins, however far
    CHECK(d.set(T2026 + 50000, 2000));
    CHECK(d.now(2000) == T2026 + 50000 && d.stratum(2000) == 1);
    CHECK(d.heard(T2026 + 50001, 1, 3000) == RealMeshClock::NOT_BETTER);
    // A stale time (eight days) takes a far one
    RealMeshClock e;
    e.heard(T2026, 1, 0, 0);
    uint32_t stale = 8 * DAY_MS;
    CHECK(e.heard(T2026 + 8 * 86400 + 9000, 1, stale, 0) == RealMeshClock::TAKEN);
    CHECK(e.now(stale) == T2026 + 8 * 86400 + 9000);
}

static void testClockCatchUp() {
    // Saved at T, back two hours later, running 10 min since starting: 110 min missed
    CHECK(RealMeshClock::catchUpMinutes(T2026, T2026 + 7200, 10) == 110);
    CHECK(RealMeshClock::catchUpMinutes(T2026, T2026 + 7200, 120) == 0);   // it was never off
    CHECK(RealMeshClock::catchUpMinutes(T2026, T2026 + 7200, 500) == 0);
    CHECK(RealMeshClock::catchUpMinutes(0, T2026, 0) == 0);              // not known at the save
    CHECK(RealMeshClock::catchUpMinutes(T2026, 0, 0) == 0);
    CHECK(RealMeshClock::catchUpMinutes(T2026 + 60, T2026, 0) == 0);     // the clock went back
    CHECK(RealMeshClock::catchUpMinutes(T2026, T2026 + 30 * 86400, 0) == 30 * 1440);
    CHECK(RealMeshClock::catchUpMinutes(T2026, T2026 + 500 * 86400, 0) == 0);   // nonsense
}

static void testTelemetryTime() {
    NodeTelemetry t;
    t.setTime(T2026, 2);
    CHECK(t.hasTime() && !t.wantsTime());
    uint8_t buf[RM_TELEMETRY_MAX_BYTES];
    size_t n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(n == 6);
    NodeTelemetry back;
    CHECK(RealMeshTelemetry::decode(buf, n, back));
    CHECK(back.hasTime() && back.unixTime == T2026 && back.timeStratum == 2);
    // Everything at once fits the announce room
    NodeTelemetry all;
    all.setBattery(3900, 80);
    all.setTemperature(21.5f);
    all.setPosition(44.8, 20.4);
    all.setBbs(true);
    all.setArchive(true);
    all.setTime(T2026, 1);
    n = RealMeshTelemetry::encode(all, buf, sizeof(buf));
    CHECK(n == 19 && n <= RM_TELEMETRY_MAX_BYTES);
    CHECK(RealMeshTelemetry::decode(buf, n, back));
    CHECK(back.hasBattery() && back.hasPosition() && back.hasBbs() && back.hasArchive() && back.hasTime());
    CHECK(back.unixTime == T2026 && back.timeStratum == 1 && back.batteryPercent == 80);
    // The time comes last, so a 0.12.0 node reads the rest as before
    CHECK(RealMeshTelemetry::get32(buf + n - 5) == T2026 && buf[n - 1] == 1);
    // Cut short: the time is dropped, the rest stays
    CHECK(RealMeshTelemetry::decode(buf, n - 2, back));
    CHECK(!back.hasTime() && back.hasPosition());
    // Asking for the time takes no bytes
    NodeTelemetry ask;
    ask.setWantsTime(true);
    n = RealMeshTelemetry::encode(ask, buf, sizeof(buf));
    CHECK(n == 1 && buf[0] == RM_TELEMETRY_WANTS_TIME);
    CHECK(RealMeshTelemetry::decode(buf, n, back) && back.wantsTime() && !back.hasTime());
    // Knowing the time and asking for it can't both be set
    ask.setTime(T2026, 3);
    CHECK(!ask.wantsTime());
    uint8_t odd[6] = {RM_TELEMETRY_TIME | RM_TELEMETRY_WANTS_TIME, 0, 0, 0, 0, 0};
    RealMeshTelemetry::put32(odd + 1, T2026);
    odd[5] = 2;
    CHECK(RealMeshTelemetry::decode(odd, 6, back) && back.hasTime() && !back.wantsTime());
    // A zero time or stratum is not a time
    odd[5] = 0;
    CHECK(!RealMeshTelemetry::decode(odd, 6, back));
    // Not enough room: nothing written
    CHECK(RealMeshTelemetry::encode(all, buf, 18) == 0);
}

static void testArchiveAndBoardCatchUp() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store);
    a.record("ana@zemun", "voda stize", 0, false);
    a.advance(150);
    RealMeshArchive::Result r = a.handle("mika@zemun", "archive", 60000);
    CHECK(r.answer.indexOf("2 h") >= 0);   // 151 minutes old
    CHECK(a.clock(60000) == 151);

    RealMeshBbs b = openBoard();
    uint32_t t = 10 * 60000UL;
    b.handle("ana@zemun", "post Prodajem bicikl", t);
    b.handle("mika@zemun", "post Struja nestaje", t + 60000);
    b.markSaved();
    uint32_t now = t + 5 * 60000UL;
    CHECK(b.ageMinutes(b.posts()[0], now) == 5);
    b.advance(3 * 60, now);
    CHECK(b.changed());
    CHECK(b.ageMinutes(b.posts()[0], now) == 185 && b.ageMinutes(b.posts()[1], now) == 184);
    // Past the age limit: the posts go
    b.maxAgeDays = 1;
    b.advance(1440, now);
    CHECK(b.posts().empty());
    // Kept until full: ages stop at 40 days so they can't wrap around
    RealMeshBbs keep = openBoard();
    keep.maxAgeDays = 0;
    keep.handle("ana@zemun", "post dugo", t);
    keep.advance(100UL * 24UL * 60UL, t);
    CHECK(keep.posts().size() == 1);
    CHECK(keep.ageMinutes(keep.posts()[0], t) == RealMeshBbs::MAX_ADVANCED_AGE_MIN);
    keep.advance(60, t);
    CHECK(keep.ageMinutes(keep.posts()[0], t) == RealMeshBbs::MAX_ADVANCED_AGE_MIN);
    // Nothing to do
    RealMeshBbs empty = openBoard();
    empty.markSaved();
    empty.advance(60, t);
    CHECK(!empty.changed());
}

// ---- over the air -----------------------------------------------------------

struct TimeNet {
    Sim sim;
    std::vector<std::unique_ptr<RealMeshClock>> clocks;
    std::vector<int> taken;   // times taken per node

    int add(const char* id, const char* sub, uint8_t seed, bool backbone) {
        int k = sim.add(id, sub, seed);
        if (backbone) sim[k].router->setOwnStatus(NODE_STATIONARY);
        clocks.emplace_back(new RealMeshClock());
        taken.push_back(0);
        RealMeshClock* c = clocks.back().get();
        sim[k].router->setTimeHooks(
            [c](uint32_t& utc, uint8_t& s) { return c->forAnnounce(millis(), utc, s); },
            [this, k, c](const NodeAddress&, uint32_t utc, uint8_t s, uint8_t hops) {
                if (c->heard(utc, s, millis(), hops) == RealMeshClock::TAKEN) taken[k]++;
            });
        return k;
    }
    RealMeshClock& clock(int k) { return *clocks[k]; }
    // Routers announce once when they start; let that settle so the answer gap is over
    void settle() { sim.run(RM_TIME_ANSWER_GAP_MS + 2000); }
    // Announces a node sent itself (not ones it relayed)
    size_t announces(int k) {
        size_t n = 0;
        for (auto& p : sim[k].transmitted)
            if (p.header.messageType == MSG_HEARTBEAT && p.source.getFullAddress() == sim[k].address.getFullAddress()) n++;
        return n;
    }
};

static void testTimeSpreadsOverTheAir() {
    TimeNet net;
    int a = net.add("toranj", "zemun", 61, true);
    int b = net.add("ana", "zemun", 62, false);
    int c = net.add("mika", "zemun", 63, false);
    net.sim.link(a, b);
    net.sim.link(b, c);
    net.settle();
    net.clock(a).set(T2026, millis());

    // ana starts without the time: her announce asks, the backbone answers
    size_t aBefore = net.announces(a);
    net.sim[b].router->sendAnnounce();
    net.sim.run(2000);
    CHECK(net.sim[a].router->timeAnswerWaiting());
    CHECK(net.announces(a) == aBefore);   // not at once
    net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS);
    CHECK(net.announces(a) == aBefore + 1);
    CHECK(net.sim[a].router->getTimeAnswers() == 1);
    CHECK(net.clock(b).valid() && net.clock(b).stratum(millis()) == 2);
    uint32_t diff = net.clock(b).now(millis()) > net.clock(a).now(millis())
                        ? net.clock(b).now(millis()) - net.clock(a).now(millis())
                        : net.clock(a).now(millis()) - net.clock(b).now(millis());
    CHECK(diff <= 3);
    // mika is two hops from the backbone: its announce reached him through
    // ana, and a relayed announce still carries the backbone's own stratum
    CHECK(net.clock(c).valid() && net.clock(c).stratum(millis()) == 2);

    // A client whose time came over the mesh does not answer; mika asks
    // again later and only his own next announce goes out
    RealMeshClock fresh;
    net.clock(c) = fresh;
    size_t bBefore = net.announces(b);
    net.sim[c].router->sendAnnounce();
    net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 2000);
    CHECK(net.announces(b) == bBefore);   // ana only relayed mika's announce
    CHECK(net.sim[b].router->getTimeAnswers() == 0);
    // ...but ana's next regular announce carries the time to him
    net.sim[b].router->sendAnnounce();
    net.sim.run(3000);
    CHECK(net.clock(c).valid() && net.clock(c).stratum(millis()) == 3);
}

static void testTimeAnswerRules() {
    // Two backbone nodes that hear each other and the asker: only one answers
    {
        TimeNet net;
        int a = net.add("toranj", "zemun", 71, true);
        int k = net.add("kula", "zemun", 72, true);
        int b = net.add("ana", "zemun", 73, false);
        net.sim.link(a, b);
        net.sim.link(k, b);
        net.sim.link(a, k);
        net.settle();
        net.clock(a).set(T2026, millis());
        net.clock(k).set(T2026, millis());
        net.sim[b].router->sendAnnounce();
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 3000);
        CHECK(net.sim[a].router->getTimeAnswers() + net.sim[k].router->getTimeAnswers() == 1);
        CHECK(net.clock(b).valid());
        // Asked again within ten minutes: the one that answered stays quiet,
        // the other answers this time
        int first = net.sim[a].router->getTimeAnswers() ? a : k;
        int other = first == a ? k : a;
        RealMeshClock fresh;
        net.clock(b) = fresh;
        net.sim.run(RM_ANNOUNCE_MIN_GAP_MS);
        net.sim[b].router->sendAnnounce();
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 3000);
        CHECK(net.sim[first].router->getTimeAnswers() == 1);
        CHECK(net.sim[other].router->getTimeAnswers() == 1);
        CHECK(net.clock(b).valid());
    }
    // A client set from a phone answers; a backbone node whose time is too
    // far from a phone does not; nobody answers a node two hops away
    {
        TimeNet net;
        int p = net.add("telefon", "zemun", 81, false);
        int q = net.add("pera", "zemun", 82, false);
        net.sim.link(p, q);
        net.settle();
        net.clock(p).set(T2026, millis());
        net.sim[q].router->sendAnnounce();
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 3000);
        CHECK(net.sim[p].router->getTimeAnswers() == 1);
        CHECK(net.clock(q).stratum(millis()) == 2);
    }
    {
        TimeNet net;
        int a = net.add("toranj", "zemun", 91, true);
        int b = net.add("ana", "zemun", 92, false);
        int r = net.add("relej", "zemun", 93, false);
        int far = net.add("daleko", "zemun", 94, false);
        net.sim.link(a, b);
        net.sim.link(a, r);
        net.sim.link(r, far);
        net.settle();
        net.clock(a).heard(T2026, RM_TIME_ANSWER_MAX_STRATUM, millis(), 0);   // stratum 5
        net.sim[b].router->sendAnnounce();
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 3000);
        CHECK(net.sim[a].router->getTimeAnswers() == 0);
        CHECK(!net.clock(b).valid());
        net.clock(a).set(T2026, millis());
        net.sim[far].router->sendAnnounce();   // reaches the backbone through the relay
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS + 3000);
        CHECK(net.sim[a].router->getTimeAnswers() == 0);
        CHECK(!net.clock(far).valid());
    }
    // Hearing someone else's time cancels a waiting answer
    {
        TimeNet net;
        int a = net.add("toranj", "zemun", 95, true);
        int b = net.add("ana", "zemun", 96, false);
        int o = net.add("ostali", "zemun", 97, false);
        net.sim.link(a, b);
        net.sim.link(a, o);
        net.settle();
        net.clock(a).set(T2026, millis());
        net.clock(o).set(T2026, millis());
        net.sim[b].router->sendAnnounce();
        net.sim.run(500);
        CHECK(net.sim[a].router->timeAnswerWaiting());
        net.sim[o].router->sendAnnounce();
        net.sim.run(500);
        CHECK(!net.sim[a].router->timeAnswerWaiting());
        net.sim.run(RM_TIME_ANSWER_DELAY_MS + RM_TIME_ANSWER_SPREAD_MS);
        CHECK(net.sim[a].router->getTimeAnswers() == 0);
    }
}

static void testTimeWithoutHooks() {
    // Routers without a clock (and 0.12.0 nodes) neither send nor ask for the time
    Sim sim;
    int a = sim.add("stari", "zemun", 98);
    int b = sim.add("novi", "zemun", 99);
    sim[a].router->setOwnStatus(NODE_STATIONARY);
    sim.link(a, b);
    sim.run(1000);
    sim[b].router->sendAnnounce();
    sim.run(2000);
    NodeTelemetry t;
    uint32_t heard = 0;
    CHECK(!sim[a].router->getTelemetry(sim[b].address, t, heard) || (!t.wantsTime() && !t.hasTime()));
    CHECK(sim[a].router->getTimeAnswers() == 0 && !sim[a].router->timeAnswerWaiting());
}

static void runV13Tests() {
    printf("\n== 0.13.0: real time ==\n");
    testClockStartsUnknown();
    testClockSetAndRun();
    testClockStratumAges();
    testClockAcrossMillisWrap();
    testClockCivil();
    testClockHeardFromMesh();
    testClockCatchUp();
    testTelemetryTime();
    testArchiveAndBoardCatchUp();
    testTimeSpreadsOverTheAir();
    testTimeAnswerRules();
    testTimeWithoutHooks();
}
