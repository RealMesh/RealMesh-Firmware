// Tests for 0.12.0: archive of the public channel

static const uint32_t MIN_MS = 60000UL;

static RealMeshArchive openArchive(MemoryArchiveStorage& store, RealMeshBbs::Language language = RealMeshBbs::ENGLISH,
                                   size_t segmentBytes = RealMeshArchive::DEFAULT_SEGMENT_BYTES) {
    RealMeshArchive a;
    a.enabled = true;
    a.language = language;
    a.ownSubdomain = "zemun";
    a.segmentBytes = segmentBytes;
    a.begin(&store, 0, 0);
    return a;
}

static void testArchiveRecordFormat() {
    RealMeshArchive::Entry e;
    e.id = 77;
    e.minute = 123456;
    e.own = true;
    e.author = "ana@zemun";
    e.text = "Вода је стигла";
    std::vector<uint8_t> rec = RealMeshArchive::encode(e);
    CHECK(rec[0] == RealMeshArchive::MAGIC);
    size_t len = rec[1] | (rec[2] << 8);
    CHECK(len + 3 == rec.size());
    RealMeshArchive::Entry back;
    CHECK(RealMeshArchive::decode(rec.data() + 3, len, back));
    CHECK(back.id == 77 && back.minute == 123456 && back.own && !back.emergency);
    CHECK(back.author == "ana@zemun" && back.text == "Вода је стигла");
    // Broken bodies are refused
    CHECK(!RealMeshArchive::decode(rec.data() + 3, len - 1, back));
    CHECK(!RealMeshArchive::decode(rec.data() + 3, 5, back));
    std::vector<uint8_t> zero = rec;
    zero[3] = zero[4] = zero[5] = zero[6] = 0;   // id 0
    CHECK(!RealMeshArchive::decode(zero.data() + 3, len, back));
    // A whole 400-byte message fits
    e.text = String(std::string(400, 'x').c_str());
    rec = RealMeshArchive::encode(e);
    len = rec[1] | (rec[2] << 8);
    CHECK(RealMeshArchive::decode(rec.data() + 3, len, back) && back.text.length() == 400);
}

static void testArchiveOffAndScope() {
    MemoryArchiveStorage store;
    RealMeshArchive a;
    a.ownSubdomain = "zemun";
    a.begin(&store, 0, 0);
    CHECK(!a.record("ana@zemun", "zdravo", 1000));   // off
    CHECK(a.handle("mika@zemun", "archive", 1000).answer.isEmpty());
    CHECK(!a.handle("mika@zemun", "archive", 1000).command);
    a.enabled = true;
    CHECK(a.record("Ana@Zemun", "zdravo", 1000));
    CHECK(!a.record("pera@beograd", "dobar dan", 2000));   // other subdomain
    CHECK(a.skipped == 1);
    CHECK(a.record("pera@beograd", "SOS Pozicija 44.8,20.4", 3000, false, true));   // emergencies always
    CHECK(a.record("tabla@beograd", "moja poruka", 4000, true));                  // own messages always
    a.scope = RealMeshArchive::EVERYTHING;
    CHECK(a.record("pera@beograd", "dobar dan", 5000));
    CHECK(a.count() == 4 && a.recorded == 4);
    CHECK(!a.record("", "bez autora", 6000));
    CHECK(!a.record("ana@zemun", "", 6000));
    size_t total = 0;
    std::vector<RealMeshArchive::Entry> all = a.page(RealMeshArchive::Query(), 0, 10, &total);
    CHECK(total == 4 && all.size() == 4);
    CHECK(all[0].text == "dobar dan" && all[3].author == "ana@zemun");   // newest first, lower-case sender
    CHECK(all[1].own && all[2].emergency);
}

static void testArchiveRepeatsSkipped() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store);
    CHECK(a.record("ana@zemun", "Pijaca radi do 14h", 1000));
    // The same message again (a history replay, a relay heard twice)
    CHECK(!a.record("ana@zemun", "Pijaca radi do 14h", 5 * MIN_MS));
    CHECK(!a.record("ana@zemun", "Pijaca radi do 14h", 30 * MIN_MS, false, false, 25));
    // Someone else saying the same is not a repeat
    CHECK(a.record("mika@zemun", "Pijaca radi do 14h", 6 * MIN_MS));
    // A day later the same words are news again
    CHECK(a.record("ana@zemun", "Pijaca radi do 14h", 25 * 60 * MIN_MS));
    CHECK(a.count() == 3 && a.skipped == 2);
}

static void testArchiveClockAndAges() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store);
    CHECK(a.clock(0) == 0 && a.clock(90 * MIN_MS) == 90);
    a.record("ana@zemun", "prva", 10 * MIN_MS);
    a.record("mika@zemun", "propustena", 120 * MIN_MS, false, false, 100);   // a replay sent 100 min ago
    size_t total;
    std::vector<RealMeshArchive::Entry> e = a.page(RealMeshArchive::Query(), 0, 5, &total);
    CHECK(e.size() == 2 && e[0].minute == 20 && e[1].minute == 10);
    // A restart: the clock carries on from the newest message or the saved
    // value, whichever is later, and time switched off isn't counted
    RealMeshArchive b;
    b.enabled = true;
    b.ownSubdomain = "zemun";
    b.begin(&store, 0, 5000);
    CHECK(b.clock(5000) == 20);
    b.begin(&store, 300, 5000);
    CHECK(b.clock(5000) == 300 && b.clock(5000 + 3 * MIN_MS) == 303);
    // A replay older than the clock itself lands at minute 0
    CHECK(b.record("pera@zemun", "stara", 6000, false, false, 100000));
    e = b.page(RealMeshArchive::Query(), 0, 1, &total);
    CHECK(e[0].minute == 0);
}

static void testArchiveAnswers() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store);
    uint32_t t = MIN_MS;
    CHECK(a.handle("mika@zemun", "archive", t).answer == "The archive is empty.");
    for (int i = 1; i <= 10; i++) {
        a.record(i % 2 ? "ana@zemun" : "mika@zemun", "Poruka broj " + String(i) + (i == 7 ? " o vodi" : ""), t);
        t += 10 * MIN_MS;
    }
    RealMeshArchive::Result r = a.handle("pera@zemun", "archive", t);
    CHECK(r.command);
    CHECK(r.answer.startsWith("Archive 1-4 of 10:"));
    CHECK(r.answer.indexOf("#10 mika@zemun 10 min: Poruka broj 10") >= 0);
    CHECK(r.answer.indexOf("#7 ana@zemun 40 min: Poruka broj 7 o vodi") >= 0);
    CHECK(r.answer.indexOf("#6 ") < 0);
    CHECK(r.answer.indexOf("More: archive 2") >= 0);
    r = a.handle("pera@zemun", "ARCHIVE 3", t);
    CHECK(r.answer.startsWith("Archive 9-10 of 10:") && r.answer.indexOf("#1 ") >= 0 && r.answer.indexOf("More") < 0);
    CHECK(a.handle("pera@zemun", "archive 9", t).answer == "No such page. Messages: 10.");
    // One in full
    r = a.handle("pera@zemun", "archive #7", t);
    CHECK(r.answer == "#7 ana@zemun 40 min:\nPoruka broj 7 o vodi");
    CHECK(a.handle("pera@zemun", "archive #99", t).answer == "No message #99.");
    CHECK(a.handle("pera@zemun", "archive ?", t).answer.startsWith("Public channel archive."));
    // Not for the archive: left alone, so the board or the owner gets it
    r = a.handle("pera@zemun", "list", t);
    CHECK(!r.command && r.answer.isEmpty());
    CHECK(a.answered == 7);
}

static void testArchiveFindAndFrom() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store, RealMeshBbs::SERBIAN);
    a.record("ana@zemun", "Нестаће струје у 14ч", MIN_MS);
    a.record("mika@zemun", "Pijaca sutra ne radi", 2 * MIN_MS);
    a.record("ana@zemun", "Струја се вратила", 3 * MIN_MS);
    a.record("anastasija@zemun", "Ко има агрегат?", 4 * MIN_MS);
    a.scope = RealMeshArchive::EVERYTHING;
    a.record("ana@beograd", "Kod nas ima struje", 5 * MIN_MS);
    uint32_t t = 10 * MIN_MS;

    // Words are found in any case, Cyrillic included; all must be there
    RealMeshArchive::Result r = a.handle("pera@zemun", "тражи СТРУЈ", t);
    CHECK(r.command && r.answer.startsWith("Архива 1-2 од 2:"));
    CHECK(r.answer.indexOf("Струја се вратила") >= 0 && r.answer.indexOf("Нестаће") >= 0);
    CHECK(a.handle("pera@zemun", "trazi струје 14ч", t).answer.indexOf("1-1 од 1") >= 0);
    CHECK(a.handle("pera@zemun", "тражи пијаца", t).answer == "Ништа није нађено.");
    CHECK(a.handle("pera@zemun", "тражи mika", t).answer.indexOf("Pijaca") >= 0);   // the sender counts too
    // By sender: the name alone means that name in any subdomain, not a longer name
    r = a.handle("pera@zemun", "од ana", t);
    CHECK(r.answer.startsWith("Архива 1-3 од 3:"));
    CHECK(r.answer.indexOf("anastasija") < 0);
    r = a.handle("pera@zemun", "od Ana@Zemun", t);
    CHECK(r.answer.startsWith("Архива 1-2 од 2:") && r.answer.indexOf("beograd") < 0);
    // A trailing number is the page, and "more" repeats the search
    RealMeshArchive b = openArchive(store, RealMeshBbs::ENGLISH);
    for (int i = 0; i < 6; i++) b.record("ana@zemun", "struja " + String(i), (20 + i) * MIN_MS);
    r = b.handle("pera@zemun", "find struja", 30 * MIN_MS);
    CHECK(r.answer.indexOf("1-4 of 6") >= 0 && r.answer.indexOf("More: find struja 2") >= 0);
    r = b.handle("pera@zemun", "find struja 2", 30 * MIN_MS);
    CHECK(r.answer.indexOf("5-6 of 6") >= 0);
    CHECK(b.handle("pera@zemun", "find", 30 * MIN_MS).answer.startsWith("Public channel archive."));
    CHECK(b.handle("pera@zemun", "from 2", 30 * MIN_MS).answer == "Nothing found.");   // a name can be a number
}

static void testArchiveAnswerSize() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store, RealMeshBbs::SERBIAN);
    String longText;
    while (longText.length() < 390) longText += "Дугачка порука ";
    for (int i = 0; i < 12; i++) a.record("dugackoime" + String(i) + "@zemun", longText, (i + 1) * MIN_MS);
    for (int p = 1; p <= 3; p++) {
        RealMeshArchive::Result r = a.handle("pera@zemun", "архива " + String(p), 60 * MIN_MS);
        CHECK(r.answer.length() <= RealMeshBbs::MAX_ANSWER);
        int lines = 0;
        for (size_t i = 0; i < r.answer.length(); i++) if (r.answer[i] == '\n') lines++;
        CHECK(lines >= 4);   // four messages, cut, and "more" where there is more
    }
    RealMeshArchive::Result r = a.handle("pera@zemun", "архива #5", 60 * MIN_MS);
    CHECK(r.answer.length() <= RealMeshBbs::MAX_ANSWER && r.answer.startsWith("#5 dugackoime4@zemun"));
}

static void testArchiveLimits() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store);
    a.record("ana@zemun", "x", MIN_MS);
    uint32_t t = 2 * MIN_MS;
    for (int i = 0; i < RealMeshBbs::ANSWERS_PER_WINDOW; i++) CHECK(!a.handle("pera@zemun", "archive", t).answer.isEmpty());
    RealMeshArchive::Result r = a.handle("pera@zemun", "archive", t);
    CHECK(r.command && r.answer.isEmpty() && a.refused == 1);
    CHECK(!a.handle("mika@zemun", "archive", t).answer.isEmpty());   // others still get answers
    CHECK(!a.handle("pera@zemun", "archive", t + RealMeshBbs::ANSWER_WINDOW_MS).answer.isEmpty());
}

static void testArchiveSegmentsRotate() {
    MemoryArchiveStorage store;
    RealMeshArchive a = openArchive(store, RealMeshBbs::ENGLISH, 600);
    // About 33 bytes a record: a segment holds 18, and after 60 the newest
    // are in the second segment
    for (int i = 1; i <= 60; i++) CHECK(a.record("ana@zemun", "poruka " + String(i), i * MIN_MS));
    CHECK(store.size(0) <= 600 && store.size(1) <= 600);
    CHECK(a.bytes() == store.size(0) + store.size(1));
    size_t total = 0;
    std::vector<RealMeshArchive::Entry> e = a.page(RealMeshArchive::Query(), 0, 100, &total);
    CHECK(total == a.count() && total == e.size());
    CHECK(total >= 15 && total < 60);
    CHECK(e[0].text == "poruka 60" && e[0].id == 60);
    CHECK(store.size(1) > 0 && store.size(1) < store.size(0));   // the newer, still filling
    for (size_t i = 1; i < e.size(); i++) CHECK(e[i].id + 1 == e[i - 1].id);   // the newest ones, in order
    // After a restart everything still reads the same and ids carry on
    RealMeshArchive b = openArchive(store, RealMeshBbs::ENGLISH, 600);
    CHECK(b.count() == total);
    CHECK(b.record("ana@zemun", "posle restarta", 70 * MIN_MS));
    size_t after = 0;
    e = b.page(RealMeshArchive::Query(), 0, 100, &after);
    CHECK(e[0].id == 61 && e[1].text == "poruka 60");
    CHECK(after == total + 1);
    CHECK(after == b.count());
    // The repeat check also survives the restart
    CHECK(!b.record("ana@zemun", "poruka 60", 71 * MIN_MS));
    // Clear empties it but keeps counting ids
    b.clear();
    CHECK(b.count() == 0 && b.bytes() == 0);
    CHECK(b.handle("pera@zemun", "archive", 62 * MIN_MS).answer == "The archive is empty.");
    CHECK(b.record("ana@zemun", "nova", 63 * MIN_MS));
    CHECK(b.page(RealMeshArchive::Query(), 0, 1, nullptr)[0].id == 62);
}

static void testArchiveDamagedStorage() {
    MemoryArchiveStorage store;
    {
        RealMeshArchive a = openArchive(store);
        for (int i = 1; i <= 5; i++) a.record("ana@zemun", "poruka " + String(i), i * MIN_MS);
    }
    // Power lost halfway through the last write: a torn record at the end
    size_t full = store.files[0].size();
    store.files[0].resize(full - 4);
    RealMeshArchive b = openArchive(store);
    CHECK(b.count() == 4);
    CHECK(b.record("ana@zemun", "posle kvara", 10 * MIN_MS));   // goes to the other segment
    CHECK(store.files[1].size() > 0);
    size_t total = 0;
    std::vector<RealMeshArchive::Entry> e = b.page(RealMeshArchive::Query(), 0, 10, &total);
    CHECK(total == 5 && e[0].text == "posle kvara" && e[1].text == "poruka 4");
    // Garbage in a file stops reading there, never crashes
    MemoryArchiveStorage junk;
    junk.files[0] = {0xA7, 0xFF, 0xFF, 1, 2, 3};
    junk.files[1] = {0x00, 0x01};
    RealMeshArchive c = openArchive(junk);
    CHECK(c.count() == 0);
    CHECK(c.record("ana@zemun", "radi", MIN_MS));
    CHECK(c.page(RealMeshArchive::Query(), 0, 5, nullptr).size() == 1);
    // A write that fails is counted and nothing changes
    MemoryArchiveStorage failing;
    RealMeshArchive d = openArchive(failing);
    failing.failAppendsAfter = 1;
    CHECK(d.record("ana@zemun", "prva", MIN_MS));
    CHECK(!d.record("ana@zemun", "druga", 2 * MIN_MS));
    CHECK(d.writeErrors == 1 && d.count() == 1);
    CHECK(d.page(RealMeshArchive::Query(), 0, 5, nullptr)[0].id == 1);
}

static void testArchiveTelemetryFlag() {
    NodeTelemetry t;
    CHECK(!t.hasArchive());
    t.setArchive(true);
    t.setBbs(true);
    uint8_t buf[RM_TELEMETRY_MAX_BYTES];
    size_t n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(n == 1 && buf[0] == (RM_TELEMETRY_ARCHIVE | RM_TELEMETRY_BBS));
    NodeTelemetry back;
    CHECK(RealMeshTelemetry::decode(buf, n, back) && back.hasArchive() && back.hasBbs());
    t.setArchive(false);
    n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(RealMeshTelemetry::decode(buf, n, back) && !back.hasArchive() && back.hasBbs());
    t.setArchive(true);
    t.setBattery(3800, 60);
    n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(RealMeshTelemetry::decode(buf, n, back) && back.hasArchive() && back.batteryPercent == 60);
}

// The archive on a node in a small mesh, as RealMeshNode runs it: public
// messages are recorded, direct messages may be questions
static void serveArchive(Sim& sim, int node, RealMeshArchive& archive) {
    auto& inbox = sim[node].inbox;
    for (auto& m : inbox) {
        if (m.broadcast) {
            archive.record(m.from, m.text, millis());
            continue;
        }
        RealMeshArchive::Result r = archive.handle(m.from, m.text, millis());
        if (r.answer.isEmpty()) continue;
        for (auto& other : sim.nodes) {
            if (other->address.getFullAddress() == m.from) sim[node].router->sendDirectMessage(other->address, r.answer);
        }
    }
    inbox.clear();
}

static void testArchiveOverTheAir() {
    // A - K - R: R keeps the archive, A is two hops away
    Sim sim;
    int a = sim.add("ana", "zemun", 1), k = sim.add("kula", "zemun", 2), r = sim.add("arhiva", "zemun", 3);
    sim.link(a, k); sim.link(k, r);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    MemoryArchiveStorage store;
    RealMeshArchive archive = openArchive(store);
    archive.begin(&store, 0, millis());
    sim.run(5000);

    sim[a].router->sendPublicMessage("Voda je stigla na cesmu");
    sim.run(20000);
    sim[k].router->sendPublicMessage("Hvala, idem po vodu");
    sim.run(20000);
    serveArchive(sim, r, archive);
    CHECK(archive.count() == 2);

    sim[a].inbox.clear();
    sim[a].router->sendDirectMessage(sim[r].address, "find vod");
    sim.run(20000);
    serveArchive(sim, r, archive);
    sim.run(20000);
    bool found = false;
    for (auto& m : sim[a].inbox) {
        if (getenv("RM_DEBUG")) printf("A got from %s: %s\n", m.from.c_str(), m.text.c_str());
        if (!m.broadcast && m.from == "arhiva@zemun" && m.text.startsWith("Archive 1-2 of 2:") &&
            m.text.indexOf("ana@zemun") > 0 && m.text.indexOf("kula@zemun") > 0) {
            found = true;
        }
    }
    CHECK(found);
}

static void runV12Tests() {
    printf("\n-- 0.12.0: archive of the public channel --\n");
    testArchiveRecordFormat();
    testArchiveOffAndScope();
    testArchiveRepeatsSkipped();
    testArchiveClockAndAges();
    testArchiveAnswers();
    testArchiveFindAndFrom();
    testArchiveAnswerSize();
    testArchiveLimits();
    testArchiveSegmentsRotate();
    testArchiveDamagedStorage();
    testArchiveTelemetryFlag();
    testArchiveOverTheAir();
}
