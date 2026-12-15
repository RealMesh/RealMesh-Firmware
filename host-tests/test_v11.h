// Tests for 0.11.0: bulletin board (BBS) and held messages kept across a restart

static RealMeshBbs openBoard(RealMeshBbs::Language language = RealMeshBbs::ENGLISH) {
    RealMeshBbs b;
    b.enabled = true;
    b.language = language;
    b.owner = "tabla@zemun";
    return b;
}

static void testBbsTextHelpers() {
    CHECK(RealMeshBbs::lower("LIST") == "list");
    CHECK(RealMeshBbs::lower("ЛИСТА") == "листа");
    CHECK(RealMeshBbs::lower("Објави") == "објави");
    CHECK(RealMeshBbs::lower("ЂЈЉЊЋЏ") == "ђјљњћџ");
    CHECK(RealMeshBbs::lower("ЧИТАЈ") == "читај");
    CHECK(RealMeshBbs::lower("АБВГДЕЖЗИЈКЛМНОПРСТУФХЦЧШ") == "абвгдежзијклмнопрстуфхцчш");
    CHECK(RealMeshBbs::lower("ok 12 #Тема") == "ok 12 #тема");
    // Cutting never splits a character
    String cyr = "ћћћћ";   // 2 bytes each
    CHECK(RealMeshBbs::cut(cyr, 8) == cyr);
    CHECK(RealMeshBbs::cut(cyr, 7) == "ћћћ");
    CHECK(RealMeshBbs::cut(cyr, 1) == "");
    CHECK(RealMeshBbs::cut("abc", 2) == "ab");
}

static void testBbsOffAndHelp() {
    RealMeshBbs b;
    CHECK(b.handle("ana@beograd", "list", 1000).answer.isEmpty());   // off: nothing
    b = openBoard();
    RealMeshBbs::Result r = b.handle("ana@beograd", "help", 1000);
    CHECK(r.command && r.answer.indexOf("list") >= 0 && r.answer.indexOf("post") >= 0);
    CHECK(b.handle("ana@beograd", "?", 1000).command);
    // Ordinary text: the help once an hour, and it stays an ordinary message
    r = b.handle("mika@zemun", "zdravo, jesi tu?", 2000);
    CHECK(!r.command && r.answer.startsWith("This is a bulletin board."));
    r = b.handle("mika@zemun", "halo?", 3000);
    CHECK(!r.command && r.answer.isEmpty());
    r = b.handle("mika@zemun", "halo?", 3000 + RealMeshBbs::HOUR_MS);
    CHECK(!r.command && !r.answer.isEmpty());
    // Serbian board, Serbian and Latin words
    RealMeshBbs s = openBoard(RealMeshBbs::SERBIAN);
    r = s.handle("ana@beograd", "ПОМОЋ", 1000);
    CHECK(r.command && r.answer.startsWith("Команде:"));
    CHECK(s.handle("ana@beograd", "pomoc", 1000).command);
    CHECK(s.handle("ana@beograd", "Lista", 1000).answer.startsWith("Табла је празна"));
}

static void testBbsPostListRead() {
    RealMeshBbs b = openBoard();
    uint32_t t = 10000;
    RealMeshBbs::Result r = b.handle("Ana@Beograd", "post #Pijaca Prodajem bicikl, skoro nov", t);
    CHECK(r.command && r.answer == "Posted as #1.");
    CHECK(b.posts().size() == 1 && b.posts()[0].author == "ana@beograd" && b.posts()[0].topic == "pijaca");
    CHECK(b.posts()[0].text == "Prodajem bicikl, skoro nov");
    CHECK(b.changed());
    b.markSaved();
    CHECK(b.handle("mika@zemun", "post Struja nestaje u 14h", t + 60000).answer == "Posted as #2.");
    CHECK(b.handle("mika@zemun", "post", t + 60000).answer.startsWith("Add the text"));
    CHECK(b.handle("mika@zemun", "post #samo", t + 60000).answer.startsWith("Add the text"));
    // Newest first, topic in brackets, age
    r = b.handle("zoka@zemun", "list", t + 3 * 60000);
    CHECK(r.answer.startsWith("Posts 1/1:"));
    CHECK(r.answer.indexOf("#2 mika@zemun 2 min: Struja") > 0);
    CHECK(r.answer.indexOf("#1 [pijaca] ana@beograd 3 min: Prodajem") > 0);
    CHECK(r.answer.indexOf("#2") < r.answer.indexOf("#1 "));
    r = b.handle("zoka@zemun", "list #PIJACA", t + 3 * 60000);
    CHECK(r.answer.indexOf("#1") > 0 && r.answer.indexOf("#2") < 0);
    CHECK(b.handle("zoka@zemun", "list #nema", t + 3 * 60000).answer == "No posts in #nema.");
    // Read in full
    r = b.handle("zoka@zemun", "read 1", t + 2 * 3600000UL);
    CHECK(r.answer == "#1 ana@beograd [pijaca], 2 h ago:\nProdajem bicikl, skoro nov");
    uint32_t t2 = t + 2 * 3600000UL;
    CHECK(b.handle("mika@zemun", "read #2", t2).answer.indexOf("Struja nestaje") > 0);
    CHECK(b.handle("mika@zemun", "read 99", t2).answer.startsWith("No such post"));
    CHECK(b.handle("mika@zemun", "read", t2).answer.startsWith("No such post"));
    // Too long a post is cut to 200 bytes, never mid-character
    std::string longText;
    for (int i = 0; i < 150; i++) longText += "ш";
    b.handle("nina@zemun", String(("post " + longText).c_str()), t2);
    CHECK(b.posts().back().text.length() == 200);
    CHECK(b.posts().back().text == RealMeshBbs::cut(String(longText.c_str()), 200));
}

static void testBbsPagesAndAnswerSize() {
    RealMeshBbs b = openBoard();
    uint32_t t = 5000;
    std::string text(190, 'x');
    for (int i = 0; i < 12; i++) {
        String from = String("n") + String(i) + "@zemun";
        b.handle(from, String(("post #t" + std::to_string(i % 2) + " " + text).c_str()), t);
    }
    RealMeshBbs::Result r = b.handle("ana@beograd", "list", t);
    CHECK(r.answer.length() <= RealMeshBbs::MAX_ANSWER);
    CHECK(r.answer.startsWith("Posts 1/3:"));
    CHECK(r.answer.indexOf("#12 ") > 0 && r.answer.indexOf("#9 ") > 0 && r.answer.indexOf("#8 ") < 0);
    CHECK(r.answer.indexOf("More: list 2") > 0);
    r = b.handle("ana@beograd", "list 3", t);
    CHECK(r.answer.startsWith("Posts 3/3:") && r.answer.indexOf("#1 ") > 0 && r.answer.indexOf("More") < 0);
    r = b.handle("ana@beograd", "list 99", t);   // past the end: the last page
    CHECK(r.answer.startsWith("Posts 3/3:"));
    r = b.handle("zoka@beograd", "list #t1 2", t);
    CHECK(r.answer.startsWith("Posts 2/2:") && r.answer.indexOf("#1 ") < 0 && r.answer.indexOf("#2 ") > 0);
    // Every answer of every kind stays inside one message
    for (const char* c : {"list", "list 2", "new", "topics", "help", "read 5"}) {
        CHECK(b.handle("big@x", c, t + 1).answer.length() <= RealMeshBbs::MAX_ANSWER);
    }
    // Topics with counts
    r = b.handle("zoka@zemun", "topics", t);
    CHECK(r.answer == "Topics:\n#t0 (6)\n#t1 (6)");
}

static void testBbsNewSinceLastVisit() {
    RealMeshBbs b = openBoard();
    uint32_t t = 1000;
    CHECK(b.handle("ana@beograd", "new", t).answer == "No new posts.");
    for (int i = 0; i < 7; i++) b.handle(String("n") + String(i) + "@zemun", String("post vest ") + String(i), t);
    RealMeshBbs::Result r = b.handle("ana@beograd", "new", t);
    CHECK(r.answer.startsWith("New: 7"));
    CHECK(r.answer.indexOf("#1 ") > 0 && r.answer.indexOf("#4 ") > 0 && r.answer.indexOf("#5 ") < 0);
    CHECK(r.answer.indexOf("More: new") > 0);
    r = b.handle("ana@beograd", "new", t);
    CHECK(r.answer.startsWith("New: 3") && r.answer.indexOf("#5 ") > 0 && r.answer.indexOf("#7 ") > 0);
    CHECK(b.handle("ana@beograd", "new", t).answer == "No new posts.");
    // The author doesn't get their own post as new
    b.handle("ana@beograd", "post moja", t + 1);
    CHECK(b.handle("ana@beograd", "new", t + 2).answer == "No new posts.");
    // Reading a post marks everything up to it as seen
    b.handle("mika@zemun", "read 8", t + 3);
    r = b.handle("mika@zemun", "new", t + 3);
    CHECK(r.answer == "No new posts.");
    // ... answer limits are per ten minutes, so the next sender starts fresh
    CHECK(b.handle("zoka@zemun", "new", t + 3).answer.startsWith("New: 8"));
}

static void testBbsDeleteRights() {
    RealMeshBbs b = openBoard();
    b.handle("ana@beograd", "post prva", 100);
    b.handle("mika@zemun", "post druga", 100);
    CHECK(b.handle("mika@zemun", "del 1", 200).answer == "You can only delete your own post.");
    CHECK(b.posts().size() == 2);
    CHECK(b.handle("ANA@beograd", "del 1", 200).answer == "Deleted #1.");
    CHECK(b.handle("ana@beograd", "del 1", 200).answer == "No such post.");
    // The board's owner may delete anything, from the radio or the app
    CHECK(b.handle("tabla@zemun", "obrisi 2", 200).answer == "Deleted #2.");
    b.handle("mika@zemun", "post treca", 300);
    CHECK(b.remove(3) && !b.remove(3) && b.posts().empty());
}

static void testBbsLimits() {
    RealMeshBbs b = openBoard();
    uint32_t t = 1000;
    // Answers: six per ten minutes per sender, then silence (still a command)
    for (int i = 0; i < RealMeshBbs::ANSWERS_PER_WINDOW; i++) {
        CHECK(!b.handle("ana@beograd", "list", t + i).answer.isEmpty());
    }
    RealMeshBbs::Result r = b.handle("ana@beograd", "list", t + 10);
    CHECK(r.command && r.answer.isEmpty());
    CHECK(b.refused == 1);
    CHECK(!b.handle("mika@zemun", "list", t + 10).answer.isEmpty());   // others are not affected
    CHECK(!b.handle("ana@beograd", "list", t + RealMeshBbs::ANSWER_WINDOW_MS).answer.isEmpty());
    // Posts: three an hour per sender
    RealMeshBbs p = openBoard();
    for (int i = 0; i < 3; i++) CHECK(p.handle("ana@beograd", "post x", t).answer.startsWith("Posted"));
    CHECK(p.handle("ana@beograd", "post x", t).answer.startsWith("At most 3 posts"));
    CHECK(p.posts().size() == 3);
    CHECK(p.handle("ana@beograd", "post x", t + RealMeshBbs::HOUR_MS).answer.startsWith("Posted"));
    // The board keeps 40 posts: the oldest goes
    RealMeshBbs full = openBoard();
    for (int i = 0; i < 45; i++) full.handle(String("n") + String(i) + "@x", String("post ") + String(i), t);
    CHECK(full.posts().size() == RealMeshBbs::MAX_POSTS);
    CHECK(full.posts().front().id == 6 && full.posts().back().id == 45);
    // At most 32 senders remembered: the one gone longest is forgotten
    RealMeshBbs crowd = openBoard();
    for (int i = 0; i < 40; i++) crowd.handle(String("s") + String(i) + "@x", "help", t + i);
    for (int i = 0; i < 6; i++) crowd.handle("s39@x", "help", t + 100);
    CHECK(crowd.handle("s39@x", "help", t + 100).answer.isEmpty());   // still limited: remembered
}

static void testBbsExpiryAndStorage() {
    RealMeshBbs b = openBoard(RealMeshBbs::SERBIAN);
    b.maxAgeDays = 2;
    uint32_t t = 1000;
    b.handle("ana@beograd", "објави #вести Пијаца ради и недељом", t);
    b.handle("mika@zemun", "post druga", t + 36 * 3600000UL);
    b.handle("ana@beograd", "new", t + 36 * 3600000UL);
    // Stored and read back 10 hours later: ages carry over
    uint32_t later = t + 46 * 3600000UL;
    std::vector<uint8_t> blob = b.serialize(t + 36 * 3600000UL);
    RealMeshBbs back;
    back.owner = "tabla@zemun";
    CHECK(back.deserialize(blob, later));
    CHECK(back.enabled && back.language == RealMeshBbs::SERBIAN && back.maxAgeDays == 2);
    CHECK(back.posts().size() == 2 && back.posts()[0].topic == "вести");
    CHECK(back.ageMinutes(back.posts()[0], later) == 36 * 60);   // the age when it was saved
    CHECK(!back.changed());
    // Ana's "new" was remembered; ids go on from where they were
    CHECK(back.handle("ana@beograd", "ново", later).answer == "Нема нових објава.");
    CHECK(back.handle("zoka@zemun", "objavi treca", later).answer == "Објављено као #3.");
    // Two days old: the first post expires, the others stay
    RealMeshBbs::Result r = back.handle("zoka@zemun", "листа", later + 12 * 3600000UL);
    CHECK(r.answer.indexOf("#1 ") < 0 && r.answer.indexOf("#2 ") > 0 && r.answer.indexOf("#3 ") > 0);
    // 0 days: nothing expires
    RealMeshBbs forever = openBoard();
    forever.maxAgeDays = 0;
    forever.handle("ana@beograd", "post zauvek", 0);
    forever.expire(4000000000UL);
    CHECK(forever.posts().size() == 1);
    // Garbage: an empty board that is switched off, owner kept
    for (size_t cutAt : {(size_t)0, (size_t)3, (size_t)8, blob.size() - 1}) {
        RealMeshBbs bad;
        bad.owner = "tabla@zemun";
        std::vector<uint8_t> part(blob.begin(), blob.begin() + cutAt);
        CHECK(!bad.deserialize(part, later));
        CHECK(!bad.enabled && bad.posts().empty() && bad.owner == "tabla@zemun");
    }
    std::vector<uint8_t> wrong = blob;
    wrong[0] = 9;
    RealMeshBbs bad;
    CHECK(!bad.deserialize(wrong, later));
    // Settings mark the board as changed only when they change
    RealMeshBbs s;
    s.setEnabled(false);
    CHECK(!s.changed());
    s.setEnabled(true);
    s.setLanguage(RealMeshBbs::ENGLISH);
    s.setMaxAgeDays(7);
    CHECK(s.changed());
}

static void testBbsTelemetryFlag() {
    NodeTelemetry t;
    t.setBbs(true);
    CHECK(t.hasBbs() && !t.empty());
    uint8_t buf[RM_TELEMETRY_MAX_BYTES];
    size_t n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(n == 1 && buf[0] == RM_TELEMETRY_BBS);
    NodeTelemetry back;
    CHECK(RealMeshTelemetry::decode(buf, n, back) && back.hasBbs() && !back.hasBattery());
    t.setBattery(3900, 80);
    n = RealMeshTelemetry::encode(t, buf, sizeof(buf));
    CHECK(RealMeshTelemetry::decode(buf, n, back) && back.hasBbs() && back.batteryPercent == 80);
    t.setBbs(false);
    CHECK(!t.hasBbs() && t.hasBattery());
    // A 0.10.0 node read only bits 1, 2 and 4: a lone 8 says nothing to it
    uint8_t old[1] = {RM_TELEMETRY_BBS};
    NodeTelemetry o;
    RealMeshTelemetry::decode(old, 1, o);
    CHECK(!o.hasBattery() && !o.hasTemperature() && !o.hasPosition());
}

// The node's part, as RealMeshNode does it: commands are answered with a
// direct message, other text goes to the owner
static void serveBoard(Sim& sim, int node, RealMeshBbs& board, std::vector<String>& ownerSees) {
    auto& inbox = sim[node].inbox;
    for (auto& m : inbox) {
        if (m.broadcast) continue;
        RealMeshBbs::Result r = board.handle(m.from, m.text, millis());
        if (!r.command) ownerSees.push_back(m.text);
        if (!r.answer.isEmpty()) {
            for (auto& other : sim.nodes) {
                if (other->address.getFullAddress() == m.from) {
                    sim[node].router->sendDirectMessage(other->address, r.answer);
                }
            }
        }
    }
    inbox.clear();
}

static void testBbsOverTheAir() {
    // A - K - B: B hosts the board, A is two hops away
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2), b = sim.add("tabla", "zemun", 3);
    sim.link(a, k); sim.link(k, b);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    RealMeshBbs board = openBoard(RealMeshBbs::SERBIAN);
    std::vector<String> ownerSees;
    sim.run(5000);

    sim[a].router->sendDirectMessage(sim[b].address, "објави #пијаца Продајем бицикл");
    sim.run(20000);
    serveBoard(sim, b, board, ownerSees);
    sim.run(20000);
    CHECK(board.posts().size() == 1 && board.posts()[0].author == "ana@beograd");
    CHECK(sim[a].inbox.size() == 1 && sim[a].inbox[0].text == "Објављено као #1.");
    CHECK(sim[a].inbox[0].from == "tabla@zemun");

    sim[a].inbox.clear();
    sim[a].router->sendDirectMessage(sim[b].address, "листа");
    sim.run(20000);
    serveBoard(sim, b, board, ownerSees);
    sim.run(20000);
    CHECK(sim[a].inbox.size() == 1 && sim[a].inbox[0].text.indexOf("#1 [пијаца] ana@beograd") > 0);

    // Ordinary text reaches the owner and gets the help once
    sim[a].inbox.clear();
    sim[a].router->sendDirectMessage(sim[b].address, "Здраво, да ли си код куће?");
    sim.run(20000);
    serveBoard(sim, b, board, ownerSees);
    sim.run(20000);
    CHECK(ownerSees.size() == 1 && ownerSees[0] == "Здраво, да ли си код куће?");
    CHECK(sim[a].inbox.size() == 1 && sim[a].inbox[0].text.startsWith("Ово је огласна табла."));
    CHECK(board.posts().size() == 1);
}

static void testHeldKeptAcrossRestart() {
    // A - K - C, C away: K holds A's message, then K restarts. The new K
    // reads its store back and still delivers when C turns up.
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    sim[c].router->sendPublicMessage("tu sam");   // routes to C are learned
    sim.run(20000);
    sim[c].online = false;
    sim[a].router->sendDirectMessage(sim[c].address, "cuvaj ovo za Cecu");
    sim[a].router->sendDirectMessage(sim[c].address, "i ovo");
    sim.run(400000);
    CHECK(sim[k].router->getHeldCount() == 2);
    uint32_t changes = sim[k].router->heldChanges();
    CHECK(changes >= 2);
    std::vector<uint8_t> blob = sim[k].router->exportHeld(millis());
    CHECK(blob.size() > 10 && blob[0] == 1 && blob[1] == 2);

    // The same three nodes after K's restart (fresh routers, same addresses)
    Sim after;
    int a2 = after.add("ana", "beograd", 1), k2 = after.add("kula", "beograd", 2), c2 = after.add("ceca", "zemun", 3);
    after.link(a2, k2); after.link(k2, c2);
    after[k2].router->setOwnStatus(NODE_STATIONARY);
    CHECK(after[k2].router->importHeld(blob, millis()) == 2);
    CHECK(after[k2].router->importHeld(blob, millis()) == 0);   // already there
    CHECK(after[k2].router->getHeldCount() == 2);
    after.run(5000);
    after[c2].router->sendPublicMessage("evo me");
    after.run(60000);
    int got = 0;
    for (auto& m : after[c2].inbox) {
        if (m.text == "cuvaj ovo za Cecu" || m.text == "i ovo") got++;
    }
    CHECK(got == 2);
    CHECK(after[k2].router->getHeldCount() == 0);   // the ACKs went past K
}

static void testHeldStoreEdges() {
    Sim sim;
    int a = sim.add("ana", "beograd", 1), k = sim.add("kula", "beograd", 2), c = sim.add("ceca", "zemun", 3);
    sim.link(a, k); sim.link(k, c);
    sim[k].router->setOwnStatus(NODE_STATIONARY);
    sim.run(5000);
    sim[c].router->sendPublicMessage("tu sam");
    sim.run(20000);
    sim[c].online = false;
    sim[a].router->sendDirectMessage(sim[c].address, "stara poruka");
    sim.run(400000);
    CHECK(sim[k].router->getHeldCount() == 1);
    uint32_t now = millis();
    std::vector<uint8_t> blob = sim[k].router->exportHeld(now);

    // A client node reads the store too but drops it on its next pass
    Sim other;
    int x = other.add("kula", "beograd", 2);
    CHECK(other[x].router->importHeld(blob, now) == 1);
    other.run(2000);
    CHECK(other[x].router->getHeldCount() == 0);

    // Read back 23 h 59 min later it is kept; a day later it is too old
    Sim late;
    int y = late.add("kula", "beograd", 2);
    late[y].router->setOwnStatus(NODE_STATIONARY);
    std::vector<uint8_t> aged = blob;
    // Age is in minutes after the count: bump it to 23 h 50 min
    uint32_t minutes = 23 * 60 + 50;
    aged[2] = (uint8_t)minutes; aged[3] = (uint8_t)(minutes >> 8);
    CHECK(late[y].router->importHeld(aged, millis()) == 1);
    minutes = 24 * 60;
    aged[2] = (uint8_t)minutes; aged[3] = (uint8_t)(minutes >> 8);
    Sim late2;
    int z = late2.add("kula", "beograd", 2);
    late2[z].router->setOwnStatus(NODE_STATIONARY);
    CHECK(late2[z].router->importHeld(aged, millis()) == 0);
    // ... and the 23 h 50 min one expires ten minutes on
    late.run(11 * 60000);
    CHECK(late[y].router->getHeldCount() == 0);

    // Damaged stores read nothing and break nothing
    Sim junk;
    int j = junk.add("kula", "beograd", 2);
    junk[j].router->setOwnStatus(NODE_STATIONARY);
    CHECK(junk[j].router->importHeld({}, millis()) == 0);
    CHECK(junk[j].router->importHeld({2, 1}, millis()) == 0);
    std::vector<uint8_t> cut(blob.begin(), blob.end() - 3);
    CHECK(junk[j].router->importHeld(cut, millis()) == 0);
    std::vector<uint8_t> lying = blob;
    lying[1] = 5;   // says five, holds one
    CHECK(junk[j].router->importHeld(lying, millis()) == 1);
    // An empty store exports as just the header
    Sim none;
    int e = none.add("kula", "beograd", 2);
    std::vector<uint8_t> empty = none[e].router->exportHeld(millis());
    CHECK(empty.size() == 2 && empty[1] == 0);
}

static void runV11Tests() {
    printf("\n-- 0.11.0: bulletin board, held messages kept --\n");
    testBbsTextHelpers();
    testBbsOffAndHelp();
    testBbsPostListRead();
    testBbsPagesAndAnswerSize();
    testBbsNewSinceLastVisit();
    testBbsDeleteRights();
    testBbsLimits();
    testBbsExpiryAndStorage();
    testBbsTelemetryFlag();
    testBbsOverTheAir();
    testHeldKeptAcrossRestart();
    testHeldStoreEdges();
}
